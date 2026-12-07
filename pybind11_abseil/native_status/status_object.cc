#include <pybind11_abseil/native_status/python_h.h>

#if defined(Py_GIL_DISABLED)
#include <atomic>
#endif
#include <cstddef>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/inlined_vector.h"
#include "absl/status/status.h"
#include "absl/strings/cord.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "pybind11_abseil/native_status/internal.h"

namespace pybind11_abseil::native_status {
namespace {

// Combines two hash values using the same formula as register_status_bindings.
std::size_t CombineHashes(std::size_t lhs, std::size_t rhs) {
  lhs ^= rhs + 0x9e3779b9 + (lhs << 6) + (lhs >> 2);
  return lhs;
}

void DestroyOwnedStatus(StatusObjectData* data) {
  if (data->initialized) {
#if defined(Py_GIL_DISABLED)
    delete data->mutated_status.exchange(nullptr, std::memory_order_relaxed);
    data->mutated_status.~atomic();
    data->deferred_refcount_enabled.~atomic();
#endif
    if (data->ownership == StatusOwnership::kOwned) {
      data->storage.owned.~Status();
    }
    data->initialized = false;
  }
}

void AssignStatus(PyObject* self, StatusObjectData* data,
                  absl::Status&& new_status) {
#if defined(Py_GIL_DISABLED)
  // Only write directly to storage.owned when the current thread has provably
  // exclusive ownership (no deferred refcounting, no shared refcount/weakrefs,
  // and no prior mutation) so it remains eligible for lock-free immutable
  // reads. Otherwise synchronize via mutated_status under PyCriticalSection.
#if PY_VERSION_HEX >= 0x030E0000
  const bool uniquely_owned =
      PyUnstable_Object_IsUniquelyReferenced(self) != 0 &&
      data->deferred_refcount_enabled.load(std::memory_order_relaxed) == 0;
#else
  const bool uniquely_owned =
      _Py_IsOwnedByCurrentThread(self) && self->ob_ref_local == 1 &&
      _Py_atomic_load_ssize_relaxed(&self->ob_ref_shared) == 0 &&
      data->deferred_refcount_enabled.load(std::memory_order_relaxed) == 0;
#endif
  if (data->ownership == StatusOwnership::kOwned && data->initialized &&
      uniquely_owned &&
      data->mutated_status.load(std::memory_order_relaxed) == nullptr) {
    data->storage.owned = std::move(new_status);
    return;
  }
  WriteStatus(self, data, [&new_status](absl::Status* mut) {
    if (mut != nullptr) {
      *mut = std::move(new_status);
    }
  });
#else
  (void)self;
  if (data->ownership == StatusOwnership::kOwned) {
    data->storage.owned = std::move(new_status);
  } else if (data->ownership == StatusOwnership::kBorrowedMutable) {
    *data->storage.borrowed_mut = std::move(new_status);
  }
#endif
}

bool InitFromSerialized(const StatusModuleState* state, PyObject* obj,
                        absl::Status* out) {
  if (!PyTuple_Check(obj)) {
    PyErr_SetString(PyExc_TypeError, "Serialized state must be a tuple.");
    return false;
  }
  const Py_ssize_t state_len = PyTuple_Size(obj);
  if (state_len != 3) {
    PyErr_Format(PyExc_ValueError, "Unexpected len(state) == %zd [%s:%d]",
                 state_len, __FILE__, __LINE__);
    return false;
  }

  PyObject* code_obj = PyTuple_GetItem(obj, 0);
  PyObject* message_obj = PyTuple_GetItem(obj, 1);
  PyObject* payloads_obj = PyTuple_GetItem(obj, 2);

  absl::StatusCode code;
  const int code_res = StatusCodeFromPyObject(state, code_obj, &code);
  if (code_res < 0) {
    return false;
  }
  if (code_res == 0) {
    PyErr_SetString(PyExc_TypeError,
                    "Expected StatusCode for serialized state[0].");
    return false;
  }

  absl::string_view message;
  if (!PyArgToStringView(message_obj, &message, "message")) {
    return false;
  }

  if (!PyTuple_Check(payloads_obj)) {
    PyErr_SetString(PyExc_TypeError,
                    "Expected tuple of payloads for serialized state[2].");
    return false;
  }

  absl::Status status(code, message);
  const Py_ssize_t num_payloads = PyTuple_Size(payloads_obj);
  for (Py_ssize_t i = 0; i < num_payloads; ++i) {
    PyObject* item = PyTuple_GetItem(payloads_obj, i);
    if (!PyTuple_Check(item)) {
      PyErr_SetString(PyExc_TypeError,
                      "Expected (type_url, payload) tuple in payloads.");
      return false;
    }
    const Py_ssize_t item_len = PyTuple_Size(item);
    if (item_len != 2) {
      PyErr_Format(PyExc_ValueError,
                   "Unexpected len(tuple) == %zd where (type_url, payload) is "
                   "expected [%s:%d]",
                   item_len, __FILE__, __LINE__);
      return false;
    }
    absl::string_view type_url;
    absl::string_view payload;
    if (!PyArgToStringView(PyTuple_GetItem(item, 0), &type_url, "type_url") ||
        !PyArgToStringView(PyTuple_GetItem(item, 1), &payload, "payload")) {
      return false;
    }
    status.SetPayload(type_url, absl::Cord(payload));
  }
  *out = std::move(status);
  return true;
}

PyObject* StatusNew(PyTypeObject* subtype, PyObject* /*args*/,
                    PyObject* /*kwargs*/) {
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return NewStatusOfType(state, subtype, absl::Status());
}

#if !defined(Py_LIMITED_API) || Py_LIMITED_API + 0 >= 0x030E0000
PyObject* StatusVectorcall(PyObject* callable, PyObject* const* args,
                           std::size_t nargsf, PyObject* kwnames) {
  const Py_ssize_t nargs = PyVectorcall_NARGS(nargsf);
  auto* subtype = reinterpret_cast<PyTypeObject*>(callable);
  StatusModuleState* state = GetActiveModuleState();
  if (state != nullptr) {
    if (kwnames == nullptr && nargs == 0) {
      return NewStatusOfType(state, subtype, absl::OkStatus());
    }
    PyObject* code_obj = nullptr;
    PyObject* msg_obj = nullptr;
    if (kwnames == nullptr && nargs == 2) {
      code_obj = args[0];
      msg_obj = args[1];
    } else if (kwnames != nullptr && nargs == 0 && PyTuple_Size(kwnames) == 2) {
      PyObject* k0 = PyTuple_GetItem(kwnames, 0);
      PyObject* k1 = PyTuple_GetItem(kwnames, 1);
      if (k0 == state->kw_code && k1 == state->kw_msg) {
        code_obj = args[0];
        msg_obj = args[1];
      } else if (k0 == state->kw_msg && k1 == state->kw_code) {
        msg_obj = args[0];
        code_obj = args[1];
      }
    }
    if (code_obj != nullptr) {
      absl::StatusCode code;
      const int code_res = StatusCodeFromPyObject(state, code_obj, &code);
      if (code_res == 1) {
        absl::string_view msg;
        if (!PyArgToStringView(msg_obj, &msg, "msg")) {
          return nullptr;
        }
        return NewStatusOfType(state, subtype, absl::Status(code, msg));
      }
      if (code_res < 0) {
        return nullptr;
      }
    }
  }

  // Fallback for kwargs, InitFromTag, Google3 overloads, or error diagnostics.
  PyRef args_tuple = PyRef::Steal(PyTuple_New(nargs));
  if (!args_tuple) {
    return nullptr;
  }
  for (Py_ssize_t i = 0; i < nargs; ++i) {
    PyTuple_SetItem(args_tuple.get(), i, Py_NewRef(args[i]));
  }
  PyRef kwargs_dict;
  if (kwnames != nullptr) {
    const Py_ssize_t nkwargs = PyTuple_Size(kwnames);
    kwargs_dict = PyRef::Steal(PyDict_New());
    if (!kwargs_dict) {
      return nullptr;
    }
    for (Py_ssize_t i = 0; i < nkwargs; ++i) {
      if (PyDict_SetItem(kwargs_dict.get(), PyTuple_GetItem(kwnames, i),
                         args[nargs + i]) < 0) {
        return nullptr;
      }
    }
  }
  auto type_call =
      reinterpret_cast<ternaryfunc>(PyType_GetSlot(&PyType_Type, Py_tp_call));
  return type_call(callable, args_tuple.get(), kwargs_dict.get());
}
#endif

int StatusInit(PyObject* self, PyObject* args, PyObject* kwargs) {
  StatusModuleState* state = nullptr;
  StatusObjectData* data = GetValidatedStatusData(self, &state);
  if (data == nullptr) {
    return -1;
  }
  if (!data->CanMutate()) {
    PyErr_SetString(PyExc_TypeError, "Cannot re-initialize immutable Status.");
    return -1;
  }

  const Py_ssize_t nargs = PyTuple_Size(args);
  const Py_ssize_t nkwargs = kwargs != nullptr ? PyDict_Size(kwargs) : 0;

  // Overload 1: Status()
  if (nargs == 0 && nkwargs == 0) {
    AssignStatus(self, data, absl::OkStatus());
    return 0;
  }

  // Fast path for the most common positional constructor:
  // Status(code: StatusCode, msg: str | bytes).
  // StatusCode is an Enum (neither InitFromTag, int, nor StatusProto), so
  // checking its exact type avoids redundant InitFromTag and Google3 hook
  // dispatch on every Status(StatusCode.X, msg) call.
  if (kwargs == nullptr && nargs == 2) {
    PyObject* code_obj = PyTuple_GetItem(args, 0);
    if (reinterpret_cast<PyObject*>(Py_TYPE(code_obj)) ==
        state->status_code_type) {
      absl::StatusCode code;
      const int code_res = StatusCodeFromPyObject(state, code_obj, &code);
      if (code_res < 0) {
        return -1;
      }
      absl::string_view msg;
      if (!PyArgToStringView(PyTuple_GetItem(args, 1), &msg, "msg")) {
        return -1;
      }
      AssignStatus(self, data, absl::Status(code, msg));
      return 0;
    }
  }

  // Determine whether this matches Status(init_from_tag, obj).
  // InitFromTag is a populated Python Enum and cannot be subclassed, so an
  // exact type-pointer check avoids generic PyObject_IsInstance overhead.
  bool is_init_from_tag = false;
  if (nargs >= 1 && reinterpret_cast<PyObject*>(Py_TYPE(PyTuple_GetItem(
                        args, 0))) == state->init_from_tag_type) {
    is_init_from_tag = true;
  } else if (nargs == 0 && kwargs != nullptr &&
             PyDict_GetItem(kwargs, state->kw_init_from_tag) != nullptr) {
    is_init_from_tag = true;
  }

  // Overload 2: Status(init_from_tag, obj)
  if (is_init_from_tag) {
    static char* tag_keywords[] = {const_cast<char*>("init_from_tag"),
                                   const_cast<char*>("obj"), nullptr};
    PyObject* tag_obj = nullptr;
    PyObject* obj = nullptr;
    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "OO:Status", tag_keywords,
                                     &tag_obj, &obj)) {
      return -1;
    }
    if (tag_obj == state->init_from_tag_capsule ||
        tag_obj == state->init_from_tag_capsule_direct_only) {
      const CapsuleLookupMode lookup_mode =
          tag_obj == state->init_from_tag_capsule
              ? CapsuleLookupMode::kAllowAsCapsuleMethod
              : CapsuleLookupMode::kDirectOnly;
      absl::Status copied;
      std::string err;
      if (!CopyStatusFrom(state, obj, lookup_mode, &copied, &err)) {
        PyErr_SetString(PyExc_ValueError, err.c_str());
        return -1;
      }
      AssignStatus(self, data, std::move(copied));
      return 0;
    }
    if (tag_obj == state->init_from_tag_serialized) {
      absl::Status deserialized;
      if (!InitFromSerialized(state, obj, &deserialized)) {
        return -1;
      }
      AssignStatus(self, data, std::move(deserialized));
      return 0;
    }
    PyErr_SetString(PyExc_TypeError,
                    "init_from_tag must be an InitFromTag member.");
    return -1;
  }

