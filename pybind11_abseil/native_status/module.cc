#include "pybind11_abseil/native_status/module.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <new>
#include <string>
#include <utility>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "pybind11_abseil/native_status/api.h"
#include "pybind11_abseil/native_status/internal.h"

namespace pybind11_abseil::native_status {

std::atomic<StatusModuleState*> g_active_module_state{nullptr};
std::atomic<PyTypeObject*> g_status_type{nullptr};

namespace {

// Prevents concurrent or repeated execution of ExecNativeStatusModule in the
// same process so global type pointers never race, dangle, or mismatch MROs.
enum class ModuleInitState : int {
  kUninit = 0,
  kInitializing = 1,
  kInitialized = 2,
};
std::atomic<ModuleInitState> g_module_init_state{ModuleInitState::kUninit};

// InitFromTag member names; member values equal their index.
constexpr std::array<const char*, 3> kInitFromTagNames = {
    "capsule",
    "capsule_direct_only",
    "serialized",
};

// Interned strings cached on StatusModuleState.
struct InternedStringEntry {
  PyObject* StatusModuleState::* field;
  const char* text;
};

constexpr InternedStringEntry kInternedStrings[] = {
    {&StatusModuleState::as_absl_status_str, "as_absl_Status"},
    {&StatusModuleState::status_attr_str, "_status"},
    {&StatusModuleState::kw_code, "code"},
    {&StatusModuleState::kw_msg, "msg"},
    {&StatusModuleState::kw_init_from_tag, "init_from_tag"},
    {&StatusModuleState::kw_status_proto, "status_proto"},
};

// Slots of the builtin PyExc_Exception base type. PyExc_Exception is a static
// type whose slots never change, so they are resolved once per process.
struct ExceptionBaseSlots {
  initproc init;
};

const ExceptionBaseSlots& GetExceptionBaseSlots() {
  static const ExceptionBaseSlots slots = [] {
    auto* exc_type = reinterpret_cast<PyTypeObject*>(PyExc_Exception);
    return ExceptionBaseSlots{
        reinterpret_cast<initproc>(PyType_GetSlot(exc_type, Py_tp_init)),
    };
  }();
  return slots;
}

std::string QuotedNameOrNull(const char* name) {
  return name == nullptr ? "NULL" : absl::StrCat("\"", name, "\"");
}

std::string FormatRaisedExceptionMessage(PyObject* exc) {
  PyRef str_obj = PyRef::Steal(PyObject_Str(exc));
  if (!str_obj) {
    PyErr_Clear();
    return "<message unavailable>";
  }
  Py_ssize_t size = 0;
  const char* utf8 = PyUnicode_AsUTF8AndSize(str_obj.get(), &size);
  if (utf8 == nullptr) {
    PyErr_Clear();
    PyRef encoded = PyRef::Steal(
        PyUnicode_AsEncodedString(str_obj.get(), "UTF-8", "replace"));
    if (!encoded) {
      PyErr_Clear();
      return "<message unavailable>";
    }
    char* buf = nullptr;
    if (PyBytes_AsStringAndSize(encoded.get(), &buf, &size) < 0) {
      PyErr_Clear();
      return "<message unavailable>";
    }
    return std::string(buf, static_cast<std::size_t>(size));
  }
  return std::string(utf8, static_cast<std::size_t>(size));
}

// =============================================================================
// InitFromTag, StatusCode, StatusNotOk, conversion helpers, and *_error
// factories.
//
// Implemented directly in C++ rather than via embedded Python for runtime
// performance (avoiding Python frames, extra StatusNew/StatusInit rounds, and
// attribute lookups). For reference, the equivalent Python definitions are:
//
//   import enum
//
//   class InitFromTag(enum.Enum):
//     capsule = 0
//     capsule_direct_only = 1
//     serialized = 2
//
//   class StatusCode(enum.Enum):
//     OK = 0
//     CANCELLED = 1
//     ...
//     UNAUTHENTICATED = 16
//     def __int__(self): return self._value_
//     def __index__(self): return self._value_
//
//   def StatusCodeFromInt(code_int):
//     if not isinstance(code_int, int):
//       raise TypeError(...)
//     try:
//       return StatusCode(code_int)
//     except ValueError:
//       raise ValueError(
//           f'code_int={code_int} is not a valid absl::StatusCode'
//       ) from None
//
//   def StatusCodeAsInt(code):
//     if not isinstance(code, StatusCode):
//       raise TypeError('StatusCodeAsInt(): incompatible function
//       arguments...')
//     return code._value_
//
//   class StatusNotOk(Exception):
//     def __init__(self, status):
//       if status is None or status.ok():
//         raise AssertionError()
//       self._status = status
//       super().__init__(str(self))
//     @property
//     def status(self): return self._status
//     @property
//     def code(self): return self._status.raw_code()
//     @property
//     def message(self): return self._status.message()
//     def __str__(self): return self._status.status_not_ok_str()
//     # Google3 only:
//     # def get_source_location_trace_str(self):
//     #   return self._status.get_source_location_trace_str()
//     def __eq__(self, other):
//       if not isinstance(other, StatusNotOk):
//         return NotImplemented
//       return self._status == other._status
//     def __reduce_ex__(self, protocol=-1):
//       return (type(self), (self._status,))
//
//   def BuildStatusNotOk(code, msg):
//     if not isinstance(code, StatusCode):
//       raise TypeError('BuildStatusNotOk(): incompatible function
//       arguments...')
//     return StatusNotOk(Status(code, msg))
//
//   for _code in StatusCode:
//     if _code is not StatusCode.OK:
//       globals()[f'{_code.name.lower()}_error'] = (
//           lambda message, c=_code: Status(c, message)
//       )
// =============================================================================

// Mixin base type for StatusCode enum providing C-level __int__ and __index__
// slots without inheriting from int (matching pybind11::enum_ behavior).
PyObject* IntIndexMixinAsInt(PyObject* self) {
  return PyObject_GetAttrString(self, "_value_");
}

PyType_Slot kIntIndexMixinSlots[] = {
    {Py_nb_int, reinterpret_cast<void*>(IntIndexMixinAsInt)},
    {Py_nb_index, reinterpret_cast<void*>(IntIndexMixinAsInt)},
    {0, nullptr},
};

PyRef CreateIntIndexMixinType(PyObject* module) {
  const std::string full_name = QualifiedTypeName(module, "_IntIndexMixin");
  if (full_name.empty()) {
    return {};
  }
  PyType_Spec spec = {
      /*name=*/full_name.c_str(),
      /*basicsize=*/0,
      /*itemsize=*/0,
      /*flags=*/Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE,
      /*slots=*/kIntIndexMixinSlots,
  };
  return PyRef::Steal(PyType_FromModuleAndSpec(module, &spec, nullptr));
}

PyRef CreateEnumType(PyObject* module, const char* enum_name,
                     PyObject* members_tuple, PyObject* mixin_type) {
  const char* mod_name = PyModule_GetName(module);
  if (mod_name == nullptr) {
    return {};
  }
  PyRef enum_mod = PyRef::Steal(PyImport_ImportModule("enum"));
  if (!enum_mod) {
    return {};
  }
  PyRef enum_cls = PyRef::Steal(PyObject_GetAttrString(enum_mod.get(), "Enum"));
  if (!enum_cls) {
    return {};
  }

  PyRef args = PyRef::Steal(PyTuple_New(2));
  PyRef name_obj = PyRef::Steal(PyUnicode_FromString(enum_name));
  if (!args || !name_obj) {
    return {};
  }
  PyTuple_SetItem(args.get(), 0, name_obj.release());
  PyTuple_SetItem(args.get(), 1, Py_NewRef(members_tuple));

  PyRef kwargs = PyRef::Steal(PyDict_New());
  PyRef mod_name_obj = PyRef::Steal(PyUnicode_FromString(mod_name));
  if (!kwargs || !mod_name_obj) {
    return {};
  }
  if (PyDict_SetItemString(kwargs.get(), "module", mod_name_obj.get()) < 0) {
    return {};
  }
  if (mixin_type != nullptr &&
      PyDict_SetItemString(kwargs.get(), "type", mixin_type) < 0) {
    return {};
  }
  return PyRef::Steal(PyObject_Call(enum_cls.get(), args.get(), kwargs.get()));
}

// Builds the ((name, value), ...) members tuple for an Enum whose member values
// equal their index in names.
PyRef BuildEnumMembers(const char* const* names, int num_names) {
  PyRef members = PyRef::Steal(PyTuple_New(num_names));
  if (!members) {
    return {};
  }
  for (int i = 0; i < num_names; ++i) {
    PyRef pair = PyRef::Steal(PyTuple_New(2));
    PyRef name = PyRef::Steal(PyUnicode_FromString(names[i]));
    PyRef value = PyRef::Steal(PyLong_FromLong(i));
    if (!pair || !name || !value) {
      return {};
    }
    PyTuple_SetItem(pair.get(), 0, name.release());
    PyTuple_SetItem(pair.get(), 1, value.release());
    PyTuple_SetItem(members.get(), i, pair.release());
  }
  return members;
}

PyObject* GetStatusNotOkAttr(PyObject* self, StatusModuleState* state) {
  if (state != nullptr && state->status_attr_str != nullptr) {
    return PyObject_GetAttr(self, state->status_attr_str);
  }
  return PyObject_GetAttrString(self, "_status");
}

int SetStatusNotOkAttr(PyObject* self, StatusModuleState* state,
                       PyObject* status_obj) {
  if (status_obj == nullptr) {
    return (state != nullptr && state->status_attr_str != nullptr)
               ? PyObject_DelAttr(self, state->status_attr_str)
               : PyObject_DelAttrString(self, "_status");
  }
  return (state != nullptr && state->status_attr_str != nullptr)
             ? PyObject_SetAttr(self, state->status_attr_str, status_obj)
             : PyObject_SetAttrString(self, "_status", status_obj);
}

int StatusNotOkInit(PyObject* self, PyObject* args, PyObject* kwargs) {
  PyObject* status_obj = nullptr;
  if (kwargs == nullptr && PyTuple_Size(args) == 1) {
    status_obj = PyTuple_GetItem(args, 0);
  } else {
    static char* keywords[] = {const_cast<char*>("status"), nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "O:StatusNotOk", keywords,
                                     &status_obj)) {
      return -1;
    }
  }

