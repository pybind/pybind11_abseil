#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <memory>
#include <string>
#include <tuple>
#include <utility>

#include "absl/memory/memory.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "pybind11_abseil/status_casters.h"

namespace pybind11 {
namespace test {

struct IntValue {
  IntValue() = default;
  IntValue(int value_in) : value(value_in) {}
  int value;
};

class TestClass {
 public:
  absl::Status MakeStatus(absl::StatusCode code, const std::string& text = "") {
    return absl::Status(code, text);
  }

  absl::Status MakeStatusConst(absl::StatusCode code,
                               const std::string& text = "") const {
    return absl::Status(code, text);
  }

  absl::StatusOr<int> MakeFailureStatusOr(absl::StatusCode code,
                                          const std::string& text = "") {
    return absl::Status(code, text);
  }
};

bool CheckStatus(const absl::Status& status, absl::StatusCode code) {
  return status.code() == code;
}

bool CheckStatusOr(const absl::StatusOr<int>& statusor, absl::StatusCode code) {
  if (statusor.ok()) {
    return true;
  }
  return statusor.status().code() == code;
}

absl::Status ReturnStatus(absl::StatusCode code, const std::string& text = "") {
  return absl::Status(code, text);
}

pybind11::object ReturnStatusManualCast(absl::StatusCode code,
                                        const std::string& text = "") {
  return pybind11::cast(google::DoNotThrowStatus(absl::Status(code, text)));
}

const absl::Status& ReturnStatusRef(absl::StatusCode code,
                                    const std::string& text = "") {
  static absl::Status static_status;
  static_status = absl::Status(code, text);
  return static_status;
}

const absl::Status* ReturnStatusPtr(absl::StatusCode code,
                                    const std::string& text = "") {
  static absl::Status static_status;
  static_status = absl::Status(code, text);
  return &static_status;
}

const absl::Status* ReturnStaticStatusPtr(bool ok) {
  static const absl::Status kOk;
  static const absl::Status kErr(absl::StatusCode::kInternal, "static_err");
  return ok ? &kOk : &kErr;
}

absl::StatusOr<int> ReturnFailureStatusOr(absl::StatusCode code,
                                          const std::string& text = "") {
  return absl::Status(code, text);
}

pybind11::object ReturnFailureStatusOrManualCast(absl::StatusCode code,
                                                 const std::string& text = "") {
  return pybind11::cast(google::DoNotThrowStatus(absl::Status(code, text)));
}

absl::StatusOr<int> ReturnValueStatusOr(int value) { return value; }

absl::StatusOr<const IntValue*> ReturnPtrStatusOr(int value) {
  static IntValue static_object;
  static_object.value = value;
  return &static_object;
}

absl::StatusOr<std::unique_ptr<IntValue>> ReturnUniquePtrStatusOr(int value) {
  return absl::make_unique<IntValue>(value);
}

class IntGetter {
 public:
  virtual ~IntGetter() {}
  virtual absl::StatusOr<int> Get(int i) const = 0;
};

class PyIntGetter : public IntGetter {
 public:
  using IntGetter::IntGetter;
  absl::StatusOr<int> Get(int i) const override {
    PYBIND11_OVERRIDE_PURE(absl::StatusOr<int>, IntGetter, Get, i);
  }
};

absl::StatusOr<int> CallGetRedirectToPython(IntGetter* ptr, int i) {
  if (ptr) {
    return ptr->Get(i);
  }
  return absl::InvalidArgumentError(
      "Function parameter should not be nullptr.");
}

#ifdef Py_GIL_DISABLED
PYBIND11_MODULE(status_example, m, mod_gil_not_used()) {
#else
PYBIND11_MODULE(status_example, m) {
#endif
  m.attr("PYBIND11_HAS_RETURN_VALUE_POLICY_CLIF_AUTOMATIC") =
#if defined(PYBIND11_HAS_RETURN_VALUE_POLICY_CLIF_AUTOMATIC)
      true;
#else
      false;
#endif

  auto status_module = pybind11::google::ImportStatusModule();
  m.attr("StatusNotOk") = status_module.attr("StatusNotOk");

  m.def("make_absl_status_capsule", [](bool return_ok_status) {
    static absl::Status ok_status;
    static absl::Status not_ok_status(absl::StatusCode::kAlreadyExists,
                                      "Made by make_absl_status_capsule.");
    if (return_ok_status) {
      return capsule(static_cast<void*>(&ok_status), "::absl::Status");
    }
    return capsule(static_cast<void*>(&not_ok_status), "::absl::Status");
  });

  m.def("extract_code_message", [](const absl::Status& status) {
    return pybind11::make_tuple(status.code(), std::string(status.message()));
  });

  m.def("cast_const_status_ref", [](handle obj) {
    const absl::Status& s = cast<const absl::Status&>(obj);
    return pybind11::make_tuple(s.code(), std::string(s.message()));
  });

  m.def("cast_const_status_ptr", [](handle obj) {
    const absl::Status* s = cast<const absl::Status*>(obj);
    return pybind11::make_tuple(s->code(), std::string(s->message()));
  });

  m.def("mutate_status_ptr", [](absl::Status* status, const std::string& msg) {
    *status = absl::InternalError(msg);
  });

  m.def("consume_status_by_value", [](absl::Status status) {
    return pybind11::make_tuple(status.code(), std::string(status.message()));
  });

  m.def("reimport_status_module",
        []() { return pybind11::google::ImportStatusModule(); });

  m.def("is_status_instance",
        [](handle obj) { return isinstance<absl::Status>(obj); });
  m.def("is_const_status_instance",
        [](handle obj) { return isinstance<const absl::Status>(obj); });
  m.def("is_status_code_instance",
        [](handle obj) { return isinstance<absl::StatusCode>(obj); });
  m.def("is_const_status_code_instance",
        [](handle obj) { return isinstance<const absl::StatusCode>(obj); });

  m.def("check_statusor_ptr", [](const absl::StatusOr<IntValue*>& statusor) {
    if (!statusor.ok()) {
      return -1;
    }
    return statusor.value() == nullptr ? 0 : statusor.value()->value;
  });

  m.def("accept_status_tuple", [](std::tuple<int, absl::Status> pair) {
    return pybind11::make_tuple(std::get<0>(pair), std::get<1>(pair).code(),
                                std::string(std::get<1>(pair).message()));
  });

  m.def("overload_status_ref", [](absl::Status&) { return "mutable"; });
  m.def("overload_status_ref", [](const absl::Status&) { return "const"; });

  m.def(
      "make_mutable_status_ref",
      [](bool reset) {
        static absl::Status mutable_status(absl::StatusCode::kCancelled,
                                           "initial");
        if (reset) {
          mutable_status =
              absl::Status(absl::StatusCode::kCancelled, "initial");
        }
        return google::DoNotThrowStatus<absl::Status&>(mutable_status);
      },
      arg("reset") = true, return_value_policy::reference);

  m.def(
      "return_owned_status_ptr",
      [](absl::StatusCode code, const std::string& msg) {
        return new absl::Status(code, msg);
      },
      return_value_policy::take_ownership);

  m.def("return_static_status_ptr", &ReturnStaticStatusPtr);
  m.def("make_static_status_ptr_default_policy",
        google::DoNotThrowStatus(&ReturnStaticStatusPtr));

  m.def("throw_ok_status_not_ok",
        []() { throw google::StatusNotOk(absl::OkStatus()); });

  m.def("make_bad_capsule", [](bool pass_name) {
    // https://docs.python.org/3/c-api/capsule.html:
    // The pointer argument may not be NULL. The pointee is never used.
    static int dummy_pointee = 0;
    return capsule(static_cast<void*>(&dummy_pointee),
                   pass_name ? "NotGood" : nullptr);
  });

  class_<IntValue>(m, "IntValue").def_readonly("value", &IntValue::value);

  class_<TestClass>(m, "TestClass")
      .def(init())
      .def("make_status", google::DoNotThrowStatus(&TestClass::MakeStatus),
           arg("code"), arg("text") = "")
      .def("make_status_const",
           google::DoNotThrowStatus(&TestClass::MakeStatusConst), arg("code"),
           arg("text") = "")
      .def("make_failure_status_or",
           google::DoNotThrowStatus(&TestClass::MakeFailureStatusOr),
           arg("code"), arg("text") = "");

  // absl::Status bindings
  m.def("check_status", &CheckStatus, arg("status"), arg("code"));
  m.def("check_statusor", &CheckStatusOr, arg("statusor"), arg("code"));
  m.def("return_status", &ReturnStatus, "Raise an error if code is not OK.",
        arg("code"), arg("text") = "");
  m.def("make_status", google::DoNotThrowStatus(&ReturnStatus),
        "Return a status without raising an error, regardless of what it is.",
        arg("code"), arg("text") = "");
  m.def("make_status_manual_cast", ReturnStatusManualCast,
        "Return a status without raising an error, regardless of what it is.",
        arg("code"), arg("text") = "");
  m.def("make_status_ref", google::DoNotThrowStatus(&ReturnStatusRef),
        "Return a reference to a static status value without raising an error.",
        arg("code"), arg("text") = "", return_value_policy::reference);
  m.def("make_status_ptr", google::DoNotThrowStatus(&ReturnStatusPtr),
        "Return a reference to a static status value without raising an error.",
        arg("code"), arg("text") = "", return_value_policy::reference);

  // absl::StatusOr bindings
  m.def("return_value_status_or", &ReturnValueStatusOr, arg("value"));
  m.def("return_failure_status_or", &ReturnFailureStatusOr,
        "Raise an error with the given code.", arg("code"), arg("text") = "");
  m.def("make_failure_status_or",
        google::DoNotThrowStatus(&ReturnFailureStatusOr), arg("code"),
        arg("text") = "", "Return a status without raising an error.");
  m.def("make_failure_status_or_manual_cast", &ReturnFailureStatusOrManualCast,
        arg("code"), arg("text") = "", "Return a status.");
  m.def("return_ptr_status_or", &ReturnPtrStatusOr, arg("value"),
        "Return a reference in a status or to a static value.",
        return_value_policy::reference);
  m.def("return_unique_ptr_status_or", &ReturnUniquePtrStatusOr, arg("value"));
  m.def("return_status_or_pointer", []() {
    static absl::StatusOr<int>* ptr = new absl::StatusOr<int>(42);
    return ptr;
  });
  m.def("return_failure_status_or_pointer", []() {
    static absl::StatusOr<int>* ptr =
        new absl::StatusOr<int>(absl::InvalidArgumentError("Uh oh!"));
    return ptr;
  });

  class_<IntGetter, PyIntGetter>(m, "IntGetter")
      .def(init())
      .def("Get", &IntGetter::Get);
  m.def("call_get_redirect_to_python", &CallGetRedirectToPython, arg("ptr"),
        arg("i"));

  // Needed to exercise raw_code() != code().
  m.def("status_from_int_code", [](int code, const std::string& msg) {
    return google::DoNotThrowStatus(
        absl::Status(static_cast<absl::StatusCode>(code), msg));
  });

  m.def("return_ok_status", [](bool use_return_value_policy_clif_automatic) {
    if (use_return_value_policy_clif_automatic) {
#if defined(PYBIND11_HAS_RETURN_VALUE_POLICY_CLIF_AUTOMATIC)
      return cast(absl::OkStatus(), return_value_policy::_clif_automatic);
#endif
    }
    return cast(absl::OkStatus());
  });

#if defined(PYBIND11_HAS_RETURN_VALUE_POLICY_CLIF_AUTOMATIC)
  m.def(
      "return_ok_status_direct", []() { return absl::OkStatus(); },
      return_value_policy::_clif_automatic);
#endif
}

}  // namespace test
}  // namespace pybind11