  // Overload 3 (Google3 hook): Status(status_proto) or
  // Status(code: int, msg, space=None, message_set=None).

  // Overload 4: Status(code: StatusCode, msg)
  PyObject* code_obj = nullptr;
  PyObject* msg_obj = nullptr;
  if (kwargs == nullptr && nargs == 2) {
    code_obj = PyTuple_GetItem(args, 0);
    msg_obj = PyTuple_GetItem(args, 1);
  } else if (nargs == 0 && nkwargs == 2) {
    code_obj = PyDict_GetItem(kwargs, state->kw_code);
    msg_obj = PyDict_GetItem(kwargs, state->kw_msg);
  }
  if (code_obj == nullptr || msg_obj == nullptr) {
    static char* code_msg_keywords[] = {const_cast<char*>("code"),
                                        const_cast<char*>("msg"), nullptr};
    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "OO:Status",
                                     code_msg_keywords, &code_obj, &msg_obj)) {
      return -1;
    }
  }
  absl::StatusCode code;
  const int code_res = StatusCodeFromPyObject(state, code_obj, &code);
  if (code_res < 0) {
    return -1;
  }
  if (code_res == 0) {
    PyErr_SetString(
        PyExc_TypeError,
        "Status.__init__(): incompatible constructor arguments; expected "
        "Status(), Status(code: StatusCode, msg: str | bytes), or "
        "Status(init_from_tag: InitFromTag, obj: object).");
    return -1;
  }
  absl::string_view msg;
  if (!PyArgToStringView(msg_obj, &msg, "msg")) {
    return -1;
  }
  AssignStatus(self, data, absl::Status(code, msg));
  return 0;
}

