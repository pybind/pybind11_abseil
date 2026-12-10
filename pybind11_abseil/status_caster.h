// Author: Ken Oslund (kenoslund@)

// IWYU pragma: always_keep // See pybind11/docs/type_caster_iwyu.rst

#ifndef PYBIND11_ABSEIL_STATUS_CASTER_H_
#define PYBIND11_ABSEIL_STATUS_CASTER_H_

#include <pybind11/functional.h>
#include <pybind11/pybind11.h>

#include <memory>
#include <type_traits>
#include <utility>

#include "absl/status/status.h"
#include "pybind11_abseil/check_status_module_imported.h"
#include "pybind11_abseil/compat/status_from_py_exc.h"
#include "pybind11_abseil/native_status/api.h"
#include "pybind11_abseil/no_throw_status.h"
#include "pybind11_abseil/ok_status_singleton_lib.h"
#include "pybind11_abseil/status_not_ok_exception.h"

namespace pybind11 {
namespace detail {

// Returns true if policy is return_value_policy::_clif_automatic; always false
// when the pybind11 fork does not provide that policy.
constexpr bool IsClifAutomatic(return_value_policy policy) {
#if defined(PYBIND11_HAS_RETURN_VALUE_POLICY_CLIF_AUTOMATIC)
  return policy == return_value_policy::_clif_automatic;
#else
  (void)policy;
  return false;
#endif
}

// Returns the native absl::Status API, throwing error_already_set if the status
// module cannot be imported.
inline const PyAbslStatusApi& RequireAbslStatusApi() {
  const PyAbslStatusApi* api = pybind11_abseil::ImportAbslStatusApi();
  if (api == nullptr) {
    throw error_already_set();
  }
  return *api;
}

template <typename StatusType>
struct NoThrowStatusType {
  // NoThrowStatus should only wrap absl::Status or absl::StatusOr.
  static constexpr auto name = const_name(
      PYBIND11_TOSTRING(PYBIND11_ABSEIL_STATUS_MODULE_PATH) ".Status");
};

// Convert NoThrowStatus by dispatching to a caster for StatusType with the
// argument throw_exception = false. StatusType should be an absl::Status
// (rvalue, lvalue, reference, or pointer), or an absl::StatusOr value.
// Only return values trigger exceptions, so NoThrowStatus has no meaning for
// input values. Therefore only C++->Python casting is supported.
template <typename StatusType>
struct type_caster<google::NoThrowStatus<StatusType>> {
  using InputType = google::NoThrowStatus<StatusType>;
  using StatusCaster = make_caster<StatusType>;
  static constexpr auto name = NoThrowStatusType<StatusType>::name;

  // Convert C++->Python.
  static handle cast(const InputType& src, return_value_policy policy,
                     handle parent) {
    // pybind11::cast applies a const qualifier, so this takes a const reference
    // argument. The qualifiers we care about are in StatusType, and we will
    // forward those, but to do so, we must strip the const off the InputType.
    return StatusCaster::cast(
        std::forward<StatusType>(const_cast<InputType&>(src).status), policy,
        parent, false);
  }
};

// Convert absl::StatusCode using the native status API.
template <>
struct type_caster<absl::StatusCode> {
 public:
  PYBIND11_TYPE_CASTER(absl::StatusCode,
                       const_name(PYBIND11_TOSTRING(
                           PYBIND11_ABSEIL_STATUS_MODULE_PATH) ".StatusCode"));

  bool load(handle src, bool /*convert*/) {
    const PyAbslStatusApi* api = pybind11_abseil::ImportAbslStatusApi();
    if (api == nullptr) {
      PyErr_Clear();
      return false;
    }
    const int res = api->status_code_from_py(src.ptr(), &value);
    if (res < 0) {
      PyErr_Clear();
      return false;
    }
    return res > 0;
  }

  static handle cast(absl::StatusCode src, return_value_policy /*policy*/,
                     handle /*parent*/) {
    PyObject* result = RequireAbslStatusApi().status_code_to_py(src);
    if (result == nullptr) {
      throw error_already_set();
    }
    return result;
  }
};

// Convert absl::Status using the native status API.
template <>
struct type_caster<absl::Status> {
 public:
  static constexpr auto name = const_name("None");

