// Author: Ken Oslund (kenoslund@)

// IWYU pragma: always_keep // See pybind11/docs/type_caster_iwyu.rst

#ifndef PYBIND11_ABSEIL_STATUS_CASTER_H_
#define PYBIND11_ABSEIL_STATUS_CASTER_H_

#include <pybind11/critical_section.h>
#include <pybind11/functional.h>
#include <pybind11/pybind11.h>

#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "absl/status/status.h"
#include "pybind11_abseil/check_status_module_imported.h"
#include "pybind11_abseil/compat/status_from_py_exc.h"
#include "pybind11_abseil/cpp_capsule_tools/void_ptr_from_capsule.h"
#include "pybind11_abseil/no_throw_status.h"
#include "pybind11_abseil/ok_status_singleton_lib.h"
#include "pybind11_abseil/status_not_ok_exception.h"

namespace pybind11 {
namespace detail {

template <typename StatusType>
struct NoThrowStatusType {
  // NoThrowStatus should only wrap absl::Status or absl::StatusOr.
  using NoThrowAbslStatus = type_caster_base<absl::Status>;
  static constexpr auto name = NoThrowAbslStatus::name;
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

// Convert absl::Status.
template <>
struct type_caster<absl::Status> : public type_caster_base<absl::Status> {
 public:
  static constexpr auto name = const_name("None");

  // Preserve const qualifiers on pointers and references so const bindings
  // accept immutable Status objects (OkStatus() / None) while non-const
  // bindings reject them.
  template <typename T_>
  using cast_op_type = conditional_t<
      std::is_pointer<remove_reference_t<T_>>::value,
      conditional_t<std::is_const<std::remove_pointer_t<
                        remove_cv_t<remove_reference_t<T_>>>>::value,
                    const absl::Status*, absl::Status*>,
      conditional_t<
          std::is_rvalue_reference<T_>::value, absl::Status&&,
          conditional_t<std::is_reference<T_>::value &&
                            !std::is_const<remove_reference_t<T_>>::value,
                        absl::Status&, const absl::Status&>>>;

  //  Convert C++ -> Python.
  static handle cast(const absl::Status* src, return_value_policy policy,
                     handle parent, bool throw_exception = true) {
    if (!src) return none().release();
    if (!throw_exception) {
      google::internal::CheckStatusModuleImported();
#if defined(PYBIND11_HAS_RETURN_VALUE_POLICY_CLIF_AUTOMATIC)
      if (src->ok() && policy == return_value_policy::_clif_automatic) {
        return pybind11_abseil::PyOkStatusSingleton();
      }
#endif
      // Preserve non-owning copy semantics for automatic / automatic_reference;
      // honor explicit pointer ownership or reference policies only.
      if (policy == return_value_policy::take_ownership ||
          policy == return_value_policy::reference ||
          policy == return_value_policy::reference_internal) {
        return type_caster_base<absl::Status>::cast(src, policy, parent);
      }
      return type_caster_base<absl::Status>::cast(*src, policy, parent);
    }
    std::unique_ptr<const absl::Status> owner(
        policy == return_value_policy::take_ownership ? src : nullptr);
    return cast_impl(*src, policy, parent, throw_exception);
  }

  static handle cast(const absl::Status& src, return_value_policy policy,
                     handle parent, bool throw_exception = true) {
    return cast_impl(src, policy, parent, throw_exception);
  }

  static handle cast(absl::Status&& src, return_value_policy policy,
                     handle parent, bool throw_exception = true) {
    return cast_impl(std::move(src), policy, parent, throw_exception);
  }

