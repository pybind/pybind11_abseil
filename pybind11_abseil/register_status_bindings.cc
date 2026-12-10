#include "pybind11_abseil/register_status_bindings.h"

#include <pybind11/critical_section.h>
#include <pybind11/embed.h>
#include <pybind11/pybind11.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/attributes.h"
#include "absl/base/const_init.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/strings/cord.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/synchronization/mutex.h"
#include "pybind11_abseil/absl_casters.h"
#include "pybind11_abseil/init_from_tag.h"
#include "pybind11_abseil/native_status/api.h"
#include "pybind11_abseil/ok_status_singleton_lib.h"
#include "pybind11_abseil/status_not_ok_exception.h"
#include "pybind11_abseil/utils_pybind11_absl.h"

namespace pybind11 {
namespace google {
namespace {

constexpr int kNumCanonicalStatusCodes = 17;
constexpr const char* kCanonicalStatusCodeNames[kNumCanonicalStatusCodes] = {
    "OK",
    "CANCELLED",
    "UNKNOWN",
    "INVALID_ARGUMENT",
    "DEADLINE_EXCEEDED",
    "NOT_FOUND",
    "ALREADY_EXISTS",
    "PERMISSION_DENIED",
    "RESOURCE_EXHAUSTED",
    "FAILED_PRECONDITION",
    "ABORTED",
    "OUT_OF_RANGE",
    "UNIMPLEMENTED",
    "INTERNAL",
    "UNAVAILABLE",
    "DATA_LOSS",
    "UNAUTHENTICATED",
};

constexpr const char* kStatusCapsuleName = "::absl::Status";

std::atomic<PyObject*> g_this_module{nullptr};
std::atomic<PyObject*> g_status_not_ok_type{nullptr};
std::atomic<PyTypeObject*> g_status_type{nullptr};
std::atomic<PyTypeObject*> g_status_code_type{nullptr};
std::array<PyObject*, kNumCanonicalStatusCodes> g_status_code_members{};
std::atomic<PyObject*> g_ok_status_singleton{nullptr};

ABSL_CONST_INIT absl::Mutex g_immutable_mutex(absl::kConstInit);
absl::NoDestructor<absl::flat_hash_set<PyObject*>> g_immutable_borrowed;
std::atomic<std::size_t> g_immutable_borrowed_count{0};

void DecrefStatusCapsuleContext(PyObject* capsule) {
  PyObject* owner = static_cast<PyObject*>(PyCapsule_GetContext(capsule));
  Py_XDECREF(owner);
}

void EraseImmutableBorrowedCapsule(PyObject* capsule) {
  PyObject* status_obj =
      static_cast<PyObject*>(PyCapsule_GetPointer(capsule, nullptr));
  if (status_obj == nullptr) {
    PyErr_Clear();
    return;
  }
  absl::MutexLock lock(g_immutable_mutex);
  if (g_immutable_borrowed->erase(status_obj) > 0) {
    g_immutable_borrowed_count.fetch_sub(1, std::memory_order_release);
  }
}

PyObject* PublishOnce(std::atomic<PyObject*>& slot, PyObject* candidate) {
  PyObject* expected = nullptr;
  if (slot.compare_exchange_strong(expected, candidate,
                                   std::memory_order_release,
                                   std::memory_order_acquire)) {
    return candidate;
  }
  Py_DECREF(candidate);
  return expected;
}

std::string PyObjectClassName(PyObject* obj) {
  PyObject* type_obj = reinterpret_cast<PyObject*>(Py_TYPE(obj));
  PyObject* name_obj = PyObject_GetAttrString(type_obj, "__name__");
  if (name_obj == nullptr) {
    PyErr_Clear();
    return "<unknown>";
  }
  Py_ssize_t size = 0;
  const char* utf8 = PyUnicode_AsUTF8AndSize(name_obj, &size);
  std::string result = utf8 != nullptr
                           ? std::string(utf8, static_cast<std::size_t>(size))
                           : "<unknown>";
  if (utf8 == nullptr) {
    PyErr_Clear();
  }
  Py_DECREF(name_obj);
  return result;
}

std::string QuotedNameOrNull(const char* name) {
  if (name == nullptr) {
    return "NULL";
  }
  return absl::StrCat("\"", name, "\"");
}

struct ExtractedStatusCapsule {
  absl::Status* ptr = nullptr;
  // Keeps any capsule returned by obj.as_absl_Status() (and its context owner)
  // alive until the caller finishes dereferencing ptr.
  object capsule;