  // Match StatusNotOk.__init__ contract:
  //   assert status is not None
  //   assert not status.ok()
  if (status_obj == Py_None) {
    PyErr_SetString(PyExc_AssertionError, "");
    return -1;
  }
  int is_ok = 0;
  StatusModuleState* state = GetActiveModuleState();
  StatusObjectData* native_data = TryGetNativeStatusData(state, status_obj);
  if (native_data != nullptr) {
    is_ok = ReadStatus(status_obj, native_data,
                       [](const absl::Status& status) { return status.ok(); })
                ? 1
                : 0;
  } else {
    PyRef ok_res = PyRef::Steal(PyObject_CallMethod(status_obj, "ok", nullptr));
    if (!ok_res) {
      return -1;
    }
    is_ok = PyObject_IsTrue(ok_res.get());
    if (is_ok < 0) {
      return -1;
    }
  }
  if (is_ok != 0) {
    PyErr_SetString(PyExc_AssertionError, "");
    return -1;
  }

  if (SetStatusNotOkAttr(self, state, status_obj) < 0) {
    return -1;
  }

  // Call Exception.__init__(self, str(self)) so e.args is populated and
  // subclasses overriding __str__ are dispatched. For exact StatusNotOk (or the
  // registered active StatusNotOk type) wrapping a native Status,
  // FormatStatusNotOkPyStr computes the identical string directly in C++.
  PyRef str_self;
  PyTypeObject* self_type = Py_TYPE(self);
  if (native_data != nullptr &&
      (self_type == state->status_not_ok_type ||
       reinterpret_cast<PyObject*>(self_type) ==
           state->active_status_not_ok_type.load(std::memory_order_acquire))) {
    StatusReadView status(status_obj, native_data);
    str_self = PyRef::Steal(FormatStatusNotOkPyStr(*status));
  } else {
    str_self = PyRef::Steal(PyObject_Str(self));
  }
  if (!str_self) {
    return -1;
  }
  PyRef exc_args = PyRef::Steal(PyTuple_New(1));
  if (!exc_args) {
    return -1;
  }
  PyTuple_SetItem(exc_args.get(), 0, str_self.release());
  return GetExceptionBaseSlots().init(self, exc_args.get(), nullptr);
}

PyObject* StatusNotOkGetStatus(PyObject* self, void* /*closure*/) {
  return GetStatusNotOkAttr(self, GetActiveModuleState());
}

// Fetches self._status and returns native_fn(const absl::Status&) if it is a
// native Status; otherwise returns the result of calling fallback_method on it.
template <typename F>
PyObject* WithStatusNotOkStatus(PyObject* self, const char* fallback_method,
                                F&& native_fn) {
  StatusModuleState* state = GetActiveModuleState();
  PyRef status_obj = PyRef::Steal(GetStatusNotOkAttr(self, state));
  if (!status_obj) {
    return nullptr;
  }
  if (StatusObjectData* data = TryGetNativeStatusData(state, status_obj.get());
      data != nullptr) {
    StatusReadView status(status_obj.get(), data);
    return native_fn(*status);
  }
  return PyObject_CallMethod(status_obj.get(), fallback_method, nullptr);
}

PyObject* StatusNotOkGetCode(PyObject* self, void* /*closure*/) {
  return WithStatusNotOkStatus(self, "raw_code", [](const absl::Status& s) {
    return PyLong_FromLong(s.raw_code());
  });
}

PyObject* StatusNotOkGetMessage(PyObject* self, void* /*closure*/) {
  return WithStatusNotOkStatus(self, "message", [](const absl::Status& s) {
    return DecodeUtf8Replace(s.message());
  });
}

PyObject* StatusNotOkStr(PyObject* self) {
  return WithStatusNotOkStatus(
      self, "status_not_ok_str",
      [](const absl::Status& s) { return FormatStatusNotOkPyStr(s); });
}

PyObject* StatusNotOkRichCompare(PyObject* self, PyObject* other, int op) {
  if (op != Py_EQ && op != Py_NE) {
    return Py_NewRef(Py_NotImplemented);
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  if (PyObject_TypeCheck(other, state->status_not_ok_type) == 0) {
    return Py_NewRef(Py_NotImplemented);
  }
  if (self == other) {
    return PyBool_FromLong(op == Py_EQ);
  }

  PyRef lhs_obj = PyRef::Steal(GetStatusNotOkAttr(self, state));
  PyRef rhs_obj = PyRef::Steal(GetStatusNotOkAttr(other, state));
  if (!lhs_obj || !rhs_obj) {
    return nullptr;
  }

  bool equal = false;
  StatusObjectData* lhs_data = TryGetNativeStatusData(state, lhs_obj.get());
  StatusObjectData* rhs_data = TryGetNativeStatusData(state, rhs_obj.get());
  if (lhs_data != nullptr && rhs_data != nullptr) {
    equal =
        NativeStatusesEqual(lhs_obj.get(), lhs_data, rhs_obj.get(), rhs_data);
  } else {
    absl::Status lhs;
    absl::Status rhs;
    std::string err;
    if (!CopyStatusFrom(state, lhs_obj.get(),
                        CapsuleLookupMode::kAllowAsCapsuleMethod, &lhs, &err) ||
        !CopyStatusFrom(state, rhs_obj.get(),
                        CapsuleLookupMode::kAllowAsCapsuleMethod, &rhs, &err)) {
      PyErr_SetString(PyExc_ValueError, err.c_str());
      return nullptr;
    }
    equal = (lhs == rhs);
  }
  return PyBool_FromLong(op == Py_EQ ? equal : !equal);
}

PyObject* StatusNotOkReduceEx(PyObject* self, PyObject* const* args,
                              Py_ssize_t nargs, PyObject* kwnames) {
  if (!ValidateReduceExProtocol(args, nargs, kwnames)) {
    return nullptr;
  }
  StatusModuleState* state = GetActiveModuleState();
  PyRef status_obj = PyRef::Steal(GetStatusNotOkAttr(self, state));
  if (!status_obj) {
    return nullptr;
  }
  PyRef init_args = PyRef::Steal(PyTuple_New(1));
  if (!init_args) {
    return nullptr;
  }
  PyTuple_SetItem(init_args.get(), 0, status_obj.release());

  PyRef result = PyRef::Steal(PyTuple_New(2));
  if (!result) {
    return nullptr;
  }
  PyTuple_SetItem(result.get(), 0,
                  Py_NewRef(reinterpret_cast<PyObject*>(Py_TYPE(self))));
  PyTuple_SetItem(result.get(), 1, init_args.release());
  return result.release();
}

PyGetSetDef kStatusNotOkGetSet[] = {
    {"status", StatusNotOkGetStatus, nullptr, "Underlying Status object.",
     nullptr},
    {"code", StatusNotOkGetCode, nullptr, "Raw integer status code.", nullptr},
    {"message", StatusNotOkGetMessage, nullptr, "Status error message string.",
     nullptr},
    {nullptr, nullptr, nullptr, nullptr, nullptr},
};

PyMethodDef kStatusNotOkMethods[] = {
    {"__reduce_ex__", reinterpret_cast<PyCFunction>(StatusNotOkReduceEx),
     METH_FASTCALL | METH_KEYWORDS, "Pickling support."},
    {nullptr, nullptr, 0, nullptr},
};

PyType_Slot kStatusNotOkSlots[] = {
    {Py_tp_doc,
     const_cast<char*>("Exception representing a non-OK absl::Status.")},
    {Py_tp_init, reinterpret_cast<void*>(StatusNotOkInit)},
    {Py_tp_str, reinterpret_cast<void*>(StatusNotOkStr)},
    {Py_tp_richcompare, reinterpret_cast<void*>(StatusNotOkRichCompare)},
    {Py_tp_getset, kStatusNotOkGetSet},
    {Py_tp_methods, kStatusNotOkMethods},
    {0, nullptr},
};

PyTypeObject* CreateStatusNotOkType(PyObject* module) {
  const std::string full_name = QualifiedTypeName(module, "StatusNotOk");
  if (full_name.empty()) {
    return nullptr;
  }
  // Store _status in the Exception instance __dict__ so cloning via
  // BaseException.__new__(type(e), *e.args) + __dict__.update() preserves it.
  PyType_Spec spec = {
      /*name=*/full_name.c_str(),
      /*basicsize=*/0,
      /*itemsize=*/0,
      /*flags=*/Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE,
      /*slots=*/kStatusNotOkSlots,
  };
  PyObject* type_obj = PyType_FromModuleAndSpec(module, &spec, PyExc_Exception);
  if (type_obj == nullptr) {
    return nullptr;
  }
  return reinterpret_cast<PyTypeObject*>(type_obj);
}

PyObject* CreateOkStatusSingletonObject(StatusModuleState* state) {
  PyObject* obj = AllocateStatusObject(state, state->status_type);
  if (obj == nullptr) {
    return nullptr;
  }
  StatusObjectData* data = GetStatusData(obj, state->status_type);
  data->ownership = StatusOwnership::kOkSingleton;
  data->storage.borrowed_const = NativeOkStatusSingleton();
  data->keep_alive = nullptr;
  data->InitCommon();
  return obj;
}

// Module-level Python functions.

PyObject* ModStatusCodeFromInt(PyObject* /*unused*/, PyObject* const* args,
                               Py_ssize_t nargs, PyObject* kwnames) {
  int code_int = 0;
  if (!ParseFastcallSingleIntArg(args, nargs, kwnames, "StatusCodeFromInt",
                                 "code_int", &code_int)) {
    return nullptr;
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return StatusCodeToPyObject(state, static_cast<absl::StatusCode>(code_int));
}

PyObject* ModStatusCodeAsInt(PyObject* /*unused*/, PyObject* const* args,
                             Py_ssize_t nargs, PyObject* kwnames) {
  PyObject* code_obj = nullptr;
  if (!ParseFastcallSingleArg(args, nargs, kwnames, "StatusCodeAsInt", "code",
                              &code_obj)) {
    return nullptr;
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  absl::StatusCode code;
  const int res = StatusCodeFromPyObject(state, code_obj, &code);
  if (res < 0) {
    return nullptr;
  }
  if (res == 0) {
    PyErr_SetString(
        PyExc_TypeError,
        "StatusCodeAsInt(): incompatible function arguments; expected "
        "StatusCode.");
    return nullptr;
  }
  return PyLong_FromLong(static_cast<int>(code));
}

PyObject* ModIsOk(PyObject* /*unused*/, PyObject* const* args, Py_ssize_t nargs,
                  PyObject* kwnames) {
  PyObject* status_or = nullptr;
  if (!ParseFastcallSingleArg(args, nargs, kwnames, "is_ok", "status_or",
                              &status_or)) {
    return nullptr;
  }
  if (status_or == Py_None) {
    Py_RETURN_TRUE;
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  if (StatusObjectData* data = TryGetNativeStatusData(state, status_or);
      data != nullptr) {
    return PyBool_FromLong(
        ReadStatus(status_or, data,
                   [](const absl::Status& status) { return status.ok(); }));
  }
  ExtractedStatusCapsule extracted = ExtractStatusPtrFromCapsule(
      status_or, CapsuleLookupMode::kAllowAsCapsuleMethod);
  if (!extracted) {
    // Any non-Status object represents an OK StatusOr payload.
    Py_RETURN_TRUE;
  }
  return PyBool_FromLong(extracted.ptr->ok());
}

PyObject* BuildStatusNotOkObject(StatusModuleState* state,
                                 absl::Status status) {
  PyRef py_status = PyRef::Steal(NewStatus(state, std::move(status)));
  if (!py_status) {
    return nullptr;
  }
  PyTypeObject* exc_type = ResolveActiveStatusNotOkType(state);
  if (exc_type == nullptr) {
    return nullptr;
  }
  return PyObject_CallFunctionObjArgs(reinterpret_cast<PyObject*>(exc_type),
                                      py_status.get(), nullptr);
}

PyObject* ModBuildStatusNotOk(PyObject* /*unused*/, PyObject* const* args,
                              Py_ssize_t nargs, PyObject* kwnames) {
  PyObject* code_obj = nullptr;
  PyObject* msg_obj = nullptr;
  if (!ParseFastcallTwoArgs(args, nargs, kwnames, "BuildStatusNotOk", "code",
                            "msg", &code_obj, &msg_obj)) {
    return nullptr;
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  absl::StatusCode code;
  const int res = StatusCodeFromPyObject(state, code_obj, &code);
  if (res < 0) {
    return nullptr;
  }
  if (res == 0) {
    PyErr_SetString(
        PyExc_TypeError,
        "BuildStatusNotOk(): incompatible function arguments; expected "
        "(code: StatusCode, msg: str | bytes).");
    return nullptr;
  }
  absl::string_view msg;
  if (!PyArgToStringView(msg_obj, &msg, "msg")) {
    return nullptr;
  }
  return BuildStatusNotOkObject(state, absl::Status(code, msg));
}

template <absl::StatusCode kCode>
PyObject* ModErrorFactory(PyObject* /*unused*/, PyObject* const* args,
                          Py_ssize_t nargs, PyObject* kwnames) {
  absl::string_view message;
  if (!ParseFastcallSingleStringViewArg(
          args, nargs, kwnames,
          kErrorFactoryNames[static_cast<int>(kCode)].c_str(), "message",
          &message)) {
    return nullptr;
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return NewStatus(state, absl::Status(kCode, message));
}

template <std::size_t... kIdx>
std::array<PyMethodDef, 5 + sizeof...(kIdx)> BuildModuleMethods(
    std::index_sequence<kIdx...>) {
  return {{
      {"StatusCodeFromInt", reinterpret_cast<PyCFunction>(ModStatusCodeFromInt),
       METH_FASTCALL | METH_KEYWORDS, "Converts an int to a StatusCode."},
      {"StatusCodeAsInt", reinterpret_cast<PyCFunction>(ModStatusCodeAsInt),
       METH_FASTCALL | METH_KEYWORDS, "Converts a StatusCode to an int."},
      {"is_ok", reinterpret_cast<PyCFunction>(ModIsOk),
       METH_FASTCALL | METH_KEYWORDS,
       "Returns False only if passed a non-OK Status; otherwise returns True."},
      {"BuildStatusNotOk", reinterpret_cast<PyCFunction>(ModBuildStatusNotOk),
       METH_FASTCALL | METH_KEYWORDS,
       "Builds a StatusNotOk exception for (code, msg)."},
      PyMethodDef{kErrorFactoryNames[kIdx + 1].c_str(),
                  reinterpret_cast<PyCFunction>(
                      ModErrorFactory<static_cast<absl::StatusCode>(kIdx + 1)>),
                  METH_FASTCALL | METH_KEYWORDS, nullptr}...,
      {nullptr, nullptr, 0, nullptr},
  }};
}

// PyAbslStatusApi implementation functions.

int ApiIsStatus(PyObject* obj) {
  return TryGetNativeStatusData(GetActiveModuleState(), obj) != nullptr ? 1 : 0;
}

const absl::Status* ApiGetConstStatusPtr(PyObject* obj) {
  StatusObjectData* data = TryGetNativeStatusData(GetActiveModuleState(), obj);
  if (data == nullptr) {
    return nullptr;
  }
  data->MaybeEnableDeferredRefcount(obj);
  return data->ConstPtr();
}

const absl::Status* ApiGetImmutableStatusPtr(PyObject* obj) {
  StatusObjectData* data = TryGetNativeStatusData(GetActiveModuleState(), obj);
  if (data == nullptr) {
    return nullptr;
  }
  return data->TryGetImmutablePtr(obj);
}

absl::Status* ApiGetMutableStatusPtr(PyObject* obj) {
  StatusObjectData* data = TryGetNativeStatusData(GetActiveModuleState(), obj);
  if (data == nullptr || !data->CanMutate()) {
    return nullptr;
  }
  return static_cast<absl::Status*>(GetRawStatusPtrForExport(obj, data));
}

int ApiCopyStatus(PyObject* obj, absl::Status* out, PyAbslStatusCopyMode mode) {
  if (obj == nullptr || out == nullptr) {
    PyErr_SetString(PyExc_ValueError, "Null argument passed to copy_status.");
    return -1;
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return -1;
  }
  if (mode == kPyAbslStatusCopyAllowCapsule) {
    return CopyStatusFrom(state, obj, CapsuleLookupMode::kAllowAsCapsuleMethod,
                          out)
               ? 1
               : 0;
  }
  StatusObjectData* data = TryGetNativeStatusData(state, obj);
  if (data == nullptr) {
    return 0;
  }
  *out = SnapshotStatus(obj, data);
  return 1;
}

int ApiStatusCodeFromPy(PyObject* obj, absl::StatusCode* out) {
  if (obj == nullptr || out == nullptr) {
    PyErr_SetString(PyExc_ValueError,
                    "Null argument passed to status_code_from_py.");
    return -1;
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return -1;
  }
  return StatusCodeFromPyObject(state, obj, out);
}

PyObject* ApiFromStatus(absl::Status status) {
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return NewStatus(state, std::move(status));
}

PyObject* ApiFromStatusRef(absl::Status& status, PyObject* keep_alive) {
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return NewStatusFromRef(state, status, keep_alive);
}

PyObject* ApiFromStatusConstRef(const absl::Status& status,
                                PyObject* keep_alive) {
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return NewStatusFromConstRef(state, status, keep_alive);
}

PyObject* ApiGetOkStatusSingleton() {
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return Py_NewRef(state->ok_status_singleton);
}

PyObject* ApiStatusCodeToPy(absl::StatusCode code) {
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return StatusCodeToPyObject(state, code);
}

int ApiSetErrorIfNotOk(absl::Status status) {
  if (status.ok()) {
    return 0;
  }
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return -1;
  }
  PyRef exc = PyRef::Steal(BuildStatusNotOkObject(state, std::move(status)));
  if (!exc) {
    return -1;
  }
  PyErr_SetObject(reinterpret_cast<PyObject*>(Py_TYPE(exc.get())), exc.get());
  return -1;
}

const PyAbslStatusApi kApiTable = {
    /*abi_version=*/kPyAbslStatusApiVersion,
    /*struct_size=*/static_cast<uint32_t>(sizeof(PyAbslStatusApi)),
    /*is_status=*/ApiIsStatus,
    /*get_const_status_ptr=*/ApiGetConstStatusPtr,
    /*get_mutable_status_ptr=*/ApiGetMutableStatusPtr,
    /*copy_status=*/ApiCopyStatus,
    /*status_code_from_py=*/ApiStatusCodeFromPy,
    /*from_status=*/ApiFromStatus,
    /*from_status_ref=*/ApiFromStatusRef,
    /*from_status_const_ref=*/ApiFromStatusConstRef,
    /*get_ok_status_singleton=*/ApiGetOkStatusSingleton,
    /*status_code_to_py=*/ApiStatusCodeToPy,
    /*set_error_if_not_ok=*/ApiSetErrorIfNotOk,
    /*get_immutable_status_ptr=*/ApiGetImmutableStatusPtr,
};

int PopulateModuleFromState(PyObject* module, StatusModuleState* state) {
  // Export _API capsule using the compile-time kStatusApiCapsuleName.
  PyRef api_capsule = PyRef::Steal(
      PyCapsule_New(const_cast<void*>(static_cast<const void*>(&kApiTable)),
                    kStatusApiCapsuleName.data(), nullptr));
  if (!api_capsule) {
    return -1;
  }

  if (PyModule_AddObjectRef(module, "InitFromTag", state->init_from_tag_type) <
          0 ||
      PyModule_AddObjectRef(module, "StatusCode", state->status_code_type) <
          0 ||
      PyModule_AddObjectRef(module, "Status",
                            reinterpret_cast<PyObject*>(state->status_type)) <
          0 ||
      PyModule_AddObjectRef(
          module, "StatusNotOk",
          reinterpret_cast<PyObject*>(state->status_not_ok_type)) < 0 ||
      PyModule_AddObjectRef(module, kStatusApiAttrName, api_capsule.get()) <
          0) {
    return -1;
  }

  return 0;
}

int ExecNativeStatusModule(PyObject* module) {
  if (g_module_init_state.load(std::memory_order_acquire) ==
      ModuleInitState::kInitialized) {
    return PopulateModuleFromState(module, GetActiveModuleState());
  }
  ModuleInitState expected = ModuleInitState::kUninit;
  if (!g_module_init_state.compare_exchange_strong(
          expected, ModuleInitState::kInitializing, std::memory_order_acq_rel,
          std::memory_order_acquire)) {
    if (expected == ModuleInitState::kInitialized) {
      return PopulateModuleFromState(module, GetActiveModuleState());
    }
    PyErr_SetString(PyExc_RuntimeError,
                    "Native absl::Status module is already being initialized.");
    return -1;
  }
  static absl::NoDestructor<StatusModuleState> kSingletonState;
  StatusModuleState* state = kSingletonState.get();
  struct InitStateGuard {
    StatusModuleState* state;
    bool committed = false;
    ~InitStateGuard() {
      if (!committed) {
        ForEachOwnedRef(state, [](auto*& ref) {
          Py_CLEAR(ref);
          return 0;
        });
        g_module_init_state.store(ModuleInitState::kUninit,
                                  std::memory_order_release);
      }
    }
  } init_guard{state};
  new (&state->active_status_not_ok_type) std::atomic<PyObject*>(nullptr);
  state->module_def = PyModule_GetDef(module);

  for (const InternedStringEntry& entry : kInternedStrings) {
    PyObject* interned = PyUnicode_InternFromString(entry.text);
    if (interned == nullptr) {
      return -1;
    }
    state->*entry.field = interned;
  }

  // Create InitFromTag enum.
  constexpr int kNumInitFromTags = static_cast<int>(kInitFromTagNames.size());
  PyRef init_members =
      BuildEnumMembers(kInitFromTagNames.data(), kNumInitFromTags);
  if (!init_members) {
    return -1;
  }
  PyRef init_tag_type =
      CreateEnumType(module, "InitFromTag", init_members.get(), nullptr);
  if (!init_tag_type) {
    return -1;
  }
  state->init_from_tag_type = init_tag_type.release();
  PyObject** const init_from_tag_members[] = {
      &state->init_from_tag_capsule,
      &state->init_from_tag_capsule_direct_only,
      &state->init_from_tag_serialized,
  };
  static_assert(std::size(init_from_tag_members) == kNumInitFromTags);
  for (int i = 0; i < kNumInitFromTags; ++i) {
    *init_from_tag_members[i] =
        PyObject_GetAttrString(state->init_from_tag_type, kInitFromTagNames[i]);
    if (*init_from_tag_members[i] == nullptr) {
      return -1;
    }
  }

  // Create StatusCode enum with C-level __int__/__index__ mixin.
  PyRef mixin_type = CreateIntIndexMixinType(module);
  if (!mixin_type) {
    return -1;
  }
  PyRef code_members = BuildEnumMembers(kCanonicalStatusCodeNames.data(),
                                        kNumCanonicalStatusCodes);
  if (!code_members) {
    return -1;
  }
  PyRef status_code_type = CreateEnumType(module, "StatusCode",
                                          code_members.get(), mixin_type.get());
  if (!status_code_type) {
    return -1;
  }
  state->status_code_type = status_code_type.release();
  for (int i = 0; i < kNumCanonicalStatusCodes; ++i) {
    state->status_code_members[i] = PyObject_GetAttrString(
        state->status_code_type, kCanonicalStatusCodeNames[i]);
    if (state->status_code_members[i] == nullptr) {
      return -1;
    }
  }

  // Create Status and StatusNotOk heap types.
  state->status_type = CreateStatusType(module);
  if (state->status_type == nullptr) {
    return -1;
  }
  state->status_alloc = reinterpret_cast<allocfunc>(
      PyType_GetSlot(state->status_type, Py_tp_alloc));
  state->status_free = reinterpret_cast<freefunc>(
      PyType_GetSlot(state->status_type, Py_tp_free));
  state->status_not_ok_type = CreateStatusNotOkType(module);
  if (state->status_not_ok_type == nullptr) {
    return -1;
  }

  state->ok_status_singleton = CreateOkStatusSingletonObject(state);
  if (state->ok_status_singleton == nullptr) {
    return -1;
  }

  // Mark freshly created, unpublished module types, enum members, and the
  // OkStatus singleton immortal under Py_GIL_DISABLED so C-API
  // Py_INCREF/Py_DECREF (including _PyType_AllocNoTrack and StatusDealloc) skip
  // atomic shared-refcount updates across cores. Interned strings from
  // PyUnicode_InternFromString are intentionally excluded because they may
  // already be shared in the global intern table.
  MakeImmortalForFreeThreading(reinterpret_cast<PyObject*>(state->status_type));
  MakeImmortalForFreeThreading(
      reinterpret_cast<PyObject*>(state->status_not_ok_type));
  MakeImmortalForFreeThreading(state->status_code_type);
  MakeImmortalForFreeThreading(state->init_from_tag_type);
  MakeImmortalForFreeThreading(state->init_from_tag_capsule);
  MakeImmortalForFreeThreading(state->init_from_tag_capsule_direct_only);
  MakeImmortalForFreeThreading(state->init_from_tag_serialized);
  MakeImmortalForFreeThreading(state->ok_status_singleton);
  for (PyObject* member : state->status_code_members) {
    MakeImmortalForFreeThreading(member);
  }

  if (PopulateModuleFromState(module, state) < 0) {
    return -1;
  }

  // Publish global state and strong type references only after all fallible
  // initialization steps have succeeded so failed execs cannot leave dangling
  // pointers or clobber active state.
  Py_INCREF(reinterpret_cast<PyObject*>(state->status_type));
  g_status_type.store(state->status_type, std::memory_order_release);
  SetActiveModuleState(state);
  g_module_init_state.store(ModuleInitState::kInitialized,
                            std::memory_order_release);
  init_guard.committed = true;
  return 0;
}

PyModuleDef_Slot kModuleSlots[] = {
    {Py_mod_exec, reinterpret_cast<void*>(ExecNativeStatusModule)},
#if defined(Py_mod_multiple_interpreters) && \
    (!defined(Py_LIMITED_API) || Py_LIMITED_API + 0 >= 0x030C0000)
    {Py_mod_multiple_interpreters, Py_MOD_MULTIPLE_INTERPRETERS_NOT_SUPPORTED},
#endif
#if defined(Py_mod_gil) && \
    (!defined(Py_LIMITED_API) || Py_LIMITED_API + 0 >= 0x030D0000)
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
#endif
    {0, nullptr},
};

PyModuleDef* GetNativeStatusModuleDefImpl() {
  static auto module_methods = BuildModuleMethods(
      std::make_index_sequence<kNumCanonicalStatusCodes - 1>{});
  static PyModuleDef module_def = {
      PyModuleDef_HEAD_INIT,
      /*m_name=*/"status",
      /*m_doc=*/"Native CPython bindings for absl::Status.",
      /*m_size=*/0,
      /*m_methods=*/module_methods.data(),
      /*m_slots=*/kModuleSlots,
      /*m_traverse=*/nullptr,
      /*m_clear=*/nullptr,
      /*m_free=*/nullptr,
  };
  return &module_def;
}

}  // namespace

const absl::Status* NativeOkStatusSingleton() {
  static const absl::NoDestructor<absl::Status> kSingleton;
  return kSingleton.get();
}

PyObject* DecodeUtf8Replace(absl::string_view text) {
  return PyUnicode_DecodeUTF8(text.data(), static_cast<Py_ssize_t>(text.size()),
                              "replace");
}

bool PyArgToStringView(PyObject* obj, absl::string_view* out,
                       const char* arg_name) {
  if (PyUnicode_Check(obj)) {
    Py_ssize_t size = 0;
    const char* data = PyUnicode_AsUTF8AndSize(obj, &size);
    if (data == nullptr) {
      return false;
    }
    *out = absl::string_view(data, static_cast<std::size_t>(size));
    return true;
  }
  if (PyBytes_Check(obj)) {
    char* data = nullptr;
    Py_ssize_t size = 0;
    if (PyBytes_AsStringAndSize(obj, &data, &size) < 0) {
      return false;
    }
    *out = absl::string_view(data, static_cast<std::size_t>(size));
    return true;
  }
  PyTypeObject* tp =
      PyType_Check(obj) ? reinterpret_cast<PyTypeObject*>(obj) : Py_TYPE(obj);
#if PY_VERSION_HEX >= 0x030B0000
  PyRef name_obj = PyRef::Steal(PyType_GetName(tp));
#else
  PyRef name_obj = PyRef::Steal(
      PyObject_GetAttrString(reinterpret_cast<PyObject*>(tp), "__name__"));
#endif
  if (name_obj) {
    PyErr_Format(PyExc_TypeError, "Expected str or bytes for '%s', got %U.",
                 arg_name, name_obj.get());
  } else {
    PyErr_Clear();
    PyErr_Format(PyExc_TypeError,
                 "Expected str or bytes for '%s', got <unknown>.", arg_name);
  }
  return false;
}

std::string PyObjectClassName(PyObject* obj) {
  PyTypeObject* tp =
      PyType_Check(obj) ? reinterpret_cast<PyTypeObject*>(obj) : Py_TYPE(obj);
#if PY_VERSION_HEX >= 0x030B0000
  PyRef name_obj = PyRef::Steal(PyType_GetName(tp));
#else
  PyRef name_obj = PyRef::Steal(
      PyObject_GetAttrString(reinterpret_cast<PyObject*>(tp), "__name__"));
#endif
  if (!name_obj) {
    PyErr_Clear();
    return "<unknown>";
  }
  Py_ssize_t size = 0;
  const char* utf8 = PyUnicode_AsUTF8AndSize(name_obj.get(), &size);
  if (utf8 == nullptr) {
    PyErr_Clear();
    return "<unknown>";
  }
  return std::string(utf8, static_cast<std::size_t>(size));
}

ExtractedStatusCapsule ExtractStatusPtrFromCapsule(
    PyObject* obj, CapsuleLookupMode lookup_mode, std::string* error_out) {
  if (PyCapsule_CheckExact(obj)) {
    void* ptr = PyCapsule_GetPointer(obj, kStatusCapsuleName);
    if (PyErr_Occurred()) {
      PyErr_Clear();
      if (error_out != nullptr) {
        *error_out = absl::StrCat("obj is a capsule with name ",
                                  QuotedNameOrNull(PyCapsule_GetName(obj)),
                                  " but \"::absl::Status\" is expected.");
      }
      return {};
    }
    return {static_cast<absl::Status*>(ptr), PyRef()};
  }
  if (lookup_mode == CapsuleLookupMode::kDirectOnly) {
    if (error_out != nullptr) {
      *error_out =
          absl::StrCat(PyObjectClassName(obj), " object is not a capsule.");
    }
    return {};
  }
  PyRef capsule;
  if (error_out == nullptr) {
    StatusModuleState* state = GetActiveModuleState();
    PyObject* attr_name =
        state != nullptr ? state->as_absl_status_str : nullptr;
    PyRef method;
#if PY_VERSION_HEX >= 0x030D0000 && \
    (!defined(Py_LIMITED_API) || Py_LIMITED_API + 0 >= 0x030D0000)
    PyObject* method_ptr = nullptr;
    const int rc = attr_name != nullptr
                       ? PyObject_GetOptionalAttr(obj, attr_name, &method_ptr)
                       : PyObject_GetOptionalAttrString(obj, "as_absl_Status",
                                                        &method_ptr);
    if (rc <= 0) {
      if (rc < 0) {
        PyErr_Clear();
      }
      return {};
    }
    method = PyRef::Steal(method_ptr);
#else
    // Use PyObject_HasAttr first on Limited API < 3.13 because CPython
    // implements it via _PyObject_LookupAttr without constructing/formatting
    // an AttributeError exception on non-Status objects.
    const int has_attr = attr_name != nullptr
                             ? PyObject_HasAttr(obj, attr_name)
                             : PyObject_HasAttrString(obj, "as_absl_Status");
    if (has_attr <= 0) {
      return {};
    }
    method = PyRef::Steal(attr_name != nullptr
                              ? PyObject_GetAttr(obj, attr_name)
                              : PyObject_GetAttrString(obj, "as_absl_Status"));
    if (!method) {
      PyErr_Clear();
      return {};
    }
#endif
    capsule = PyRef::Steal(PyObject_CallNoArgs(method.get()));
    if (!capsule) {
      PyErr_Clear();
      return {};
    }
  } else {
    capsule = PyRef::Steal(PyObject_CallMethod(obj, "as_absl_Status", nullptr));
    if (!capsule) {
#if PY_VERSION_HEX >= 0x030C0000
      PyRef exc = PyRef::Steal(PyErr_GetRaisedException());
#else
      PyObject* ptype = nullptr;
      PyObject* pvalue = nullptr;
      PyObject* ptraceback = nullptr;
      PyErr_Fetch(&ptype, &pvalue, &ptraceback);
      PyErr_NormalizeException(&ptype, &pvalue, &ptraceback);
      PyRef exc = PyRef::Steal(pvalue);
      Py_XDECREF(ptype);
      Py_XDECREF(ptraceback);
#endif
      std::string exc_type =
          exc ? PyObjectClassName(
                    reinterpret_cast<PyObject*>(Py_TYPE(exc.get())))
              : "<unknown>";
      std::string exc_msg = exc ? FormatRaisedExceptionMessage(exc.get())
                                : "<message unavailable>";
      *error_out = absl::StrCat(PyObjectClassName(obj),
                                ".as_absl_Status() call failed: ", exc_type,
                                ": ", exc_msg);
      return {};
    }
  }
  if (!PyCapsule_CheckExact(capsule.get())) {
    if (error_out != nullptr) {
      *error_out = absl::StrCat(
          PyObjectClassName(obj), ".as_absl_Status() returned an object (",
          PyObjectClassName(capsule.get()), ") that is not a capsule.");
    }
    return {};
  }
  void* ptr = PyCapsule_GetPointer(capsule.get(), kStatusCapsuleName);
  if (PyErr_Occurred()) {
    PyErr_Clear();
    if (error_out != nullptr) {
      *error_out =
          absl::StrCat(PyObjectClassName(obj),
                       ".as_absl_Status() returned a capsule with name ",
                       QuotedNameOrNull(PyCapsule_GetName(capsule.get())),
                       " but \"::absl::Status\" is expected.");
    }
    return {};
  }
  return {static_cast<absl::Status*>(ptr), std::move(capsule)};
}

int StatusCodeFromPyObject(const StatusModuleState* state, PyObject* obj,
                           absl::StatusCode* out) {
  if (state == nullptr || state->status_code_type == nullptr) {
    PyErr_SetString(PyExc_SystemError,
                    "Native status module is not initialized.");
    return -1;
  }
  if (reinterpret_cast<PyObject*>(Py_TYPE(obj)) != state->status_code_type) {
    return 0;
  }
  for (int i = 0; i < kNumCanonicalStatusCodes; ++i) {
    if (state->status_code_members[i] == obj) {
      *out = static_cast<absl::StatusCode>(i);
      return 1;
    }
  }
  PyErr_SetString(PyExc_ValueError, "Unknown StatusCode member.");
  return -1;
}

PyObject* StatusCodeToPyObject(const StatusModuleState* state,
                               absl::StatusCode code) {
  const int code_int = static_cast<int>(code);
  if (code_int < 0 || code_int >= kNumCanonicalStatusCodes) {
    PyErr_Format(PyExc_ValueError,
                 "code_int=%d is not a valid absl::StatusCode", code_int);
    return nullptr;
  }
  return Py_NewRef(state->status_code_members[code_int]);
}

PyTypeObject* ResolveActiveStatusNotOkType(StatusModuleState* state) {
  PyObject* cached =
      state->active_status_not_ok_type.load(std::memory_order_acquire);
  if (cached != nullptr) {
    return reinterpret_cast<PyTypeObject*>(cached);
  }

  PyRef resolved;

  if (!resolved) {
    resolved =
        PyRef::NewRef(reinterpret_cast<PyObject*>(state->status_not_ok_type));
  }
  return reinterpret_cast<PyTypeObject*>(
      PublishOnce(state->active_status_not_ok_type, resolved.release()));
}

bool CopyStatusFrom(const StatusModuleState* state, PyObject* obj,
                    CapsuleLookupMode lookup_mode, absl::Status* out,
                    std::string* error_out) {
  if (lookup_mode == CapsuleLookupMode::kAllowAsCapsuleMethod) {
    if (StatusObjectData* data = TryGetNativeStatusData(state, obj);
        data != nullptr) {
      *out = SnapshotStatus(obj, data);
      return true;
    }
  }
  ExtractedStatusCapsule extracted =
      ExtractStatusPtrFromCapsule(obj, lookup_mode, error_out);
  if (!extracted) {
    return false;
  }
  *out = *extracted.ptr;
  return true;
}

std::string QualifiedTypeName(PyObject* module, const char* type_name) {
  const char* mod_name = PyModule_GetName(module);
  if (mod_name == nullptr) {
    return {};
  }
  return absl::StrCat(mod_name, ".", type_name);
}

PyModuleDef* GetNativeStatusModuleDef() {
  return GetNativeStatusModuleDefImpl();
}

}  // namespace pybind11_abseil::native_status
