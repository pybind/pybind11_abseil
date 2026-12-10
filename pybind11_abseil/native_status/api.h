#ifndef PYBIND11_ABSEIL_NATIVE_STATUS_API_H_
#define PYBIND11_ABSEIL_NATIVE_STATUS_API_H_

#include <pybind11_abseil/native_status/python_h.h>  // IWYU pragma: export

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"

// ABI version of PyAbslStatusApi. New fields may only be appended at the end
// of the struct; abi_version is bumped only on incompatible changes.
inline constexpr uint32_t kPyAbslStatusApiVersion = 1;

// Controls whether copy_status falls back to PyCapsule("::absl::Status") and
// obj.as_absl_Status() when obj is not a native Status instance.
enum PyAbslStatusCopyMode : int {
  kPyAbslStatusCopyDirectOnly = 0,
  kPyAbslStatusCopyAllowCapsule = 1,
};

// Versioned API exported via a PyCapsule on the native status module.
//
// All pointer fields form a plain function-pointer table (no C++ vtable) so
// pybind11, nanobind, PyCLIF, and raw CPython extensions can share one
// canonical Status and StatusNotOk implementation across DSO boundaries and
// across -fexceptions / -fno-exceptions builds.
struct PyAbslStatusApi {
  uint32_t abi_version;
  uint32_t struct_size;

  // Returns 1 if obj is a Status (or subclass), 0 otherwise. Never sets PyErr.
  int (*is_status)(PyObject* obj);

  // Returns a non-owning const pointer to the underlying absl::Status if obj is
  // a native Status (or subclass), or nullptr without setting PyErr.
  // Caution: Under free-threaded Python (Py_GIL_DISABLED), prefer copy_status
  // unless external synchronization guarantees obj is not concurrently mutated.
  const absl::Status* (*get_const_status_ptr)(PyObject* obj);

  // Returns a non-owning mutable pointer if obj is a mutable native Status (not
  // a const borrowed view and not the OkStatus singleton), or nullptr without
  // setting PyErr.
  absl::Status* (*get_mutable_status_ptr)(PyObject* obj);

  // Thread-safely copies obj's absl::Status into *out (acquiring a per-object
  // critical section under Py_GIL_DISABLED).
  // Returns 1 on success, 0 on type mismatch (no PyErr set), or -1 with PyErr
  // set on error.
  int (*copy_status)(PyObject* obj, absl::Status* out,
                     PyAbslStatusCopyMode mode);

  // Extracts absl::StatusCode from a StatusCode enum member into *out.
  // Returns 1 on success, 0 if obj is not a StatusCode (no PyErr set), or -1
  // with PyErr set on error.
  int (*status_code_from_py)(PyObject* obj, absl::StatusCode* out);

  // Creates a new owning Python Status from status (pass std::move(s) to avoid
  // an atomic refcount increment). Returns a new reference, or nullptr with
  // PyErr set.
  PyObject* (*from_status)(absl::Status status);

  // Creates a Python Status wrapping a non-owning mutable C++ reference. If
  // keep_alive is non-null, increments its refcount and keeps it alive until
  // the Status is deallocated (supporting
  // return_value_policy::reference_internal).
  // Returns a new reference, or nullptr with PyErr set.
  PyObject* (*from_status_ref)(absl::Status& status, PyObject* keep_alive);

  // Creates a Python Status wrapping a non-owning immutable C++ reference. If
  // keep_alive is non-null, increments its refcount and keeps it alive until
  // the Status is deallocated (supporting
  // return_value_policy::reference_internal).
  // Returns a new reference, or nullptr with PyErr set.
  PyObject* (*from_status_const_ref)(const absl::Status& status,
                                     PyObject* keep_alive);

  // Returns a new reference to the immutable OkStatus singleton, or nullptr
  // with PyErr set.
  PyObject* (*get_ok_status_singleton)();

  // Converts a canonical absl::StatusCode to its Python StatusCode member.
  // Returns a new reference, or nullptr with ValueError set if invalid.
  PyObject* (*status_code_to_py)(absl::StatusCode code);

  // If status is OK, returns 0 without setting PyErr. Otherwise sets the active
  // Python StatusNotOk exception for status and returns -1.
  int (*set_error_if_not_ok)(absl::Status status);