int StatusTraverse(PyObject* self, visitproc visit, void* arg) {
  Py_VISIT(Py_TYPE(self));
  if (StatusObjectData* data = GetStatusDataNoErr(self); data != nullptr) {
    Py_VISIT(data->keep_alive);
  }
  return 0;
}

int StatusClear(PyObject* self) {
  if (StatusObjectData* data = GetStatusDataNoErr(self); data != nullptr) {
    if (data->keep_alive != nullptr) {
      // Materialize an owned copy before dropping keep_alive so a borrowed
      // pointer can never dangle if a finalizer touches self during GC.
      if (data->ownership == StatusOwnership::kBorrowedMutable ||
          data->ownership == StatusOwnership::kBorrowedConst) {
        absl::Status snapshot = SnapshotStatus(self, data);
        new (&data->storage.owned) absl::Status(std::move(snapshot));
        data->ownership = StatusOwnership::kOwned;
        data->initialized = true;
      }
      Py_CLEAR(data->keep_alive);
    }
  }
  return 0;
}

void StatusDealloc(PyObject* self) {
  PyObject_GC_UnTrack(self);
  if (StatusObjectData* data = GetStatusDataNoErr(self); data != nullptr) {
    DestroyOwnedStatus(data);
    Py_CLEAR(data->keep_alive);
  }
  PyTypeObject* tp = Py_TYPE(self);
  StatusModuleState* state = GetActiveModuleState();
  freefunc free_fn =
      (state != nullptr && tp == state->status_type &&
       state->status_free != nullptr)
          ? state->status_free
          : reinterpret_cast<freefunc>(PyType_GetSlot(tp, Py_tp_free));
  free_fn(self);
  Py_DECREF(tp);
}