  // Preserve const qualifiers on pointers and references (unlike pybind11's
  // movable_cast_op_type which strips const via intrinsic_t<T>) so const
  // bindings accept immutable Status objects (e.g. OkStatus singleton) while
  // non-const bindings reject them. Non-reference absl::Status maps to
  // const absl::Status& (matching movable_cast_op_type) so lvalue
  // cast_op<absl::Status>(caster) works in container casters like std::tuple.
  template <typename T_>
  using cast_op_type = conditional_t<
      std::is_pointer<remove_reference_t<T_>>::value,
      conditional_t<
          std::is_const<std::remove_pointer_t<remove_reference_t<T_>>>::value,
          const absl::Status*, absl::Status*>,
      conditional_t<
          std::is_rvalue_reference<T_>::value, absl::Status&&,
          conditional_t<std::is_reference<T_>::value &&
                            !std::is_const<remove_reference_t<T_>>::value,
                        absl::Status&, const absl::Status&>>>;

  // Convert C++ -> Python.
  template <
      typename T,
      enable_if_t<std::is_same<std::remove_const_t<T>, absl::Status>::value,
                  int> = 0>
  static handle cast(T* src, return_value_policy policy, handle parent,
                     bool throw_exception = true) {
    if (!src) {
      return none().release();
    }
    std::unique_ptr<T> owner(
        policy == return_value_policy::take_ownership ? src : nullptr);
    if (ReturnsNone(*src, policy, throw_exception)) {
      return none().release();
    }
    return CastPtrImpl(src, policy, parent, throw_exception);
  }

  static handle cast(absl::Status& src, return_value_policy policy,
                     handle parent, bool throw_exception = true) {
    if (ReturnsNone(src, policy, throw_exception)) {
      return none().release();
    }
    return CastRefImpl(src, policy, parent, throw_exception);
  }

  static handle cast(const absl::Status& src, return_value_policy policy,
                     handle parent, bool throw_exception = true) {
    if (ReturnsNone(src, policy, throw_exception)) {
      return none().release();
    }
    return CastRefImpl(src, policy, parent, throw_exception);
  }

  static handle cast(absl::Status&& src, return_value_policy policy,
                     handle parent, bool throw_exception = true) {
    if (ReturnsNone(src, policy, throw_exception)) {
      return none().release();
    }
    return CastRvalueImpl(std::move(src), policy, parent, throw_exception);
  }

  // Convert Python -> C++.
  bool load(handle src, bool convert) {
    if (src.is_none()) {
      // Behavior change 2023-02-09: None converts to the OkStatus singleton.
      const_ptr_ = pybind11_abseil::OkStatusSingleton();
      src_obj_ = nullptr;
      owns_storage_ = false;
      return true;
    }
    const PyAbslStatusApi* api = pybind11_abseil::ImportAbslStatusApi();
    if (api == nullptr) {
      PyErr_Clear();
      return false;
    }
    const_ptr_ = api->get_immutable_status_ptr(src.ptr());
    if (const_ptr_ != nullptr) {
      src_obj_ = src.ptr();
      owns_storage_ = false;
      return true;
    }
#if defined(Py_GIL_DISABLED)
    if (api->is_status(src.ptr()) != 0) {
      // Mutable native Status (mutated_status != nullptr or kBorrowedMutable):
      // snapshot under PyCriticalSection so const absl::Status& / const*
      // readers never race with concurrent Python mutations, while keeping
      // src_obj_ set so mutable bindings can still export the live pointer.
      const int res = api->copy_status(src.ptr(), &owned_storage_,
                                       kPyAbslStatusCopyDirectOnly);
      if (res < 0) {
        PyErr_Clear();
        return false;
      }
      if (res > 0) {
        const_ptr_ = &owned_storage_;
        src_obj_ = src.ptr();
        owns_storage_ = true;
        return true;
      }
    }
#endif
    if (convert) {
      const int res = api->copy_status(src.ptr(), &owned_storage_,
                                       kPyAbslStatusCopyAllowCapsule);
      if (res < 0) {
        PyErr_Clear();
        return false;
      }
      if (res > 0) {
        const_ptr_ = &owned_storage_;
        src_obj_ = nullptr;
        owns_storage_ = true;
        return true;
      }
    }
    return false;
  }

