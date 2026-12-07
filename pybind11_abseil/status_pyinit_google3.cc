#include <pybind11/pybind11.h>

#include <atomic>
#include <exception>

#include "pybind11_abseil/native_status/api.h"
#include "pybind11_abseil/native_status/module.h"
#include "pybind11_abseil/status_not_ok_exception.h"

namespace {

// Registers the global pybind11 exception translator for StatusNotOk when the
// status module is imported from Python so extensions depending only on
// :status_not_ok_exception (without calling C++ ImportStatusModule()) continue
// to translate pybind11::google::StatusNotOk into Python StatusNotOk.
void RegisterStatusNotOkExceptionTranslatorOnce() {
  static std::atomic<bool> registered{false};
  if (registered.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  pybind11::register_exception_translator([](std::exception_ptr p) {
    try {
      if (p) {
        std::rethrow_exception(p);
      }
    } catch (const pybind11::google::StatusNotOk& e) {
      if (e.status().ok()) {
        PyErr_SetString(PyExc_AssertionError, "");
        return;
      }
      const PyAbslStatusApi* api = pybind11_abseil::ImportAbslStatusApi();
      if (api != nullptr) {
        api->set_error_if_not_ok(e.status());
      }
    }
  });
}

}  // namespace

extern "C" PyObject*
GooglePyInit_google3_third__party_pybind11__abseil_status() {
  RegisterStatusNotOkExceptionTranslatorOnce();
  return PyModuleDef_Init(
      pybind11_abseil::native_status::GetNativeStatusModuleDef());
}