  // Returns a non-owning const pointer to an immutable absl::Status that can be
  // read lock-free without synchronization (always non-null for native Status
  // objects on GIL builds; on Py_GIL_DISABLED returns non-null only for
  // unmutated owned, kBorrowedConst, and OkStatus singleton instances, and
  // nullptr for mutated or kBorrowedMutable instances). Never sets PyErr.
  const absl::Status* (*get_immutable_status_ptr)(PyObject* obj);
};

namespace pybind11_abseil {
namespace detail {

template <std::size_t M, std::size_t A>
constexpr std::array<char, M + A> JoinWithDot(const char (&module_path)[M],
                                              const char (&attr)[A]) {
  std::array<char, M + A> out{};
  for (std::size_t i = 0; i < M - 1; ++i) {
    out[i] = module_path[i];
  }
  out[M - 1] = '.';
  for (std::size_t i = 0; i < A; ++i) {
    out[M + i] = attr[i];
  }
  return out;
}

}  // namespace detail

// Module path, capsule attribute name, and full capsule name used to export
// and import PyAbslStatusApi. Derives from PYBIND11_ABSEIL_STATUS_MODULE_PATH
// when defined so relocated status module builds find their own capsule; keep
// the fallback synchronized with copy.bara.sky.
#if defined(PYBIND11_ABSEIL_STATUS_MODULE_PATH)
#define PYBIND11_ABSEIL_STR_IMPL(x) #x
#define PYBIND11_ABSEIL_STR(x) PYBIND11_ABSEIL_STR_IMPL(x)
inline constexpr char kStatusModulePath[] =
    PYBIND11_ABSEIL_STR(PYBIND11_ABSEIL_STATUS_MODULE_PATH);
#undef PYBIND11_ABSEIL_STR
#undef PYBIND11_ABSEIL_STR_IMPL
#else
inline constexpr char kStatusModulePath[] =
    "pybind11_abseil.status";
#endif

inline constexpr char kStatusApiAttrName[] = "_API";
inline constexpr auto kStatusApiCapsuleName =
    detail::JoinWithDot(kStatusModulePath, kStatusApiAttrName);

// Imports and caches the process-wide PyAbslStatusApi pointer.
//
// Uses lock-free atomics instead of a function-local static to avoid
// __cxa_guard_acquire deadlocks with the GIL or Python 3.13+ free-threading
// stop-the-world pauses while importing executes Python import code.
inline const PyAbslStatusApi* ImportAbslStatusApi() {
  static std::atomic<const PyAbslStatusApi*> cached_api{nullptr};
  const PyAbslStatusApi* api = cached_api.load(std::memory_order_acquire);
  if (api != nullptr) {
    return api;
  }
  // PyCapsule_Import() only imports the first dot-separated package segment
  // and walks remaining segments via getattr(), which fails when a nested
  // status module has not been imported yet. Import the full dotted module path
  // explicitly.
  PyObject* module = PyImport_ImportModule(kStatusModulePath);
  if (module == nullptr) {
    return nullptr;
  }
  PyObject* capsule = PyObject_GetAttrString(module, kStatusApiAttrName);
  Py_DECREF(module);
  if (capsule == nullptr) {
    return nullptr;
  }
  api = static_cast<const PyAbslStatusApi*>(
      PyCapsule_GetPointer(capsule, kStatusApiCapsuleName.data()));
  Py_DECREF(capsule);
  if (api == nullptr) {
    return nullptr;
  }
  if (api->abi_version != kPyAbslStatusApiVersion ||
      api->struct_size < sizeof(PyAbslStatusApi)) {
    PyErr_Format(PyExc_RuntimeError,
                 "Incompatible absl::Status API (version=%u, size=%u; "
                 "expected version=%u, size>=%zu).",
                 api->abi_version, api->struct_size, kPyAbslStatusApiVersion,
                 sizeof(PyAbslStatusApi));
    return nullptr;
  }
  cached_api.store(api, std::memory_order_release);
  return api;
}

}  // namespace pybind11_abseil

#endif  // PYBIND11_ABSEIL_NATIVE_STATUS_API_H_