  explicit operator const absl::Status*() { return const_ptr_; }
  explicit operator absl::Status*() {
    absl::Status* mut_ptr = GetMutablePtr();
    if (mut_ptr == nullptr) {
      throw reference_cast_error();
    }
    return mut_ptr;
  }
  explicit operator const absl::Status&() { return *const_ptr_; }
  explicit operator absl::Status&() {
    absl::Status* mut_ptr = GetMutablePtr();
    if (mut_ptr == nullptr) {
      throw reference_cast_error();
    }
    return *mut_ptr;
  }
  explicit operator absl::Status&&() && {
    if (owns_storage_) {
      return std::move(owned_storage_);
    }
    owned_storage_ = *const_ptr_;
    return std::move(owned_storage_);
  }

 private:
  absl::Status* GetMutablePtr() {
    if (src_obj_ == nullptr) {
      return nullptr;
    }
    const PyAbslStatusApi* api = pybind11_abseil::ImportAbslStatusApi();
    return api != nullptr ? api->get_mutable_status_ptr(src_obj_) : nullptr;
  }

  // Runs the debug-only import check and returns true if src should be
  // returned to Python as None (an OK status returned by a throwing binding).
  static bool ReturnsNone(const absl::Status& src, return_value_policy policy,
                          bool throw_exception) {
    google::internal::CheckStatusModuleImported();
    return throw_exception && src.ok() && !IsClifAutomatic(policy);
  }

  static handle CheckResult(PyObject* result) {
    if (result == nullptr) {
      throw error_already_set();
    }
    return result;
  }

  [[noreturn]] static void ThrowStatusNotOk(const PyAbslStatusApi& api,
                                            absl::Status status) {
    api.set_error_if_not_ok(std::move(status));
    throw error_already_set();
  }

  static PyObject* WrapBorrowed(const PyAbslStatusApi& api, absl::Status& src,
                                PyObject* keep_alive) {
    return api.from_status_ref(src, keep_alive);
  }

  static PyObject* WrapBorrowed(const PyAbslStatusApi& api,
                                const absl::Status& src, PyObject* keep_alive) {
    return api.from_status_const_ref(src, keep_alive);
  }

  template <typename StatusT>
  PYBIND11_NOINLINE static handle CastPtrImpl(StatusT* src,
                                              return_value_policy policy,
                                              handle parent,
                                              bool throw_exception) {
    const PyAbslStatusApi& api = RequireAbslStatusApi();
    if (IsClifAutomatic(policy) && src->ok()) {
      return CheckResult(api.get_ok_status_singleton());
    }
    if (throw_exception) {
      ThrowStatusNotOk(api, *src);
    }
    if (policy == return_value_policy::reference) {
      return CheckResult(WrapBorrowed(api, *src, /*keep_alive=*/nullptr));
    }
    if (policy == return_value_policy::reference_internal) {
      return CheckResult(WrapBorrowed(api, *src, parent.ptr()));
    }
    if (policy == return_value_policy::take_ownership) {
      return CheckResult(api.from_status(std::move(*src)));
    }
    return CheckResult(api.from_status(*src));
  }

  template <typename StatusT>
  PYBIND11_NOINLINE static handle CastRefImpl(StatusT& src,
                                              return_value_policy policy,
                                              handle parent,
                                              bool throw_exception) {
    const PyAbslStatusApi& api = RequireAbslStatusApi();
    if (IsClifAutomatic(policy) && src.ok()) {
      return CheckResult(api.get_ok_status_singleton());
    }
    if (throw_exception) {
      ThrowStatusNotOk(api, src);
    }
    if (policy == return_value_policy::reference) {
      return CheckResult(WrapBorrowed(api, src, /*keep_alive=*/nullptr));
    }
    if (policy == return_value_policy::reference_internal) {
      return CheckResult(WrapBorrowed(api, src, parent.ptr()));
    }
    return CheckResult(api.from_status(src));
  }