PyObject* StatusStr(PyObject* self) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  StatusReadView status(self, data);
  return DecodeUtf8Replace(status->ToString());
}

PyObject* StatusRichCompare(PyObject* self, PyObject* other, int op) {
  if (op != Py_EQ && op != Py_NE) {
    return Py_NewRef(Py_NotImplemented);
  }
  StatusModuleState* state = nullptr;
  StatusObjectData* lhs_data = GetValidatedStatusData(self, &state);
  if (lhs_data == nullptr) {
    return nullptr;
  }

  bool equal = false;
  if (PyObject_TypeCheck(other, state->status_type) != 0) {
    StatusObjectData* rhs_data = GetStatusData(other, state->status_type);
    equal = NativeStatusesEqual(self, lhs_data, other, rhs_data);
  } else {
    // Resolve foreign objects (such as SWIG pywrap_task.Status) outside self's
    // critical section so arbitrary Python code never runs while locked.
    ExtractedStatusCapsule rhs = ExtractStatusPtrFromCapsule(
        other, CapsuleLookupMode::kAllowAsCapsuleMethod);
    if (!rhs) {
      return Py_NewRef(Py_NotImplemented);
    }
    equal = ReadStatus(self, lhs_data,
                       [rhs_ptr = rhs.ptr](const absl::Status& lhs) {
                         return lhs == *rhs_ptr;
                       });
  }

  return PyBool_FromLong(op == Py_EQ ? equal : !equal);
}

Py_hash_t StatusHash(PyObject* self) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return -1;
  }
  // Payload is ignored intentionally to minimize runtime, matching
  // register_status_bindings.cc.
  const std::size_t combined =
      ReadStatus(self, data, [](const absl::Status& status) {
        return CombineHashes(std::hash<int>{}(status.raw_code()),
                             std::hash<std::string_view>{}(status.message()));
      });
  Py_hash_t result = static_cast<Py_hash_t>(combined);
  if (result == -1) {
    result = -2;
  }
  return result;
}

PyObject* StatusOk(PyObject* self, PyObject* /*unused*/) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  return PyBool_FromLong(ReadStatus(
      self, data, [](const absl::Status& status) { return status.ok(); }));
}

PyObject* StatusCodeMethod(PyObject* self, PyObject* /*unused*/) {
  StatusModuleState* state = nullptr;
  StatusObjectData* data = GetValidatedStatusData(self, &state);
  if (data == nullptr) {
    return nullptr;
  }
  return StatusCodeToPyObject(
      state, ReadStatus(self, data, [](const absl::Status& status) {
        return status.code();
      }));
}

PyObject* StatusCodeInt(PyObject* self, PyObject* /*unused*/) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  return PyLong_FromLong(ReadStatus(self, data, [](const absl::Status& status) {
    return static_cast<int>(status.code());
  }));
}

PyObject* StatusRawCode(PyObject* self, PyObject* /*unused*/) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  return PyLong_FromLong(ReadStatus(self, data, [](const absl::Status& status) {
    return status.raw_code();
  }));
}

PyObject* StatusMessage(PyObject* self, PyObject* /*unused*/) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  StatusReadView status(self, data);
  return DecodeUtf8Replace(status->message());
}

PyObject* StatusMessageBytes(PyObject* self, PyObject* /*unused*/) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  StatusReadView status(self, data);
  absl::string_view msg = status->message();
  return PyBytes_FromStringAndSize(msg.data(),
                                   static_cast<Py_ssize_t>(msg.size()));
}

