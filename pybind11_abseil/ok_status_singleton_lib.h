#ifndef PYBIND11_ABSEIL_OK_STATUS_SINGLETON_LIB_H_
#define PYBIND11_ABSEIL_OK_STATUS_SINGLETON_LIB_H_

#include <pybind11/conduit/wrap_include_python_h.h>

#include "absl/status/status.h"

namespace pybind11_abseil {

// Returns a pointer to a process-lifetime, immutable OK absl::Status.
// Thread-safe and free-threading safe (no Python thread state required).
// Note: separate DSOs with hidden symbol visibility may return distinct
// addresses; use IsPyOkStatusSingleton() to test Python singleton identity.
const absl::Status* OkStatusSingleton();

// Returns a new strong reference to the process-wide immutable Python OkStatus
// singleton (or a "::absl::Status" PyCapsule if the status module cannot be
// imported), or nullptr with PyErr set on failure.
// Free-threading safe (requires an attached Python thread state).
PyObject* PyOkStatusSingleton();

// Returns whether obj is the Python OkStatus singleton (never leaves PyErr
// set).
// Free-threading safe (requires an attached Python thread state).
bool IsPyOkStatusSingleton(PyObject* obj);

}  // namespace pybind11_abseil

#endif  // PYBIND11_ABSEIL_OK_STATUS_SINGLETON_LIB_H_
