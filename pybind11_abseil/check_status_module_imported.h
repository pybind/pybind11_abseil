#ifndef PYBIND11_ABSEIL_CHECK_STATUS_MODULE_IMPORTED_H_
#define PYBIND11_ABSEIL_CHECK_STATUS_MODULE_IMPORTED_H_

#include <pybind11/pybind11.h>

#include <atomic>

#ifndef PYBIND11_ABSEIL_STATUS_MODULE_PATH
#define PYBIND11_ABSEIL_STATUS_MODULE_PATH \
  pybind11_abseil.status
#endif

namespace pybind11 {
namespace google {
namespace internal {

// Returns true if the native status module has already been imported in
// sys.modules (without importing it as a side effect).
inline bool IsStatusModuleImported() {
  static std::atomic<bool> imported{false};
  if (imported.load(std::memory_order_relaxed)) {
    return true;
  }
  PyObject* module_name = PyUnicode_FromString(
      PYBIND11_TOSTRING(PYBIND11_ABSEIL_STATUS_MODULE_PATH));
  if (module_name == nullptr) {
    PyErr_Clear();
    return false;
  }
  PyObject* module = PyImport_GetModule(module_name);
  Py_DECREF(module_name);
  if (module == nullptr) {
    PyErr_Clear();
    return false;
  }
  Py_DECREF(module);
  imported.store(true, std::memory_order_relaxed);
  return true;
}

// In debug mode, throws a type error if the status module is not imported.
// No-op if NDEBUG is defined, and inlined so the compiler can optimize it out.
inline void CheckStatusModuleImported() {
#ifndef NDEBUG
  if (!IsStatusModuleImported()) {
    throw type_error(
        "Status module has not been imported. Did you call ::pybind11::google"
        "::ImportStatusModule() in your PYBIND11_MODULE definition?");
  }
#endif
}

}  // namespace internal
}  // namespace google
}  // namespace pybind11

#endif  // PYBIND11_ABSEIL_CHECK_STATUS_MODULE_IMPORTED_H_