PyObject* StatusUpdate(PyObject* self, PyObject* const* args, Py_ssize_t nargs,
                       PyObject* kwnames) {
  PyObject* other_obj = nullptr;
  if (!ParseFastcallSingleArg(args, nargs, kwnames, "update", "other",
                              &other_obj)) {
    return nullptr;
  }
  StatusModuleState* state = nullptr;
  StatusObjectData* self_data = GetValidatedStatusData(self, &state);
  if (self_data == nullptr) {
    return nullptr;
  }
  if (!self_data->CanMutate()) {
    PyErr_SetString(PyExc_TypeError, "Cannot mutate immutable Status.");
    return nullptr;
  }

  absl::Status other_snapshot;
  if (other_obj == self) {
    Py_RETURN_NONE;
  }
  if (other_obj != Py_None &&
      !CopyStatusFrom(state, other_obj,
                      CapsuleLookupMode::kAllowAsCapsuleMethod,
                      &other_snapshot)) {
    PyErr_SetString(PyExc_TypeError, "other must be a Status.");
    return nullptr;
  }
  WriteStatus(self, self_data, [&other_snapshot](absl::Status* mut) {
    mut->Update(std::move(other_snapshot));
  });
  Py_RETURN_NONE;
}

PyObject* StatusToString(PyObject* self, PyObject* const* args,
                         Py_ssize_t nargs, PyObject* kwnames) {
  PyObject* with_source_location_obj = nullptr;
  if (!ParseFastcallOptionalArg(
          args, nargs, kwnames, "to_string", "with_source_location",
          ArgPassing::kKeywordOnly, &with_source_location_obj)) {
    return nullptr;
  }
  int with_source_location = 0;
  if (with_source_location_obj != nullptr) {
    with_source_location = PyObject_IsTrue(with_source_location_obj);
    if (with_source_location < 0) {
      return nullptr;
    }
  }
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  const std::string text = ReadStatus(
      self, data, [with_source_location](const absl::Status& status) {
        if (with_source_location) {
        }
        return status.ToString();
      });
  return DecodeUtf8Replace(text);
}

PyObject* StatusNotOkStr(PyObject* self, PyObject* /*unused*/) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  StatusReadView status(self, data);
  return FormatStatusNotOkPyStr(*status);
}

PyObject* StatusOkStatus(PyObject* /*unused*/, PyObject* /*unused*/) {
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  return Py_NewRef(state->ok_status_singleton);
}

PyObject* StatusIgnoreError(PyObject* /*self*/, PyObject* /*unused*/) {
  Py_RETURN_NONE;
}

PyObject* StatusSetPayload(PyObject* self, PyObject* const* args,
                           Py_ssize_t nargs, PyObject* kwnames) {
  PyObject* type_url_obj = nullptr;
  PyObject* payload_obj = nullptr;
  if (!ParseFastcallTwoArgs(args, nargs, kwnames, "SetPayload", "type_url",
                            "payload", &type_url_obj, &payload_obj)) {
    return nullptr;
  }
  absl::string_view type_url;
  absl::string_view payload;
  if (!PyArgToStringView(type_url_obj, &type_url, "type_url") ||
      !PyArgToStringView(payload_obj, &payload, "payload")) {
    return nullptr;
  }

  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  if (!data->CanMutate()) {
    PyErr_SetString(PyExc_TypeError, "Cannot mutate immutable Status.");
    return nullptr;
  }

  absl::Cord payload_cord(payload);
  WriteStatus(self, data, [type_url, &payload_cord](absl::Status* mut) {
    mut->SetPayload(type_url, std::move(payload_cord));
  });
  Py_RETURN_NONE;
}

PyObject* StatusErasePayload(PyObject* self, PyObject* const* args,
                             Py_ssize_t nargs, PyObject* kwnames) {
  absl::string_view type_url;
  if (!ParseFastcallSingleStringViewArg(args, nargs, kwnames, "ErasePayload",
                                        "type_url", &type_url)) {
    return nullptr;
  }

  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  if (!data->CanMutate()) {
    PyErr_SetString(PyExc_TypeError, "Cannot mutate immutable Status.");
    return nullptr;
  }

  return PyBool_FromLong(WriteStatus(self, data, [type_url](absl::Status* mut) {
    return mut->ErasePayload(type_url);
  }));
}

