// Pure CPython test extension (zero pybind11, -fno-exceptions, Py_LIMITED_API
// compatible) that exercises every function in PyAbslStatusApi.
#include <pybind11_abseil/native_status/python_h.h>

#include <utility>

#include "absl/status/status.h"
#include "pybind11_abseil/native_status/api.h"

namespace {

// Imports the API and returns fn(api), or nullptr with PyErr set if the import
// fails.
template <typename F>
PyObject* WithApi(F&& fn) {
  const PyAbslStatusApi* api = pybind11_abseil::ImportAbslStatusApi();
  if (api == nullptr) {
    return nullptr;
  }
  return fn(*api);
}

PyObject* TestIsStatus(PyObject* /*self*/, PyObject* obj) {
  return WithApi([obj](const PyAbslStatusApi& api) {
    return PyBool_FromLong(api.is_status(obj));
  });
}

PyObject* TestCopyStatus(PyObject* /*self*/, PyObject* args) {
  PyObject* obj = nullptr;
  int allow_capsule = 0;
  if (!PyArg_ParseTuple(args, "Op", &obj, &allow_capsule)) {
    return nullptr;
  }
  return WithApi([obj, allow_capsule](const PyAbslStatusApi& api) -> PyObject* {
    absl::Status copied;
    const int rc = api.copy_status(obj, &copied,
                                   allow_capsule ? kPyAbslStatusCopyAllowCapsule
                                                 : kPyAbslStatusCopyDirectOnly);
    if (rc < 0) {
      return nullptr;
    }
    if (rc == 0) {
      Py_RETURN_NONE;
    }
    return api.from_status(std::move(copied));
  });
}

PyObject* TestFromStatus(PyObject* /*self*/, PyObject* args) {
  const char* msg = nullptr;
  int use_move = 0;
  if (!PyArg_ParseTuple(args, "sp", &msg, &use_move)) {
    return nullptr;
  }
  return WithApi([msg, use_move](const PyAbslStatusApi& api) {
    absl::Status status = absl::NotFoundError(msg);
    return use_move ? api.from_status(std::move(status))
                    : api.from_status(status);
  });
}

PyObject* TestRoundTripStatusCode(PyObject* /*self*/, PyObject* obj) {
  return WithApi([obj](const PyAbslStatusApi& api) -> PyObject* {
    absl::StatusCode code;
    const int rc = api.status_code_from_py(obj, &code);
    if (rc < 0) {
      return nullptr;
    }
    if (rc == 0) {
      Py_RETURN_NONE;
    }
    return api.status_code_to_py(code);
  });
}

PyObject* TestMakeConstBorrowed(PyObject* /*self*/, PyObject* keep_alive) {
  return WithApi([keep_alive](const PyAbslStatusApi& api) {
    static const absl::Status* const kBorrowed =
        new absl::Status(absl::StatusCode::kPermissionDenied, "const borrowed");
    PyObject* parent = (keep_alive == Py_None) ? nullptr : keep_alive;
    return api.from_status_const_ref(*kBorrowed, parent);
  });
}

PyObject* TestMakeMutableBorrowed(PyObject* /*self*/, PyObject* keep_alive) {
  return WithApi([keep_alive](const PyAbslStatusApi& api) {
    static absl::Status* const kBorrowed =
        new absl::Status(absl::StatusCode::kAborted, "mutable borrowed");
    *kBorrowed = absl::Status(absl::StatusCode::kAborted, "mutable borrowed");
    PyObject* parent = (keep_alive == Py_None) ? nullptr : keep_alive;
    return api.from_status_ref(*kBorrowed, parent);
  });
}

PyObject* TestHasMutablePtr(PyObject* /*self*/, PyObject* obj) {
  return WithApi([obj](const PyAbslStatusApi& api) {
    return PyBool_FromLong(api.get_mutable_status_ptr(obj) != nullptr);
  });
}

PyObject* TestHasConstPtr(PyObject* /*self*/, PyObject* obj) {
  return WithApi([obj](const PyAbslStatusApi& api) {
    return PyBool_FromLong(api.get_const_status_ptr(obj) != nullptr);
  });
}

PyObject* TestGetOkSingleton(PyObject* /*self*/, PyObject* /*unused*/) {
  return WithApi(
      [](const PyAbslStatusApi& api) { return api.get_ok_status_singleton(); });
}

PyObject* TestSetErrorIfNotOk(PyObject* /*self*/, PyObject* args) {
  const char* msg = nullptr;
  int use_move = 0;
  if (!PyArg_ParseTuple(args, "zp", &msg, &use_move)) {
    return nullptr;
  }
  return WithApi([msg, use_move](const PyAbslStatusApi& api) -> PyObject* {
    absl::Status status =
        msg == nullptr ? absl::OkStatus() : absl::FailedPreconditionError(msg);
    const int rc = use_move ? api.set_error_if_not_ok(std::move(status))
                            : api.set_error_if_not_ok(status);
    if (rc < 0) {
      return nullptr;
    }
    return PyLong_FromLong(rc);
  });
}

PyMethodDef kTestMethods[] = {
    {"is_status", TestIsStatus, METH_O, nullptr},
    {"copy_status", TestCopyStatus, METH_VARARGS, nullptr},
    {"from_status", TestFromStatus, METH_VARARGS, nullptr},
    {"round_trip_status_code", TestRoundTripStatusCode, METH_O, nullptr},
    {"make_const_borrowed", TestMakeConstBorrowed, METH_O, nullptr},
    {"make_mutable_borrowed", TestMakeMutableBorrowed, METH_O, nullptr},
    {"has_mutable_ptr", TestHasMutablePtr, METH_O, nullptr},
    {"has_const_ptr", TestHasConstPtr, METH_O, nullptr},
    {"get_ok_singleton", TestGetOkSingleton, METH_NOARGS, nullptr},
    {"set_error_if_not_ok", TestSetErrorIfNotOk, METH_VARARGS, nullptr},
    {nullptr, nullptr, 0, nullptr},
};

PyModuleDef_Slot kTestModuleSlots[] = {
#if defined(Py_mod_gil) && \
    (!defined(Py_LIMITED_API) || Py_LIMITED_API + 0 >= 0x030D0000)
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
#endif
    {0, nullptr},
};

PyModuleDef kTestModuleDef = {
    PyModuleDef_HEAD_INIT,
    /*m_name=*/"native_status_api_test_ext",
    /*m_doc=*/"API test extension for native absl::Status.",
    /*m_size=*/0,
    /*m_methods=*/kTestMethods,
    /*m_slots=*/kTestModuleSlots,
    /*m_traverse=*/nullptr,
    /*m_clear=*/nullptr,
    /*m_free=*/nullptr,
};

}  // namespace

extern "C" PyObject*
// NOLINTNEXTLINE(whitespace/line_length)
GooglePyInit_google3_third__party_pybind11__abseil_tests_native__status__api__test__ext() {
  return PyModuleDef_Init(&kTestModuleDef);
}

#if defined(WIN32) || defined(_WIN32)
#define TEST_EXT_DLLEXPORT __declspec(dllexport)
#else
#define TEST_EXT_DLLEXPORT __attribute__((visibility("default")))
#endif

extern "C" TEST_EXT_DLLEXPORT PyObject* PyInit_native_status_api_test_ext() {
  // NOLINTNEXTLINE(whitespace/line_length)
  return GooglePyInit_google3_third__party_pybind11__abseil_tests_native__status__api__test__ext();
}
