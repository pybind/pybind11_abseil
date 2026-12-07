#ifndef PYBIND11_ABSEIL_NATIVE_STATUS_MODULE_H_
#define PYBIND11_ABSEIL_NATIVE_STATUS_MODULE_H_

#include <pybind11_abseil/native_status/python_h.h>  // IWYU pragma: export

namespace pybind11_abseil::native_status {

// Returns the PyModuleDef for the native status extension module.
// Callers pass the returned pointer directly to PyModuleDef_Init() from
// PyInit_* or GooglePyInit_*.
PyModuleDef* GetNativeStatusModuleDef();

}  // namespace pybind11_abseil::native_status

#endif  // PYBIND11_ABSEIL_NATIVE_STATUS_MODULE_H_