PyRef PyBytesFromCord(const absl::Cord& cord) {
  if (std::optional<absl::string_view> flat = cord.TryFlat();
      flat.has_value()) {
    return PyRef::Steal(PyBytes_FromStringAndSize(
        flat->data(), static_cast<Py_ssize_t>(flat->size())));
  }
  PyRef bytes = PyRef::Steal(
      PyBytes_FromStringAndSize(nullptr, static_cast<Py_ssize_t>(cord.size())));
  if (!bytes) {
    return {};
  }
  char* dst = nullptr;
  Py_ssize_t size = 0;
  if (PyBytes_AsStringAndSize(bytes.get(), &dst, &size) < 0) {
    return {};
  }
  // absl::Cord::CopyToArray is not available in OSS Abseil.
  for (absl::string_view chunk : cord.Chunks()) {
    if (!chunk.empty()) {
      std::memcpy(dst, chunk.data(), chunk.size());
      dst += chunk.size();
    }
  }
  return bytes;
}

absl::string_view BytesAsStringView(PyObject* bytes_obj) {
  char* data = nullptr;
  Py_ssize_t size = 0;
  PyBytes_AsStringAndSize(bytes_obj, &data, &size);
  return absl::string_view(data, static_cast<std::size_t>(size));
}

struct PayloadEntry {
  PyRef key;
  PyRef value;
  absl::string_view key_view;
  absl::string_view value_view;
};

PyObject* BuildAllPayloadsTuple(const absl::Status& status) {
  absl::InlinedVector<PayloadEntry, 8> entries;
  bool ok = true;
  status.ForEachPayload(
      [&entries, &ok](absl::string_view key, const absl::Cord& value) {
        if (!ok) {
          return;
        }
        PyRef key_bytes = PyRef::Steal(PyBytes_FromStringAndSize(
            key.data(), static_cast<Py_ssize_t>(key.size())));
        PyRef val_bytes = PyBytesFromCord(value);
        if (!key_bytes || !val_bytes) {
          ok = false;
          return;
        }
        absl::string_view key_view = BytesAsStringView(key_bytes.get());
        absl::string_view val_view = BytesAsStringView(val_bytes.get());
        entries.push_back(
            {std::move(key_bytes), std::move(val_bytes), key_view, val_view});
      });
  if (!ok) {
    return nullptr;
  }
  if (entries.empty()) {
    return PyTuple_New(0);
  }
  if (entries.size() > 1) {
    // Sort deterministically in C++ so order matches Python bytes tuple
    // sorting.
    absl::c_sort(entries, [](const PayloadEntry& lhs, const PayloadEntry& rhs) {
      if (lhs.key_view != rhs.key_view) {
        return lhs.key_view < rhs.key_view;
      }
      return lhs.value_view < rhs.value_view;
    });
  }

  PyRef result =
      PyRef::Steal(PyTuple_New(static_cast<Py_ssize_t>(entries.size())));
  if (!result) {
    return nullptr;
  }
  for (std::size_t i = 0; i < entries.size(); ++i) {
    PyRef pair_tuple = PyRef::Steal(PyTuple_New(2));
    if (!pair_tuple) {
      return nullptr;
    }
    PyTuple_SetItem(pair_tuple.get(), 0, entries[i].key.release());
    PyTuple_SetItem(pair_tuple.get(), 1, entries[i].value.release());
    PyTuple_SetItem(result.get(), static_cast<Py_ssize_t>(i),
                    pair_tuple.release());
  }
  return result.release();
}

PyObject* StatusAllPayloads(PyObject* self, PyObject* /*unused*/) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  StatusReadView status(self, data);
  return BuildAllPayloadsTuple(*status);
}

PyObject* StatusReduceEx(PyObject* self, PyObject* const* args,
                         Py_ssize_t nargs, PyObject* kwnames) {
  if (!ValidateReduceExProtocol(args, nargs, kwnames)) {
    return nullptr;
  }
  StatusModuleState* state = nullptr;
  StatusObjectData* data = GetValidatedStatusData(self, &state);
  if (data == nullptr) {
    return nullptr;
  }
  StatusReadView status(self, data);
  PyRef code_obj = PyRef::Steal(StatusCodeToPyObject(state, status->code()));
  absl::string_view msg = status->message();
  PyRef msg_bytes = PyRef::Steal(PyBytes_FromStringAndSize(
      msg.data(), static_cast<Py_ssize_t>(msg.size())));
  PyRef payloads = PyRef::Steal(BuildAllPayloadsTuple(*status));
  if (!code_obj || !msg_bytes || !payloads) {
    return nullptr;
  }

  PyRef state_tuple = PyRef::Steal(PyTuple_New(3));
  if (!state_tuple) {
    return nullptr;
  }
  PyTuple_SetItem(state_tuple.get(), 0, code_obj.release());
  PyTuple_SetItem(state_tuple.get(), 1, msg_bytes.release());
  PyTuple_SetItem(state_tuple.get(), 2, payloads.release());

  PyRef init_args = PyRef::Steal(PyTuple_New(2));
  if (!init_args) {
    return nullptr;
  }
  PyTuple_SetItem(init_args.get(), 0,
                  Py_NewRef(state->init_from_tag_serialized));
  PyTuple_SetItem(init_args.get(), 1, state_tuple.release());

  PyRef result = PyRef::Steal(PyTuple_New(2));
  if (!result) {
    return nullptr;
  }
  PyTuple_SetItem(result.get(), 0,
                  Py_NewRef(reinterpret_cast<PyObject*>(Py_TYPE(self))));
  PyTuple_SetItem(result.get(), 1, init_args.release());
  return result.release();
}