  explicit operator bool() const noexcept { return ptr != nullptr; }
};

ExtractedStatusCapsule ExtractStatusCapsule(PyObject* obj,
                                            bool enable_as_capsule_method,
                                            std::string* error_out = nullptr) {
  if (PyCapsule_CheckExact(obj)) {
    void* ptr = PyCapsule_GetPointer(obj, kStatusCapsuleName);
    if (PyErr_Occurred()) {
      PyErr_Clear();
      if (error_out != nullptr) {
        *error_out = absl::StrCat("obj is a capsule with name ",
                                  QuotedNameOrNull(PyCapsule_GetName(obj)),
                                  " but \"::absl::Status\" is expected.");
      }
      return {};
    }
    return {static_cast<absl::Status*>(ptr), object()};
  }
  if (!enable_as_capsule_method) {
    if (error_out != nullptr) {
      *error_out =
          absl::StrCat(PyObjectClassName(obj), " object is not a capsule.");
    }
    return {};
  }
  object capsule;
  if (error_out == nullptr) {
    if (PyObject_HasAttrString(obj, "as_absl_Status") <= 0) {
      return {};
    }
    PyObject* method = PyObject_GetAttrString(obj, "as_absl_Status");
    if (method == nullptr) {
      PyErr_Clear();
      return {};
    }
    PyObject* raw_cap = PyObject_CallNoArgs(method);
    Py_DECREF(method);
    if (raw_cap == nullptr) {
      PyErr_Clear();
      return {};
    }
    capsule = reinterpret_steal<object>(raw_cap);
  } else {
    PyObject* raw_cap = PyObject_CallMethod(obj, "as_absl_Status", nullptr);
    if (raw_cap == nullptr) {
#if PY_VERSION_HEX >= 0x030C0000
      object exc = reinterpret_steal<object>(PyErr_GetRaisedException());
#else
      PyObject* ptype = nullptr;
      PyObject* pvalue = nullptr;
      PyObject* ptraceback = nullptr;
      PyErr_Fetch(&ptype, &pvalue, &ptraceback);
      PyErr_NormalizeException(&ptype, &pvalue, &ptraceback);
      object exc = reinterpret_steal<object>(pvalue);
      Py_XDECREF(ptype);
      Py_XDECREF(ptraceback);
#endif
      std::string exc_type = exc ? PyObjectClassName(exc.ptr()) : "<unknown>";
      std::string exc_msg = "<message unavailable>";
      if (exc) {
        PyObject* str_obj = PyObject_Str(exc.ptr());
        if (str_obj != nullptr) {
          Py_ssize_t size = 0;
          const char* utf8 = PyUnicode_AsUTF8AndSize(str_obj, &size);
          if (utf8 != nullptr) {
            exc_msg.assign(utf8, static_cast<std::size_t>(size));
          } else {
            PyErr_Clear();
          }
          Py_DECREF(str_obj);
        } else {
          PyErr_Clear();
        }
      }
      *error_out = absl::StrCat(PyObjectClassName(obj),
                                ".as_absl_Status() call failed: ", exc_type,
                                ": ", exc_msg);
      return {};
    }
    capsule = reinterpret_steal<object>(raw_cap);
  }
  if (!PyCapsule_CheckExact(capsule.ptr())) {
    if (error_out != nullptr) {
      *error_out = absl::StrCat(
          PyObjectClassName(obj), ".as_absl_Status() returned an object (",
          PyObjectClassName(capsule.ptr()), ") that is not a capsule.");
    }
    return {};
  }
  void* ptr = PyCapsule_GetPointer(capsule.ptr(), kStatusCapsuleName);
  if (PyErr_Occurred()) {
    PyErr_Clear();
    if (error_out != nullptr) {
      *error_out =
          absl::StrCat(PyObjectClassName(obj),
                       ".as_absl_Status() returned a capsule with name ",
                       QuotedNameOrNull(PyCapsule_GetName(capsule.ptr())),
                       " but \"::absl::Status\" is expected.");
    }
    return {};
  }
  return {static_cast<absl::Status*>(ptr), std::move(capsule)};
}

bool IsImmutableStatus(PyObject* obj) {
  if (obj == g_ok_status_singleton.load(std::memory_order_acquire)) {
    return true;
  }
  if (g_immutable_borrowed_count.load(std::memory_order_acquire) == 0) {
    return false;
  }
  absl::MutexLock lock(g_immutable_mutex);
  return g_immutable_borrowed->contains(obj);
}

#if defined(Py_GIL_DISABLED)
handle MutableLockTarget(PyObject* obj) {
  return IsImmutableStatus(obj) ? handle{} : handle(obj);
}
#else
handle MutableLockTarget(PyObject*) { return handle{}; }
#endif

int ApiIsStatus(PyObject* obj) {
  PyTypeObject* tp = g_status_type.load(std::memory_order_acquire);
  return (tp != nullptr && PyObject_TypeCheck(obj, tp) != 0) ? 1 : 0;
}

absl::Status* UnwrapPybindStatus(PyObject* obj) {
  if (ApiIsStatus(obj) == 0) {
    return nullptr;
  }
  detail::type_caster_base<absl::Status> base_caster;
  if (!base_caster.load(handle(obj), /*convert=*/false)) {
    return nullptr;
  }
  return static_cast<absl::Status*>(base_caster);
}

const absl::Status* ApiGetConstStatusPtr(PyObject* obj) {
  return UnwrapPybindStatus(obj);
}

absl::Status* ApiGetMutableStatusPtr(PyObject* obj) {
  if (IsImmutableStatus(obj)) {
    return nullptr;
  }
  return UnwrapPybindStatus(obj);
}

const absl::Status* ApiGetImmutableStatusPtr(PyObject* obj) {
  const absl::Status* ptr = UnwrapPybindStatus(obj);
  if (ptr == nullptr) {
    return nullptr;
  }
#if defined(Py_GIL_DISABLED)
  return IsImmutableStatus(obj) ? ptr : nullptr;
#else
  return ptr;
#endif
}

int ApiCopyStatus(PyObject* obj, absl::Status* out, PyAbslStatusCopyMode mode) {
  if (absl::Status* ptr = UnwrapPybindStatus(obj); ptr != nullptr) {
    scoped_critical_section lock(MutableLockTarget(obj));
    *out = *ptr;
    return 1;
  }
  if (mode == kPyAbslStatusCopyDirectOnly) {
    return 0;
  }
  ExtractedStatusCapsule extracted =
      ExtractStatusCapsule(obj, /*enable_as_capsule_method=*/true);
  if (!extracted) {
    return 0;
  }
  *out = *extracted.ptr;
  return 1;
}

int ApiStatusCodeFromPy(PyObject* obj, absl::StatusCode* out) {
  PyTypeObject* tp = g_status_code_type.load(std::memory_order_acquire);
  if (tp == nullptr) {
    PyErr_SetString(PyExc_SystemError, "Status module is not initialized.");
    return -1;
  }
  if (Py_TYPE(obj) != tp) {
    return 0;
  }
  for (int i = 0; i < kNumCanonicalStatusCodes; ++i) {
    if (g_status_code_members[i] == obj) {
      *out = static_cast<absl::StatusCode>(i);
      return 1;
    }
  }
  PyErr_SetString(PyExc_ValueError, "Unknown StatusCode member.");
  return -1;
}

PyObject* ApiStatusCodeToPy(absl::StatusCode code) {
  const int code_int = static_cast<int>(code);
  if (code_int < 0 || code_int >= kNumCanonicalStatusCodes) {
    PyErr_Format(PyExc_ValueError,
                 "code_int=%d is not a valid absl::StatusCode", code_int);
    return nullptr;
  }
  return Py_NewRef(g_status_code_members[code_int]);
}

PyObject* ApiFromStatus(absl::Status status) {
  try {
    handle h = detail::type_caster_base<absl::Status>::cast(
        std::move(status), return_value_policy::move, handle());
    if (!h) {
      if (!PyErr_Occurred()) {
        PyErr_SetString(PyExc_RuntimeError,
                        "Failed to construct Python absl::Status.");
      }
      return nullptr;
    }
    return h.ptr();
  } catch (error_already_set& e) {
    e.restore();
    return nullptr;
  } catch (const std::exception& e) {
    PyErr_SetString(PyExc_RuntimeError, e.what());
    return nullptr;
  }
}

PyObject* ApiFromStatusRef(absl::Status& status, PyObject* keep_alive) {
  try {
    handle h = detail::type_caster_base<absl::Status>::cast(
        &status, return_value_policy::reference, handle());
    if (!h) {
      if (!PyErr_Occurred()) {
        PyErr_SetString(PyExc_RuntimeError,
                        "Failed to wrap mutable absl::Status reference.");
      }
      return nullptr;
    }
    if (keep_alive != nullptr) {
      detail::keep_alive_impl(h, handle(keep_alive));
    }
    return h.ptr();
  } catch (error_already_set& e) {
    e.restore();
    return nullptr;
  } catch (const std::exception& e) {
    PyErr_SetString(PyExc_RuntimeError, e.what());
    return nullptr;
  }
}

PyObject* ApiFromStatusConstRef(const absl::Status& status,
                                PyObject* keep_alive) {
  try {
    handle h = detail::type_caster_base<absl::Status>::cast(
        &status, return_value_policy::reference, handle());
    if (!h) {
      if (!PyErr_Occurred()) {
        PyErr_SetString(PyExc_RuntimeError,
                        "Failed to wrap const absl::Status reference.");
      }
      return nullptr;
    }
    object marker = reinterpret_steal<object>(
        PyCapsule_New(h.ptr(), nullptr, EraseImmutableBorrowedCapsule));
    if (!marker) {
      Py_DECREF(h.ptr());
      return nullptr;
    }
    {
      absl::MutexLock lock(g_immutable_mutex);
      g_immutable_borrowed->insert(h.ptr());
      g_immutable_borrowed_count.fetch_add(1, std::memory_order_release);
    }
    detail::keep_alive_impl(h, marker);
    if (keep_alive != nullptr) {
      detail::keep_alive_impl(h, handle(keep_alive));
    }
    return h.ptr();
  } catch (error_already_set& e) {
    e.restore();
    return nullptr;
  } catch (const std::exception& e) {
    PyErr_SetString(PyExc_RuntimeError, e.what());
    return nullptr;
  }
}

PyObject* ApiGetOkStatusSingleton() {
  PyObject* existing = g_ok_status_singleton.load(std::memory_order_acquire);
  if (existing != nullptr) {
    return Py_NewRef(existing);
  }
  try {
    handle h = detail::type_caster_base<absl::Status>::cast(
        pybind11_abseil::OkStatusSingleton(), return_value_policy::reference,
        handle());
    if (!h) {
      if (!PyErr_Occurred()) {
        PyErr_SetString(PyExc_RuntimeError,
                        "Failed to construct OkStatus singleton.");
      }
      return nullptr;
    }
    PyObject* published = PublishOnce(g_ok_status_singleton, h.ptr());
    return Py_NewRef(published);
  } catch (error_already_set& e) {
    e.restore();
    return nullptr;
  } catch (const std::exception& e) {
    PyErr_SetString(PyExc_RuntimeError, e.what());
    return nullptr;
  }
}

PyObject* ResolveStatusNotOkType() {
  PyObject* cached = g_status_not_ok_type.load(std::memory_order_acquire);
  if (cached != nullptr) {
    return cached;
  }

  PyObject* resolved = nullptr;
  // Import any module with a derived or alternative StatusNotOk type here
  // and resolve StatusNotOk from it.

  if (resolved == nullptr) {
    PyObject* this_mod = g_this_module.load(std::memory_order_acquire);
    if (this_mod == nullptr) {
      PyErr_SetString(PyExc_RuntimeError,
                      "Internal error: status module undefined.");
      return nullptr;
    }
    resolved = PyObject_GetAttrString(this_mod, "StatusNotOk");
    if (resolved == nullptr) {
      return nullptr;
    }
  }
  // Intentionally leak one reference for process lifetime:
  // https://google.github.io/styleguide/cppguide.html#Static_and_Global_Variables
  return PublishOnce(g_status_not_ok_type, resolved);
}

int ApiSetErrorIfNotOk(absl::Status status) {
  if (status.ok()) {
    return 0;
  }
  PyObject* py_status = ApiFromStatus(std::move(status));
  if (py_status == nullptr) {
    return -1;
  }
  PyObject* exc_type = ResolveStatusNotOkType();
  if (exc_type == nullptr) {
    Py_DECREF(py_status);
    return -1;
  }
  PyObject* exc = PyObject_CallFunctionObjArgs(exc_type, py_status, nullptr);
  Py_DECREF(py_status);
  if (exc == nullptr) {
    return -1;
  }
  PyErr_SetObject(exc_type, exc);
  Py_DECREF(exc);
  return -1;
}

const PyAbslStatusApi kPybindStatusApi = {
    /*abi_version=*/kPyAbslStatusApiVersion,
    /*struct_size=*/sizeof(PyAbslStatusApi),
    /*is_status=*/ApiIsStatus,
    /*get_const_status_ptr=*/ApiGetConstStatusPtr,
    /*get_mutable_status_ptr=*/ApiGetMutableStatusPtr,
    /*copy_status=*/ApiCopyStatus,
    /*status_code_from_py=*/ApiStatusCodeFromPy,
    /*from_status=*/ApiFromStatus,
    /*from_status_ref=*/ApiFromStatusRef,
    /*from_status_const_ref=*/ApiFromStatusConstRef,
    /*get_ok_status_singleton=*/ApiGetOkStatusSingleton,
    /*status_code_to_py=*/ApiStatusCodeToPy,
    /*set_error_if_not_ok=*/ApiSetErrorIfNotOk,
    /*get_immutable_status_ptr=*/ApiGetImmutableStatusPtr,
};

// Returns false if status_or represents a non-ok status object, and true in all
// other cases (including the case that this is passed a non-status object).
bool IsOk(handle status_or) {
  if (status_or.is_none()) {
    return true;
  }
  if (const absl::Status* imm = ApiGetImmutableStatusPtr(status_or.ptr());
      imm != nullptr) {
    return imm->ok();
  }
  absl::Status copied;
  const int rc =
      ApiCopyStatus(status_or.ptr(), &copied, kPyAbslStatusCopyAllowCapsule);
  if (rc < 0) {
    throw error_already_set();
  }
  if (rc == 0) {
    // "Not a status" means "ok" for StatusOr.
    return true;
  }
  return copied.ok();
}

// Status factory wrappers.
//
// Abseil does not support taking the address of functions, per
// https://abseil.io/about/compatibility.  To avoid breakages, we wrap these
// factory functions so that we can use them unambiguously in the bindings
// below.
absl::Status WrapAbortedError(absl::string_view message) {
  return absl::AbortedError(message);
}
absl::Status WrapAlreadyExistsError(absl::string_view message) {
  return absl::AlreadyExistsError(message);
}
absl::Status WrapCancelledError(absl::string_view message) {
  return absl::CancelledError(message);
}
absl::Status WrapDataLossError(absl::string_view message) {
  return absl::DataLossError(message);
}
absl::Status WrapDeadlineExceededError(absl::string_view message) {
  return absl::DeadlineExceededError(message);
}
absl::Status WrapFailedPreconditionError(absl::string_view message) {
  return absl::FailedPreconditionError(message);
}
absl::Status WrapInternalError(absl::string_view message) {
  return absl::InternalError(message);
}
absl::Status WrapInvalidArgumentError(absl::string_view message) {
  return absl::InvalidArgumentError(message);
}
absl::Status WrapNotFoundError(absl::string_view message) {
  return absl::NotFoundError(message);
}
absl::Status WrapOutOfRangeError(absl::string_view message) {
  return absl::OutOfRangeError(message);
}
absl::Status WrapPermissionDeniedError(absl::string_view message) {
  return absl::PermissionDeniedError(message);
}
absl::Status WrapResourceExhaustedError(absl::string_view message) {
  return absl::ResourceExhaustedError(message);
}
absl::Status WrapUnauthenticatedError(absl::string_view message) {
  return absl::UnauthenticatedError(message);
}
absl::Status WrapUnavailableError(absl::string_view message) {
  return absl::UnavailableError(message);
}
absl::Status WrapUnimplementedError(absl::string_view message) {
  return absl::UnimplementedError(message);
}
absl::Status WrapUnknownError(absl::string_view message) {
  return absl::UnknownError(message);
}

template <typename Fn>
auto ReadStatus(handle self_h, Fn&& fn) {
  const absl::Status* ptr = ApiGetConstStatusPtr(self_h.ptr());
  if (ptr == nullptr) {
    throw type_error("Expected absl::Status instance.");
  }
  scoped_critical_section lock(MutableLockTarget(self_h.ptr()));
  return fn(*ptr);
}

absl::Status SnapshotSelf(handle self_h) {
  absl::Status out;
  const int rc = ApiCopyStatus(self_h.ptr(), &out, kPyAbslStatusCopyDirectOnly);
  if (rc < 0) {
    throw error_already_set();
  }
  if (rc == 0) {
    throw type_error("Expected absl::Status instance.");
  }
  return out;
}

void def_status_factory(
    module& m, const char* name,
    absl::Status (*absl_status_factory)(absl::string_view message)) {
  m.def(
      name,
      [absl_status_factory](absl::string_view message) {
        PyObject* obj = ApiFromStatus(absl_status_factory(message));
        if (obj == nullptr) {
          throw error_already_set();
        }
        return reinterpret_steal<object>(obj);
      },
      arg("message"));
}

// https://stackoverflow.com/questions/2590677/how-do-i-combine-hash-values-in-c0x
std::size_t boost_hash_combine(std::size_t lhs, std::size_t rhs) {
  lhs ^= rhs + 0x9e3779b9 + (lhs << 6) + (lhs >> 2);
  return lhs;
}
}  // namespace

namespace internal {

void RegisterStatusBindings(module m) {
  g_this_module.store(m.ptr(), std::memory_order_release);

  enum_<InitFromTag>(m, "InitFromTag")
      .value("capsule", InitFromTag::capsule)
      .value("capsule_direct_only", InitFromTag::capsule_direct_only)
      .value("serialized", InitFromTag::serialized);

  enum_<absl::StatusCode> py_enum_status_code(m, "StatusCode");
  py_enum_status_code.value("OK", absl::StatusCode::kOk)
      .value("CANCELLED", absl::StatusCode::kCancelled)
      .value("UNKNOWN", absl::StatusCode::kUnknown)
      .value("INVALID_ARGUMENT", absl::StatusCode::kInvalidArgument)
      .value("DEADLINE_EXCEEDED", absl::StatusCode::kDeadlineExceeded)
      .value("NOT_FOUND", absl::StatusCode::kNotFound)
      .value("ALREADY_EXISTS", absl::StatusCode::kAlreadyExists)
      .value("PERMISSION_DENIED", absl::StatusCode::kPermissionDenied)
      .value("RESOURCE_EXHAUSTED", absl::StatusCode::kResourceExhausted)
      .value("FAILED_PRECONDITION", absl::StatusCode::kFailedPrecondition)
      .value("ABORTED", absl::StatusCode::kAborted)
      .value("OUT_OF_RANGE", absl::StatusCode::kOutOfRange)
      .value("UNIMPLEMENTED", absl::StatusCode::kUnimplemented)
      .value("INTERNAL", absl::StatusCode::kInternal)
      .value("UNAVAILABLE", absl::StatusCode::kUnavailable)
      .value("DATA_LOSS", absl::StatusCode::kDataLoss)
      .value("UNAUTHENTICATED", absl::StatusCode::kUnauthenticated);

  for (int i = 0; i < kNumCanonicalStatusCodes; ++i) {
    g_status_code_members[i] =
        object(py_enum_status_code.attr(kCanonicalStatusCodeNames[i]))
            .release()
            .ptr();
  }
  g_status_code_type.store(
      reinterpret_cast<PyTypeObject*>(py_enum_status_code.ptr()),
      std::memory_order_release);

  m.def(
      "StatusCodeFromInt",
      [](int code_int) {
        auto code = absl::StatusCode(code_int);
        if (absl::StatusCodeToString(code).empty()) {
          // StatusCodeToString() seems to be the best available method for
          // this purpose.
          throw value_error(absl::StrCat("code_int=", code_int,
                                         " is not a valid absl::StatusCode"));
        }
        return code;
      },
      arg("code_int"));

  m.def(
      "StatusCodeAsInt",
      [](const absl::StatusCode& code) { return static_cast<int>(code); },
      arg("code"));

  class_<absl::Status> py_class_status(m, "Status");
  g_status_type.store(reinterpret_cast<PyTypeObject*>(py_class_status.ptr()),
                      std::memory_order_release);

  py_class_status.def(init())
      .def(init([](InitFromTag init_from_tag, const object& obj) {
             switch (init_from_tag) {
               case InitFromTag::capsule:
               case InitFromTag::capsule_direct_only: {
                 const bool enable_as_capsule_method =
                     (init_from_tag == InitFromTag::capsule);
                 if (enable_as_capsule_method) {
                   absl::Status copied;
                   const int rc = ApiCopyStatus(obj.ptr(), &copied,
                                                kPyAbslStatusCopyDirectOnly);
                   if (rc < 0) {
                     throw error_already_set();
                   }
                   if (rc > 0) {
                     return std::make_unique<absl::Status>(std::move(copied));
                   }
                 }
                 std::string error_msg;
                 ExtractedStatusCapsule extracted = ExtractStatusCapsule(
                     obj.ptr(), enable_as_capsule_method, &error_msg);
                 if (!extracted) {
                   throw value_error(std::move(error_msg));
                 }
                 return std::make_unique<absl::Status>(*extracted.ptr);
               }
               case InitFromTag::serialized: {
                 auto state = cast<tuple>(obj);
                 if (len(state) != 3) {
                   throw value_error(
                       absl::StrCat("Unexpected len(state) == ", len(state),
                                    " [", __FILE__, ":", __LINE__, "]"));
                 }
                 auto code = cast<absl::StatusCode>(state[0]);
                 auto message = cast<std::string>(state[1]);
                 auto all_payloads = cast<tuple>(state[2]);
                 auto status = std::make_unique<absl::Status>(code, message);
                 for (auto ap_item_obj : all_payloads) {
                   auto ap_item_tup = cast<tuple>(ap_item_obj);
                   if (len(ap_item_tup) != 2) {
                     throw value_error(absl::StrCat(
                         "Unexpected len(tuple) == ", len(ap_item_tup),
                         " where (type_url, payload) is expected [", __FILE__,
                         ":", __LINE__, "]"));
                   }
                   auto type_url = cast<absl::string_view>(ap_item_tup[0]);
                   auto payload = cast<absl::string_view>(ap_item_tup[1]);
                   status->SetPayload(type_url, absl::Cord(payload));
                 }
                 return status;
               }
             }
             throw std::runtime_error(absl::StrCat(
                 "Meant to be unreachable [", __FILE__, ":", __LINE__, "]"));
           }),
           arg("init_from_tag"), arg("obj"))
      .def(init<absl::StatusCode, std::string>(), arg("code"), arg("msg"))
      .def("ok",
           [](handle self_h) {
             return ReadStatus(self_h,
                               [](const absl::Status& s) { return s.ok(); });
           })
      .def("code",
           [](handle self_h) {
             return ReadStatus(self_h,
                               [](const absl::Status& s) { return s.code(); });
           })
      .def("code_int",
           [](handle self_h) {
             return ReadStatus(self_h, [](const absl::Status& s) {
               return static_cast<int>(s.code());
             });
           })
      .def("message",
           [](handle self_h) {
             absl::Status s = SnapshotSelf(self_h);
             return decode_utf8_replace(s.message());
           })
      .def("message_bytes",
           [](handle self_h) {
             absl::Status s = SnapshotSelf(self_h);
             return bytes(s.message().data(), s.message().size());
           })
      .def(
          "update",
          [](handle self_h, handle other_h) {
            absl::Status other;
            if (!other_h.is_none()) {
              const int rc = ApiCopyStatus(other_h.ptr(), &other,
                                           kPyAbslStatusCopyAllowCapsule);
              if (rc < 0) {
                throw error_already_set();
              }
              if (rc == 0) {
                throw type_error("Expected absl::Status for other.");
              }
            }
            absl::Status* self = ApiGetMutableStatusPtr(self_h.ptr());
            if (self == nullptr) {
              throw type_error("Cannot modify immutable absl::Status.");
            }
            scoped_critical_section lock(self_h);
            self->Update(other);
          },
          arg("other"))
      .def(
          "to_string",
          [](handle self_h, bool with_source_location) {
            absl::Status s = SnapshotSelf(self_h);
            if (with_source_location) {
            }
            return decode_utf8_replace(s.ToString());
          },
          kw_only{}, arg("with_source_location") = false)
      .def("status_not_ok_str",
           [](handle self_h) {
             absl::Status s = SnapshotSelf(self_h);
             std::string code_str = absl::StatusCodeToString(s.code());
             if (code_str.empty()) {
               // This code is meant to be unreachable, but we want to produce
               // as much of the original error as possible even if this
               // assumption is violated.
               code_str = std::to_string(static_cast<int>(s.code()));
             }
             auto output = absl::StrCat(s.message(), " [", code_str, "]");
             return decode_utf8_replace(output);
           })
      .def_static("OkStatus",
                  []() {
                    PyObject* py_singleton = ApiGetOkStatusSingleton();
                    if (py_singleton == nullptr) {
                      throw error_already_set();
                    }
                    return reinterpret_steal<object>(py_singleton);
                  })
      .def("raw_code",
           [](handle self_h) {
             return ReadStatus(
                 self_h, [](const absl::Status& s) { return s.raw_code(); });
           })
      .def("IgnoreError", &absl::Status::IgnoreError)
      .def(
          "SetPayload",
          [](handle self_h, absl::string_view type_url,
             absl::string_view payload) {
            absl::Status* self = ApiGetMutableStatusPtr(self_h.ptr());
            if (self == nullptr) {
              throw type_error("Cannot modify immutable absl::Status.");
            }
            absl::Cord cord(payload);
            scoped_critical_section lock(self_h);
            self->SetPayload(type_url, std::move(cord));
          },
          arg("type_url"), arg("payload"))
      .def(
          "ErasePayload",
          [](handle self_h, absl::string_view type_url) {
            absl::Status* self = ApiGetMutableStatusPtr(self_h.ptr());
            if (self == nullptr) {
              throw type_error("Cannot modify immutable absl::Status.");
            }
            scoped_critical_section lock(self_h);
            return self->ErasePayload(type_url);
          },
          arg("type_url"))
      .def("AllPayloads",
           [](handle self_h) {
             absl::Status s = SnapshotSelf(self_h);
             list key_value_pairs;
             s.ForEachPayload([&key_value_pairs](absl::string_view key,
                                                 const absl::Cord& value) {
               key_value_pairs.append(make_tuple(bytes(std::string(key)),
                                                 bytes(std::string(value))));
             });
             // Make the order deterministic, especially long-term.
             key_value_pairs.attr("sort")();
             return tuple(key_value_pairs);
           })
      .def("__eq__",
           [](handle self_h, const object& rhs) {
             absl::Status self = SnapshotSelf(self_h);
             absl::Status rhs_copy;
             const int rc = ApiCopyStatus(rhs.ptr(), &rhs_copy,
                                          kPyAbslStatusCopyAllowCapsule);
             if (rc < 0) {
               throw error_already_set();
             }
             return rc > 0 && self == rhs_copy;
           })
      .def("__hash__",
           [](handle self_h) {
             // Payload is ignored intentionally to minimize runtime.
             return ReadStatus(self_h, [](const absl::Status& self) {
               return boost_hash_combine(
                   std::hash<int>{}(self.raw_code()),
                   std::hash<std::string_view>{}(self.message()));
             });
           })
      .def(
          "__reduce_ex__",
          [](const object& self, int) {
            return make_tuple(
                self.attr("__class__"),
                make_tuple(InitFromTag::serialized,
                           make_tuple(self.attr("code")(),
                                      self.attr("message_bytes")(),
                                      self.attr("AllPayloads")())));
          },
          arg("protocol") = -1)
      .def("as_absl_Status", [](handle self_h) -> object {
        const absl::Status* ptr = ApiGetConstStatusPtr(self_h.ptr());
        if (ptr == nullptr) {
          throw type_error("Expected absl::Status instance.");
        }
        PyObject* cap =
            PyCapsule_New(const_cast<absl::Status*>(ptr), kStatusCapsuleName,
                          DecrefStatusCapsuleContext);
        if (cap == nullptr) {
          throw error_already_set();
        }
        if (PyCapsule_SetContext(cap, Py_NewRef(self_h.ptr())) < 0) {
          Py_DECREF(cap);
          throw error_already_set();
        }
        return reinterpret_steal<object>(cap);
      });

  py_class_status.def("__str__",
       [](const absl::Status& s) {
         return decode_utf8_replace(s.ToString());
       });

  m.def("is_ok", &IsOk, arg("status_or"),
        "Returns false only if passed a non-ok status; otherwise returns true. "
        "This can be used on the return value of a function which returns a "
        "StatusOr without raising an exception. The .ok() method cannot be "
        "used in this case because an ok status is never returned; instead, a "
        "non-status object is returned, which doesn't have a .ok() method.");

  // Return canonical errors.
  def_status_factory(m, "aborted_error", WrapAbortedError);
  def_status_factory(m, "already_exists_error", WrapAlreadyExistsError);
  def_status_factory(m, "cancelled_error", WrapCancelledError);
  def_status_factory(m, "data_loss_error", WrapDataLossError);
  def_status_factory(m, "deadline_exceeded_error", WrapDeadlineExceededError);
  def_status_factory(m, "failed_precondition_error",
                     WrapFailedPreconditionError);
  def_status_factory(m, "internal_error", WrapInternalError);
  def_status_factory(m, "invalid_argument_error", WrapInvalidArgumentError);
  def_status_factory(m, "not_found_error", WrapNotFoundError);
  def_status_factory(m, "out_of_range_error", WrapOutOfRangeError);
  def_status_factory(m, "permission_denied_error", WrapPermissionDeniedError);
  def_status_factory(m, "resource_exhausted_error", WrapResourceExhaustedError);
  def_status_factory(m, "unauthenticated_error", WrapUnauthenticatedError);
  def_status_factory(m, "unavailable_error", WrapUnavailableError);
  def_status_factory(m, "unimplemented_error", WrapUnimplementedError);
  def_status_factory(m, "unknown_error", WrapUnknownError);

  // Having Python code embedded here is a compromise solution:
  // * Ideally the code would live in a .py file, where it is accessible to
  //   tooling such as linters or source code indexing systems.
  // * But that makes the dependency management in build systems much more
  //   complex.
  // * The embedded code fragment is small and expected to always stay small,
  //   having it here is most practical given current technologies (the lesser
  //   of two evils).
  pybind11::exec(R"(
      class StatusNotOk(Exception):

        def __init__(self, status):
          assert status is not None
          assert not status.ok()
          self._status = status
          Exception.__init__(self, str(self))

        @property
        def status(self):
          return self._status

        @property
        def code(self):
          # code is int by choice. Sorry it would be a major API break to make
          # this an enum.
          return self._status.raw_code()

        @property
        def message(self):
          return self._status.message()

        def __str__(self):
          return self._status.status_not_ok_str()

        def __eq__(self, other):
          if not isinstance(other, StatusNotOk):
            return NotImplemented
          lhs = Status(InitFromTag.capsule, self._status)
          rhs = Status(InitFromTag.capsule, other._status)
          return lhs == rhs

        def __reduce_ex__(self, protocol):
          del protocol
          return (type(self), (self._status,))
      )",
                 m.attr("__dict__"), m.attr("__dict__"));

