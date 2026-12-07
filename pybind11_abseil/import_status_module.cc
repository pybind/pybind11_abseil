#include "pybind11_abseil/import_status_module.h"

#include <pybind11/pybind11.h>

#include <stdexcept>

#include "pybind11_abseil/native_status/api.h"

namespace pybind11 {
namespace google {

module_ ImportStatusModule(bool bypass_regular_import) {
  if (!PyGILState_Check()) {
    pybind11_fail("ImportStatusModule() PyGILState_Check() failure.");
  }
  if (bypass_regular_import) {
    throw std::runtime_error(
        "ImportStatusModule(bypass_regular_import=true) is no longer supported."
        " Please change the calling code to"
        " call this function without arguments.");
  }
  module_ status_module =
      module_::import(PYBIND11_TOSTRING(PYBIND11_ABSEIL_STATUS_MODULE_PATH));
  if (pybind11_abseil::ImportAbslStatusApi() == nullptr) {
    throw error_already_set();
  }
  return status_module;
}

}  // namespace google
}  // namespace pybind11