void DecrefStatusCapsuleContext(PyObject* capsule) {
  PyObject* owner = static_cast<PyObject*>(PyCapsule_GetContext(capsule));
  Py_XDECREF(owner);
}

PyObject* StatusAsAbslStatus(PyObject* self, PyObject* /*unused*/) {
  StatusObjectData* data = GetValidatedStatusData(self);
  if (data == nullptr) {
    return nullptr;
  }
  PyObject* cap = PyCapsule_New(GetRawStatusPtrForExport(self, data),
                                kStatusCapsuleName, DecrefStatusCapsuleContext);
  if (cap == nullptr) {
    return nullptr;
  }
  // Keep self alive for the lifetime of the capsule so expressions like
  // Status(InitFromTag.capsule, get_status().as_absl_Status()) never dangle.
  if (PyCapsule_SetContext(cap, Py_NewRef(self)) < 0) {
    Py_DECREF(self);
    Py_DECREF(cap);
    return nullptr;
  }
  return cap;
}

PyMethodDef kStatusMethods[] = {
    {"ok", StatusOk, METH_NOARGS, "Returns True if status is OK."},
    {"code", StatusCodeMethod, METH_NOARGS,
     "Returns the canonical StatusCode."},
    {"code_int", StatusCodeInt, METH_NOARGS,
     "Returns the canonical StatusCode as an int."},
    {"raw_code", StatusRawCode, METH_NOARGS,
     "Returns the raw status code int."},
    {"message", StatusMessage, METH_NOARGS,
     "Returns the UTF-8 decoded status message."},
    {"message_bytes", StatusMessageBytes, METH_NOARGS,
     "Returns the raw status message bytes."},
    {"update", reinterpret_cast<PyCFunction>(StatusUpdate),
     METH_FASTCALL | METH_KEYWORDS, "Updates this status with other."},
    {"to_string", reinterpret_cast<PyCFunction>(StatusToString),
     METH_FASTCALL | METH_KEYWORDS, "Formats status as a string."},
    {"status_not_ok_str", StatusNotOkStr, METH_NOARGS,
     "Formats status for StatusNotOk.__str__."},
    {"OkStatus", StatusOkStatus, METH_NOARGS | METH_STATIC,
     "Returns the process-wide OK Status singleton."},
    {"IgnoreError", StatusIgnoreError, METH_NOARGS, "No-op error suppressor."},
    {"SetPayload", reinterpret_cast<PyCFunction>(StatusSetPayload),
     METH_FASTCALL | METH_KEYWORDS, "Attaches a payload to a non-OK status."},
    {"ErasePayload", reinterpret_cast<PyCFunction>(StatusErasePayload),
     METH_FASTCALL | METH_KEYWORDS, "Erases a payload by type_url."},
    {"AllPayloads", StatusAllPayloads, METH_NOARGS,
     "Returns a deterministically sorted tuple of (type_url, payload) bytes."},
    {"__reduce_ex__", reinterpret_cast<PyCFunction>(StatusReduceEx),
     METH_FASTCALL | METH_KEYWORDS, "Pickling support."},
    {"as_absl_Status", StatusAsAbslStatus, METH_NOARGS,
     "Returns a non-owning PyCapsule('::absl::Status') pointer."},
    {nullptr, nullptr, 0, nullptr},
};

}  // namespace

bool HasSourceLocationTrace(const absl::Status& status) {
  (void)status;
  return false;
}

std::string FormatSourceLocationTrace(const absl::Status& status) {
  return {};
}

PyObject* FormatStatusNotOkPyStr(const absl::Status& status) {
  const int code_int = static_cast<int>(status.code());
  const bool canonical = code_int >= 0 && code_int < kNumCanonicalStatusCodes;
  if (canonical && !HasSourceLocationTrace(status)) {
    return DecodeUtf8Pair(status.message(),
                          kStatusCodeBracketSuffixes[code_int].view());
  }
  std::string output =
      canonical ? absl::StrCat(status.message(),
                               kStatusCodeBracketSuffixes[code_int].view())
                : absl::StrCat(status.message(), " [", code_int, "]");
  return DecodeUtf8Replace(output);
}

PyObject* AllocateStatusObject(StatusModuleState* state,
                               PyTypeObject* subtype) {
  allocfunc alloc =
      (state != nullptr && subtype == state->status_type &&
       state->status_alloc != nullptr)
          ? state->status_alloc
          : reinterpret_cast<allocfunc>(PyType_GetSlot(subtype, Py_tp_alloc));
  if (alloc == nullptr) {
    PyErr_SetString(PyExc_SystemError, "Status subtype missing tp_alloc.");
    return nullptr;
  }
  return alloc(subtype, 0);
}