  // Register a custom handler which converts a C++ StatusNotOk to a
  // PyStatusNotOk.
  register_exception_translator([](std::exception_ptr p) {
    try {
      if (p) std::rethrow_exception(p);
    } catch (const StatusNotOk& e) {
      if (e.status().ok()) {
        PyErr_SetString(PyExc_AssertionError,
                        "StatusNotOk constructed with OK status.");
        return;
      }
      ApiSetErrorIfNotOk(e.status());
    }
  });

  m.def("BuildStatusNotOk", [](absl::StatusCode code, const std::string& msg) {
    PyObject* exc_type = ResolveStatusNotOkType();
    if (exc_type == nullptr) {
      throw error_already_set();
    }
    PyObject* py_status = ApiFromStatus(absl::Status(code, msg));
    if (py_status == nullptr) {
      throw error_already_set();
    }
    PyObject* exc = PyObject_CallFunctionObjArgs(exc_type, py_status, nullptr);
    Py_DECREF(py_status);
    if (exc == nullptr) {
      throw error_already_set();
    }
    return reinterpret_steal<object>(exc);
  });

  m.def("_make_py_ok_status_singleton", []() {
    PyObject* singleton = ApiGetOkStatusSingleton();
    if (singleton == nullptr) {
      throw error_already_set();
    }
    return reinterpret_steal<object>(singleton);
  });

  PyObject* api_capsule =
      PyCapsule_New(const_cast<PyAbslStatusApi*>(&kPybindStatusApi),
                    pybind11_abseil::kStatusApiCapsuleName.data(), nullptr);
  if (api_capsule == nullptr) {
    throw error_already_set();
  }
  m.attr(pybind11_abseil::kStatusApiAttrName) =
      reinterpret_steal<object>(api_capsule);
}

}  // namespace internal
}  // namespace google
}  // namespace pybind11
