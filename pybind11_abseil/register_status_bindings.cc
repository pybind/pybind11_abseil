#include "pybind11_abseil/register_status_bindings.h"

#include <pybind11/critical_section.h>
#include <pybind11/embed.h>
#include <pybind11/pybind11.h>

#include <atomic>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/cord.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "pybind11_abseil/absl_casters.h"
#include "pybind11_abseil/atomic_py_object_slot.h"
#include "pybind11_abseil/init_from_tag.h"
#include "pybind11_abseil/no_throw_status.h"
#include "pybind11_abseil/ok_status_singleton_lib.h"
#include "pybind11_abseil/status_caster.h"
#include "pybind11_abseil/status_not_ok_exception.h"
#include "pybind11_abseil/utils_pybind11_absl.h"

namespace pybind11 {
namespace google {
namespace {

using ::pybind11_abseil::internal::AtomicPyObjectSlot;

constexpr const char* kStatusCapsuleName = "::absl::Status";

AtomicPyObjectSlot g_this_module;
AtomicPyObjectSlot g_status_not_ok_type;
std::atomic<PyTypeObject*> g_status_type{nullptr};
AtomicPyObjectSlot g_ok_status_singleton;

void DecrefStatusCapsuleContext(PyObject* capsule) {
  PyObject* owner = static_cast<PyObject*>(PyCapsule_GetContext(capsule));
  Py_XDECREF(owner);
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
  // Points to the PyCapsule (either the input obj itself or capsule.ptr()).
  PyObject* capsule_ptr = nullptr;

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
    return {static_cast<absl::Status*>(ptr), object(), obj};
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
  PyObject* cap_ptr = capsule.ptr();
  return {static_cast<absl::Status*>(ptr), std::move(capsule), cap_ptr};
}

bool IsImmutableStatus(PyObject* obj) {
  return obj == g_ok_status_singleton.Load();
}

#if defined(Py_GIL_DISABLED)
handle MutableLockTarget(PyObject* obj) {
  return IsImmutableStatus(obj) ? handle{} : handle(obj);
}

handle CapsuleLockTarget(PyObject* capsule) {
  if (capsule != nullptr && PyCapsule_CheckExact(capsule) &&
      PyCapsule_GetDestructor(capsule) == &DecrefStatusCapsuleContext) {
    if (auto* owner = static_cast<PyObject*>(PyCapsule_GetContext(capsule))) {
      return MutableLockTarget(owner);
    }
  }
  return handle{};
}
#else
handle MutableLockTarget(PyObject*) { return handle{}; }
handle CapsuleLockTarget(PyObject*) { return handle{}; }
#endif

absl::Status* UnwrapPybindStatus(PyObject* obj) {
  PyTypeObject* tp = g_status_type.load(std::memory_order_acquire);
  if (tp == nullptr || PyObject_TypeCheck(obj, tp) == 0) {
    return nullptr;
  }
  detail::type_caster_base<absl::Status> base_caster;
  if (!base_caster.load(handle(obj), /*convert=*/false)) {
    return nullptr;
  }
  return static_cast<absl::Status*>(base_caster);
}

absl::Status* GetMutableStatusPtr(PyObject* obj) {
  if (IsImmutableStatus(obj)) {
    return nullptr;
  }
  absl::Status* ptr = UnwrapPybindStatus(obj);
  if (ptr == pybind11_abseil::OkStatusSingleton()) {
    return nullptr;
  }
  return ptr;
}

// Invokes fn(const absl::Status*) with a pointer to the underlying status
// (holding the object's critical section or keeping its capsule alive for the
// duration of fn), or nullptr if obj is None or not a status/capsule.
// fn must be pure C++ (no Python calls or nested object locks).
template <typename Fn>
auto InspectPossibleStatus(handle obj, Fn&& fn) {
  if (obj.is_none()) {
    return fn(static_cast<const absl::Status*>(nullptr));
  }
  if (const absl::Status* ptr = UnwrapPybindStatus(obj.ptr()); ptr != nullptr) {
    scoped_critical_section lock(MutableLockTarget(obj.ptr()));
    return fn(ptr);
  }
  ExtractedStatusCapsule extracted =
      ExtractStatusCapsule(obj.ptr(), /*enable_as_capsule_method=*/true);
  if (!extracted) {
    return fn(static_cast<const absl::Status*>(nullptr));
  }
  scoped_critical_section lock(CapsuleLockTarget(extracted.capsule_ptr));
  return fn(static_cast<const absl::Status*>(extracted.ptr));
}

bool CopyStatusOrCapsule(PyObject* obj, absl::Status* out) {
  return InspectPossibleStatus(handle(obj), [out](const absl::Status* status) {
    if (status == nullptr) {
      return false;
    }
    *out = *status;
    return true;
  });
}

template <typename Fn>
auto ReadStatus(handle self_h, Fn&& fn) {
  const absl::Status* ptr = UnwrapPybindStatus(self_h.ptr());
  if (ptr == nullptr) {
    throw type_error("Expected absl::Status instance.");
  }
  scoped_critical_section lock(MutableLockTarget(self_h.ptr()));
  return fn(*ptr);
}

absl::Status SnapshotSelf(handle self_h) {
  const absl::Status* ptr = UnwrapPybindStatus(self_h.ptr());
  if (ptr == nullptr) {
    throw type_error("Expected absl::Status instance.");
  }
  scoped_critical_section lock(MutableLockTarget(self_h.ptr()));
  return *ptr;
}

// Returns false if status_or represents a non-ok status object, and true in all
// other cases (including the case that this is passed a non-status object).
bool IsOk(handle status_or) {
  return InspectPossibleStatus(status_or, [](const absl::Status* status) {
    // "Not a status" means "ok" for StatusOr.
    return status == nullptr || status->ok();
  });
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

void def_status_factory(
    module& m, const char* name,
    absl::Status (*absl_status_factory)(absl::string_view message)) {
  m.def(
      name,
      [absl_status_factory](absl::string_view message) {
        return DoNotThrowStatus(absl_status_factory(message));
      },
      arg("message"));
}

// https://stackoverflow.com/questions/2590677/how-do-i-combine-hash-values-in-c0x
std::size_t boost_hash_combine(std::size_t lhs, std::size_t rhs) {
  lhs ^= rhs + 0x9e3779b9 + (lhs << 6) + (lhs >> 2);
  return lhs;
}

handle ThisModule(handle m = nullptr) {
  if (m) {
    return handle(
        g_this_module.GetBorrowed([m]() { return m.inc_ref().ptr(); }));
  }
  return handle(g_this_module.Load());
}

handle PyStatusNotOkTypeInUse() {
  return handle(g_status_not_ok_type.GetBorrowed([]() {
    object module_in_use;

    // Import any module with a derived or alternative StatusNotOk type here
    // and assign to module_in_use.

    if (!module_in_use) {
      module_in_use = reinterpret_borrow<object>(ThisModule());
      if (!module_in_use) {
        throw std::runtime_error(
            "Internal error: ThisModule() undefined (" __FILE__ ":" +
            std::to_string(__LINE__) + ")");
      }
    }
    // Intentionally leak this Python reference:
    // https://google.github.io/styleguide/cppguide.html#Static_and_Global_Variables
    return object(module_in_use.attr("StatusNotOk")).release().ptr();
  }));
}
}  // namespace

namespace internal {

void RegisterStatusBindings(module m) {
  ThisModule(m);

  enum_<InitFromTag>(m, "InitFromTag")
      .value("capsule", InitFromTag::capsule)
      .value("capsule_direct_only", InitFromTag::capsule_direct_only)
      .value("serialized", InitFromTag::serialized);

  enum_<absl::StatusCode>(m, "StatusCode")
      .value("OK", absl::StatusCode::kOk)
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
      .def(init())
      .def(init([](InitFromTag init_from_tag, const object& obj) {
             switch (init_from_tag) {
               case InitFromTag::capsule:
               case InitFromTag::capsule_direct_only: {
                 bool enable_as_capsule_method =
                     (init_from_tag == InitFromTag::capsule);
                 if (enable_as_capsule_method) {
                   if (absl::Status* direct_ptr = UnwrapPybindStatus(obj.ptr());
                       direct_ptr != nullptr) {
                     scoped_critical_section lock(MutableLockTarget(obj.ptr()));
                     return std::make_unique<absl::Status>(*direct_ptr);
                   }
                 }
                 std::string error_msg;
                 ExtractedStatusCapsule extracted = ExtractStatusCapsule(
                     obj.ptr(), enable_as_capsule_method, &error_msg);
                 if (!extracted) {
                   throw value_error(std::move(error_msg));
                 }
                 scoped_critical_section lock(
                     CapsuleLockTarget(extracted.capsule_ptr));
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
                 auto status = std::unique_ptr<absl::Status>{
                     new absl::Status{code, message}};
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
            if (!other_h.is_none() &&
                !CopyStatusOrCapsule(other_h.ptr(), &other)) {
              throw type_error("Expected absl::Status for other.");
            }
            absl::Status* self = GetMutableStatusPtr(self_h.ptr());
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
            (void)with_source_location;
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
                    handle py_singleton(pybind11_abseil::PyOkStatusSingleton());
                    if (!py_singleton) {
                      throw error_already_set();
                    }
                    return py_singleton;
                  })
      .def("raw_code",
           [](handle self_h) {
             return ReadStatus(
                 self_h, [](const absl::Status& s) { return s.raw_code(); });
           })
      .def("IgnoreError",
           [](handle self_h) {
             ReadStatus(self_h, [](const absl::Status& s) { s.IgnoreError(); });
           })
      .def(
          "SetPayload",
          [](handle self_h, absl::string_view type_url,
             absl::string_view payload) {
            absl::Status* self = GetMutableStatusPtr(self_h.ptr());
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
            absl::Status* self = GetMutableStatusPtr(self_h.ptr());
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
             return InspectPossibleStatus(
                 rhs, [&self](const absl::Status* rhs_ptr) {
                   return rhs_ptr != nullptr && *rhs_ptr == self;
                 });
           })
      .def("__hash__",
           [](handle self_h) {
             absl::Status s = SnapshotSelf(self_h);
             // Payload is ignored intentionally to minimize runtime.
             return boost_hash_combine(
                 std::hash<int>{}(s.raw_code()),
                 std::hash<std::string_view>{}(s.message()));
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
        const absl::Status* self = UnwrapPybindStatus(self_h.ptr());
        if (self == nullptr) {
          throw type_error("Expected absl::Status instance.");
        }
        PyObject* capsule =
            PyCapsule_New(const_cast<void*>(static_cast<const void*>(self)),
                          kStatusCapsuleName, &DecrefStatusCapsuleContext);
        if (capsule == nullptr) {
          throw error_already_set();
        }
        Py_INCREF(self_h.ptr());
        if (PyCapsule_SetContext(capsule, self_h.ptr()) != 0) {
          Py_DECREF(self_h.ptr());
          Py_DECREF(capsule);
          throw error_already_set();
        }
        return reinterpret_steal<object>(capsule);
      });

  py_class_status.def("__str__",
       [](handle self_h) {
         absl::Status s = SnapshotSelf(self_h);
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
          return self._status == other._status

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
      PyErr_SetObject(PyStatusNotOkTypeInUse().ptr(),
                      PyStatusNotOkTypeInUse()(
                          google::NoThrowStatus<absl::Status>(e.status()))
                          .ptr());
    }
  });

  m.def("BuildStatusNotOk", [](absl::StatusCode code, const std::string& msg) {
    return PyStatusNotOkTypeInUse()(
        google::NoThrowStatus<absl::Status>(absl::Status(code, msg)));
  });

  m.def("_make_py_ok_status_singleton", []() {
    PyObject* published = g_ok_status_singleton.GetBorrowed([]() {
      return detail::type_caster_base<absl::Status>::cast(
                 pybind11_abseil::OkStatusSingleton(),
                 return_value_policy::reference, handle{})
          .ptr();
    });
    if (published == nullptr) {
      throw error_already_set();
    }
    return reinterpret_borrow<object>(published);
  });
}

}  // namespace internal
}  // namespace google
}  // namespace pybind11
