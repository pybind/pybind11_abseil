#include "pybind11_abseil/ok_status_singleton_lib.h"

#include <atomic>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "pybind11_abseil/native_status/api.h"

namespace pybind11_abseil {

const absl::Status* OkStatusSingleton() {
  static const absl::NoDestructor<absl::Status> kSingleton;
  return kSingleton.get();
}

PyObject* PyOkStatusSingleton() {
  static std::atomic<PyObject*> cached_singleton{nullptr};
  PyObject* existing = cached_singleton.load(std::memory_order_acquire);
  if (existing != nullptr) {
    Py_INCREF(existing);
    return existing;
  }

  PyObject* candidate = nullptr;
  const PyAbslStatusApi* api = ImportAbslStatusApi();
  if (api != nullptr) {
    candidate = api->get_ok_status_singleton();
    if (candidate == nullptr) {
      return nullptr;
    }
  } else {
    PyErr_Clear();
    candidate = PyCapsule_New(const_cast<absl::Status*>(OkStatusSingleton()),
                              "::absl::Status", nullptr);
    if (candidate == nullptr) {
      return nullptr;
    }
  }

  PyObject* expected = nullptr;
  if (cached_singleton.compare_exchange_strong(expected, candidate,
                                               std::memory_order_release,
                                               std::memory_order_acquire)) {
    Py_INCREF(candidate);
    return candidate;
  }
  Py_DECREF(candidate);
  Py_INCREF(expected);
  return expected;
}

}  // namespace pybind11_abseil