  // Convert Python -> C++.
  // Free-threading (Py_GIL_DISABLED): const and by-value conversions of Status
  // objects are safe against concurrent Python mutations; mutable
  // absl::Status& / absl::Status* bindings expose the live object and require
  // external synchronization.
  bool load(handle src, bool convert) {
    if (type_caster_base<absl::Status>::load(src, convert)) {
      // Behavior change 2023-02-09: previously `value` was simply left as
      // `nullptr`.
      if (!value) {
        value = const_cast<absl::Status*>(pybind11_abseil::OkStatusSingleton());
        const_ptr_ = pybind11_abseil::OkStatusSingleton();
        is_immutable_ = true;
        return true;
      }
      if (value == pybind11_abseil::OkStatusSingleton() ||
          pybind11_abseil::IsPyOkStatusSingleton(src.ptr())) {
        const_ptr_ = pybind11_abseil::OkStatusSingleton();
        is_immutable_ = true;
        return true;
      }
#if defined(Py_GIL_DISABLED)
      {
        scoped_critical_section lock(src);
        owned_storage_ = *static_cast<const absl::Status*>(value);
      }
      const_ptr_ = &owned_storage_;
      owns_storage_ = true;
#else
      const_ptr_ = static_cast<const absl::Status*>(value);
#endif
      return true;
    }
    if (convert) {
      absl::StatusOr<std::pair<PyObject*, void*>> void_ptr =
          pybind11_abseil::cpp_capsule_tools::VoidPtrFromCapsule(
              src.ptr(), "::absl::Status", "as_absl_Status");
      if (void_ptr.ok()) {
        if (void_ptr.value().first != nullptr) {
          capsule_guard_ = reinterpret_steal<object>(void_ptr.value().first);
        }
        value = void_ptr.value().second;
        const_ptr_ = static_cast<const absl::Status*>(value);
        is_immutable_ = value == pybind11_abseil::OkStatusSingleton() ||
                        pybind11_abseil::IsPyOkStatusSingleton(src.ptr());
        if (!is_immutable_) {
          if (const auto* tinfo =
                  detail::get_type_info(typeid(absl::Status))) {
            handle registered = detail::get_object_handle(value, tinfo);
            if (registered) {
              if (pybind11_abseil::IsPyOkStatusSingleton(registered.ptr())) {
                const_ptr_ = pybind11_abseil::OkStatusSingleton();
                is_immutable_ = true;
              } else {
#if defined(Py_GIL_DISABLED)
                {
                  scoped_critical_section lock(registered);
                  owned_storage_ = *static_cast<const absl::Status*>(value);
                }
                const_ptr_ = &owned_storage_;
                owns_storage_ = true;
#endif
              }
            }
          }
        }
        return true;
      }
    }
    return false;
  }

  // Because type_caster<absl::Status> inherits from type_caster_base,
  // cast_is_temporary_value_reference is false and py::cast<const
  // absl::Status&/*>() / PYBIND11_OVERRIDE destroy the temporary type_caster
  // before the returned reference or pointer is used. Register any owned
  // snapshot or capsule guard with loader_life_support so it outlives the
  // caster.
  explicit operator const absl::Status*() { return ExportConstPtr(); }
  explicit operator absl::Status*() {
    if (value == nullptr || is_immutable_) {
      throw reference_cast_error();
    }
    if (capsule_guard_) {
      loader_life_support::add_patient(capsule_guard_);
      capsule_guard_ = object();
    }
    return static_cast<absl::Status*>(value);
  }
  explicit operator const absl::Status&() { return *ExportConstPtr(); }
  explicit operator absl::Status&() {
    if (value == nullptr || is_immutable_) {
      throw reference_cast_error();
    }
    if (capsule_guard_) {
      loader_life_support::add_patient(capsule_guard_);
      capsule_guard_ = object();
    }
    return *static_cast<absl::Status*>(value);
  }
  explicit operator absl::Status&&() && {
    if (owns_storage_) {
      return std::move(owned_storage_);
    }
    owned_storage_ = *const_ptr_;
    owns_storage_ = true;
    return std::move(owned_storage_);
  }

 private:
  const absl::Status* ExportConstPtr() {
    if (owns_storage_) {
      auto* heap_status = new absl::Status(std::move(owned_storage_));
      PyObject* cap =
          PyCapsule_New(heap_status, /*name=*/nullptr, [](PyObject* capsule) {
            delete static_cast<absl::Status*>(
                PyCapsule_GetPointer(capsule, nullptr));
          });
      if (cap == nullptr) {
        delete heap_status;
        throw error_already_set();
      }
      object cap_guard = reinterpret_steal<object>(cap);
      loader_life_support::add_patient(cap_guard);
      const_ptr_ = heap_status;
      owns_storage_ = false;
      return const_ptr_;
    }
    if (capsule_guard_) {
      loader_life_support::add_patient(capsule_guard_);
      capsule_guard_ = object();
    }
    return const_ptr_;
  }

  const absl::Status* const_ptr_ = nullptr;
  absl::Status owned_storage_;
  object capsule_guard_;
  bool owns_storage_ = false;
  bool is_immutable_ = false;
  template <typename CType>
  static handle cast_impl(CType&& src, return_value_policy policy,
                          handle parent, bool throw_exception) {
    google::internal::CheckStatusModuleImported();
#if defined(PYBIND11_HAS_RETURN_VALUE_POLICY_CLIF_AUTOMATIC)
    if (src.ok() && policy == return_value_policy::_clif_automatic) {
      return pybind11_abseil::PyOkStatusSingleton();
    }
#endif
    if (!throw_exception) {
      // Use the built-in/standard pybind11 caster.
      return type_caster_base<absl::Status>::cast(std::forward<CType>(src),
                                                  policy, parent);
    } else if (!src.ok()) {
      // Convert a non-ok status into an exception.
      throw google::StatusNotOk(std::forward<CType>(src));
    } else {
      // Return none for an ok status.
      return none().release();
    }
  }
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
}  // namespace pybind11

#endif  // PYBIND11_ABSEIL_STATUS_CASTER_H_
