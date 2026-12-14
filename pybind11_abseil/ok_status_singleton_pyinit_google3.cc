#include <pybind11/conduit/wrap_include_python_h.h>

#include "pybind11_abseil/ok_status_singleton_lib.h"

namespace {

static PyObject* wrapOkStatusSingleton(PyObject*, PyObject*) {
  return pybind11_abseil::PyOkStatusSingleton();
}

static PyMethodDef ThisMethodDef[] = {
    {"OkStatusSingleton", wrapOkStatusSingleton, METH_NOARGS,
     "OkStatusSingleton() -> capsule"},
    {}};

static struct PyModuleDef ThisModuleDef = {
    PyModuleDef_HEAD_INIT,  // m_base
    "ok_status_singleton",  // m_name
    nullptr,                // m_doc
    -1,                     // m_size
    ThisMethodDef,          // m_methods
    nullptr,                // m_slots
    nullptr,                // m_traverse
    nullptr,                // m_clear
    nullptr                 // m_free
};

}  // namespace

extern "C" PyObject*
GooglePyInit_google3_third__party_pybind11__abseil_ok__status__singleton() {
  PyObject* module = PyModule_Create(&ThisModuleDef);
  if (module == nullptr) {
    return nullptr;
  }
#ifdef Py_GIL_DISABLED
  if (PyUnstable_Module_SetGIL(module, Py_MOD_GIL_NOT_USED) < 0) {
    Py_DECREF(module);
    return nullptr;
  }
#endif
  return module;
}
