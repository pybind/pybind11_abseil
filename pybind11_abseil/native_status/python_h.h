#ifndef PYBIND11_ABSEIL_NATIVE_STATUS_PYTHON_H_H_
#define PYBIND11_ABSEIL_NATIVE_STATUS_PYTHON_H_H_

// Pybind11-free wrapper around <Python.h> that avoids pragma-linking
// python3XX_d.lib on Windows debug builds when Py_DEBUG is not enabled.
// Must be included before any standard library headers.

#ifndef PY_SSIZE_T_CLEAN
#define PY_SSIZE_T_CLEAN
#endif

#if defined(_MSC_VER) && defined(_DEBUG) && !defined(Py_DEBUG)
// Include MSVC CRT headers before undefining _DEBUG to avoid ABI mismatch
// (see https://github.com/pybind/pybind11/pull/3497).
#include <yvals.h>
#if _MSVC_STL_VERSION >= 143
#include <crtdefs.h>
#endif
#define PYBIND11_ABSEIL_DEBUG_MARKER
#undef _DEBUG
#endif

#if defined(_MSC_VER)
#ifndef HAVE_SNPRINTF
#define HAVE_SNPRINTF 1
#endif
#pragma warning(push)
#pragma warning(disable : 4505)
#endif

#include <Python.h>  // IWYU pragma: export

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#if defined(PYBIND11_ABSEIL_DEBUG_MARKER)
#define _DEBUG 1
#undef PYBIND11_ABSEIL_DEBUG_MARKER
#endif

// Undefine macros from <Python.h> that collide with C++ standard library names.
#if defined(isalnum)
#undef isalnum
#undef isalpha
#undef islower
#undef isspace
#undef isupper
#undef tolower
#undef toupper
#endif

#if defined(copysign)
#undef copysign
#endif

#endif  // PYBIND11_ABSEIL_NATIVE_STATUS_PYTHON_H_H_