  PYBIND11_NOINLINE static handle CastRvalueImpl(absl::Status&& src,
                                                 return_value_policy policy,
                                                 handle /*parent*/,
                                                 bool throw_exception) {
    const PyAbslStatusApi& api = RequireAbslStatusApi();
    if (IsClifAutomatic(policy) && src.ok()) {
      return CheckResult(api.get_ok_status_singleton());
    }
    if (throw_exception) {
      ThrowStatusNotOk(api, std::move(src));
    }
    return CheckResult(api.from_status(std::move(src)));
  }

  const absl::Status* const_ptr_ = nullptr;
  PyObject* src_obj_ = nullptr;
  bool owns_storage_ = false;
  absl::Status owned_storage_;
};

#if defined(PYBIND11_HAS_TYPE_CASTER_STD_FUNCTION_SPECIALIZATIONS)

// IMPORTANT:
//     KEEP
//         type_caster<absl::Status>
//         func_wrapper<absl::Status, Args...>
//     IN THE SAME HEADER FILE
//     to avoid surprising behavior differences and ODR violations.

namespace type_caster_std_function_specializations {

template <typename... Args>
struct func_wrapper<absl::Status, Args...> : func_wrapper_base {
  using func_wrapper_base::func_wrapper_base;
  // NOTE: `noexcept` to guarantee that no C++ exception will ever escape.
  absl::Status operator()(Args... args) const noexcept {
    gil_scoped_acquire acq;
    try {
      object py_result =
#if defined(PYBIND11_HAS_RETURN_VALUE_POLICY_PACK)
          hfunc.f.call_with_policies(rvpp, std::forward<Args>(args)...);
#else
          hfunc.f(std::forward<Args>(args)...);
#endif
      try {
        return py_result.template cast<absl::Status>();
      } catch (cast_error& e) {
        return absl::Status(absl::StatusCode::kInvalidArgument, e.what());
      }
    }
    // All exceptions derived from std::exception are handled here:
    // https://github.com/pybind/pybind11/blob/aec6cc5406edb076f5a489c2d7f84bb07052c4a3/include/pybind11/detail/internals.h#L363-L420
    // Design choice for safety: Intentionally no `catch (...)`:
    // Occurrence of such exceptions in this context is considered a bug in
    // user code. The `noexcept` above will lead to process termination.
    catch (error_already_set& e) {
      e.restore();
      return pybind11_abseil::compat::StatusFromPyExcGivenErrOccurred();
    }
  }
};

}  // namespace type_caster_std_function_specializations

#endif

}  // namespace detail

// Specialize pybind11::isinstance for absl::Status and absl::StatusCode since
// they are implemented as native CPython types rather than py::class_ /
// py::enum_ registrations.
template <>
inline bool isinstance<absl::Status>(handle obj) {
  if (!obj) {
    return false;
  }
  const PyAbslStatusApi* api = pybind11_abseil::ImportAbslStatusApi();
  if (api == nullptr) {
    PyErr_Clear();
    return false;
  }
  return api->is_status(obj.ptr()) != 0;
}

template <>
inline bool isinstance<const absl::Status>(handle obj) {
  return isinstance<absl::Status>(obj);
}

template <>
inline bool isinstance<absl::StatusCode>(handle obj) {
  if (!obj) {
    return false;
  }
  const PyAbslStatusApi* api = pybind11_abseil::ImportAbslStatusApi();
  if (api == nullptr) {
    PyErr_Clear();
    return false;
  }
  absl::StatusCode unused;
  const int res = api->status_code_from_py(obj.ptr(), &unused);
  if (res < 0) {
    PyErr_Clear();
    return false;
  }
  return res > 0;
}

template <>
inline bool isinstance<const absl::StatusCode>(handle obj) {
  return isinstance<absl::StatusCode>(obj);
}

}  // namespace pybind11

#endif  // PYBIND11_ABSEIL_STATUS_CASTER_H_
