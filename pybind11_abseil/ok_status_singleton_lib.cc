#include "pybind11_abseil/ok_status_singleton_lib.h"

#include <pybind11/conduit/wrap_include_python_h.h>

#include <cassert>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "pybind11_abseil/atomic_py_object_slot.h"

namespace pybind11_abseil {

namespace {

PyObject* PyOkStatusSingletonBorrowed() {
  static internal::AtomicPyObjectSlot py_singleton;
  return py_singleton.GetBorrowed([]() -> PyObject* {
    PyObject* imported_mod =
        PyImport_ImportModule("pybind11_abseil.status");
    if (imported_mod == nullptr) {
      PyErr_Clear();
      return PyCapsule_New(const_cast<absl::Status*>(OkStatusSingleton()),
                           "::absl::Status", nullptr);
    }
    PyObject* make_fn =
        PyObject_GetAttrString(imported_mod, "_make_py_ok_status_singleton");
    Py_DECREF(imported_mod);
    if (make_fn == nullptr) {
      return nullptr;
    }
    PyObject* call_result = PyObject_CallObject(make_fn, nullptr);
    Py_DECREF(make_fn);
    if (call_result == nullptr) {
      return nullptr;
    }
    assert(call_result != Py_None);
    return call_result;
  });
}

}  // namespace

const absl::Status* OkStatusSingleton() {
  static const absl::NoDestructor<absl::Status> kSingleton;
  return kSingleton.get();
}

PyObject* PyOkStatusSingleton() {
  return Py_XNewRef(PyOkStatusSingletonBorrowed());
}

bool IsPyOkStatusSingleton(PyObject* obj) {
  if (obj == nullptr) {
    return false;
  }
  PyObject* singleton = PyOkStatusSingletonBorrowed();
  if (singleton == nullptr) {
    PyErr_Clear();
    return false;
  }
  return obj == singleton;
}

}  // namespace pybind11_abseil