PyObject* NewStatusOfType(StatusModuleState* state, PyTypeObject* subtype,
                          absl::Status status) {
  PyObject* obj = AllocateStatusObject(state, subtype);
  if (obj == nullptr) {
    return nullptr;
  }
  StatusObjectData* data = GetStatusData(obj, state->status_type);
  data->ownership = StatusOwnership::kOwned;
  data->keep_alive = nullptr;
  new (&data->storage.owned) absl::Status(std::move(status));
  data->InitCommon();
  return obj;
}

PyObject* NewStatus(StatusModuleState* state, absl::Status status) {
  return NewStatusOfType(state, state->status_type, std::move(status));
}

PyObject* NewStatusFromRef(StatusModuleState* state, absl::Status& status,
                           PyObject* keep_alive) {
  PyObject* obj = AllocateStatusObject(state, state->status_type);
  if (obj == nullptr) {
    return nullptr;
  }
  StatusObjectData* data = GetStatusData(obj, state->status_type);
  data->ownership = StatusOwnership::kBorrowedMutable;
  data->storage.borrowed_mut = &status;
  data->keep_alive = Py_XNewRef(keep_alive);
  data->InitCommon();
  return obj;
}

PyObject* NewStatusFromConstRef(StatusModuleState* state,
                                const absl::Status& status,
                                PyObject* keep_alive) {
  PyObject* obj = AllocateStatusObject(state, state->status_type);
  if (obj == nullptr) {
    return nullptr;
  }
  StatusObjectData* data = GetStatusData(obj, state->status_type);
  data->ownership = StatusOwnership::kBorrowedConst;
  data->storage.borrowed_const = &status;
  data->keep_alive = Py_XNewRef(keep_alive);
  data->InitCommon();
  return obj;
}

PyMethodDef* BuildStatusMethodsTable() {
  static absl::NoDestructor<std::vector<PyMethodDef>> merged([] {
    std::vector<PyMethodDef> methods;
    for (const PyMethodDef* m = kStatusMethods; m->ml_name != nullptr; ++m) {
      methods.push_back(*m);
    }
    methods.push_back({nullptr, nullptr, 0, nullptr});
    return methods;
  }());
  return merged->data();
}

PyTypeObject* CreateStatusType(PyObject* module) {
  const std::string full_name = QualifiedTypeName(module, "Status");
  if (full_name.empty()) {
    return nullptr;
  }
  PyType_Slot slots[] = {
      {Py_tp_doc, const_cast<char*>("Native Python wrapper for absl::Status.")},
      {Py_tp_new, reinterpret_cast<void*>(StatusNew)},
      {Py_tp_init, reinterpret_cast<void*>(StatusInit)},
      {Py_tp_dealloc, reinterpret_cast<void*>(StatusDealloc)},
      {Py_tp_traverse, reinterpret_cast<void*>(StatusTraverse)},
      {Py_tp_clear, reinterpret_cast<void*>(StatusClear)},
      {Py_tp_str, reinterpret_cast<void*>(StatusStr)},
      {Py_tp_richcompare, reinterpret_cast<void*>(StatusRichCompare)},
      {Py_tp_hash, reinterpret_cast<void*>(StatusHash)},
      {Py_tp_methods, BuildStatusMethodsTable()},
#if defined(Py_tp_vectorcall) && \
    (!defined(Py_LIMITED_API) || Py_LIMITED_API + 0 >= 0x030E0000)
      {Py_tp_vectorcall, reinterpret_cast<void*>(StatusVectorcall)},
#endif
      {0, nullptr},
  };
  PyType_Spec spec = {
      /*name=*/full_name.c_str(),
#if PY_VERSION_HEX >= 0x030C0000
      /*basicsize=*/-static_cast<int>(sizeof(StatusObjectData)),
#else
      /*basicsize=*/static_cast<int>(sizeof(StatusPyObject)),
#endif
      /*itemsize=*/0,
      /*flags=*/Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE | Py_TPFLAGS_HAVE_GC,
      /*slots=*/slots,
  };
  PyObject* type_obj = PyType_FromModuleAndSpec(module, &spec, nullptr);
  if (type_obj == nullptr) {
    return nullptr;
  }
#if !defined(Py_LIMITED_API) && \
    (!defined(Py_tp_vectorcall) || PY_VERSION_HEX < 0x030E0000)
  reinterpret_cast<PyTypeObject*>(type_obj)->tp_vectorcall = StatusVectorcall;
#endif
  return reinterpret_cast<PyTypeObject*>(type_obj);
}

}  // namespace pybind11_abseil::native_status
