#ifndef PYBIND11_ABSEIL_NATIVE_STATUS_INTERNAL_H_
#define PYBIND11_ABSEIL_NATIVE_STATUS_INTERNAL_H_

#include <pybind11_abseil/native_status/python_h.h>  // IWYU pragma: export

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#if defined(Py_GIL_DISABLED)
#include <new>
#endif
#include <string>
#if defined(Py_GIL_DISABLED)
#include <type_traits>
#endif
#include <utility>

#include "absl/status/status.h"
#include "absl/strings/string_view.h"

namespace pybind11_abseil::native_status {

inline constexpr int kNumCanonicalStatusCodes = 17;

// Capsule name used for non-owning absl::Status* PyCapsules.
inline constexpr char kStatusCapsuleName[] = "::absl::Status";

// Names of the canonical absl::StatusCode values, indexed by code value.
inline constexpr std::array<const char*, kNumCanonicalStatusCodes>
    kCanonicalStatusCodeNames = {
        "OK",
        "CANCELLED",
        "UNKNOWN",
        "INVALID_ARGUMENT",
        "DEADLINE_EXCEEDED",
        "NOT_FOUND",
        "ALREADY_EXISTS",
        "PERMISSION_DENIED",
        "RESOURCE_EXHAUSTED",
        "FAILED_PRECONDITION",
        "ABORTED",
        "OUT_OF_RANGE",
        "UNIMPLEMENTED",
        "INTERNAL",
        "UNAVAILABLE",
        "DATA_LOSS",
        "UNAUTHENTICATED",
};

// Null-terminated compile-time string buffer sized for derived status code
// names (longest canonical code is "FAILED_PRECONDITION", 19 chars).
struct FixedStatusString {
  static constexpr std::size_t kCapacity = 32;
  std::array<char, kCapacity> buf{};
  std::size_t len = 0;

  constexpr const char* c_str() const noexcept { return buf.data(); }
  constexpr absl::string_view view() const noexcept {
    return absl::string_view(buf.data(), len);
  }
};

namespace detail {

constexpr FixedStatusString MakeBracketSuffix(absl::string_view code_name) {
  FixedStatusString out;
  out.buf[out.len++] = ' ';
  out.buf[out.len++] = '[';
  for (char c : code_name) {
    out.buf[out.len++] = c;
  }
  out.buf[out.len++] = ']';
  return out;
}

constexpr FixedStatusString MakeErrorFactoryName(absl::string_view code_name) {
  FixedStatusString out;
  for (char c : code_name) {
    out.buf[out.len++] =
        (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
  }
  for (char c : absl::string_view("_error")) {
    out.buf[out.len++] = c;
  }
  return out;
}

template <FixedStatusString (*Fn)(absl::string_view)>
constexpr std::array<FixedStatusString, kNumCanonicalStatusCodes>
BuildCanonicalCodeStrings() {
  std::array<FixedStatusString, kNumCanonicalStatusCodes> table{};
  for (int i = 0; i < kNumCanonicalStatusCodes; ++i) {
    table[i] = Fn(kCanonicalStatusCodeNames[i]);
  }
  return table;
}

}  // namespace detail

// Compile-time " [<CODE>]" suffixes (e.g. " [NOT_FOUND]") indexed by
// absl::StatusCode value.
inline constexpr auto kStatusCodeBracketSuffixes =
    detail::BuildCanonicalCodeStrings<detail::MakeBracketSuffix>();

// Compile-time "<code_lower>_error" factory names (e.g. "not_found_error")
// indexed by absl::StatusCode value.
inline constexpr auto kErrorFactoryNames =
    detail::BuildCanonicalCodeStrings<detail::MakeErrorFactoryName>();

// Move-only RAII wrapper for an owned PyObject* reference.
class PyRef {
 public:
  static PyRef Steal(PyObject* ptr) noexcept { return PyRef(ptr); }

  static PyRef NewRef(PyObject* ptr) noexcept {
    Py_XINCREF(ptr);
    return PyRef(ptr);
  }

  PyRef() = default;
  PyRef(const PyRef&) = delete;
  PyRef& operator=(const PyRef&) = delete;

  PyRef(PyRef&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}
  PyRef& operator=(PyRef&& other) noexcept {
    if (this != &other) {
      Py_XDECREF(ptr_);
      ptr_ = std::exchange(other.ptr_, nullptr);
    }
    return *this;
  }

  ~PyRef() { Py_XDECREF(ptr_); }

  PyObject* get() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return ptr_ != nullptr; }

  PyObject* release() noexcept { return std::exchange(ptr_, nullptr); }

  void reset(PyObject* ptr = nullptr) noexcept {
    Py_XDECREF(ptr_);
    ptr_ = ptr;
  }

 private:
  explicit PyRef(PyObject* ptr) noexcept : ptr_(ptr) {}
  PyObject* ptr_ = nullptr;
};

// Ownership model for a native Python Status object's underlying absl::Status.
enum class StatusOwnership : uint8_t {
  kOwned = 0,
  kBorrowedMutable = 1,
  kBorrowedConst = 2,
  kOkSingleton = 3,
};

// Per-instance payload stored in every native Status Python object.
struct StatusObjectData {
  union StatusStorage {
    StatusStorage() {}
    ~StatusStorage() {}
    absl::Status owned;
    absl::Status* borrowed_mut;
    const absl::Status* borrowed_const;
  };

  StatusOwnership ownership;
  bool initialized;
#if defined(Py_GIL_DISABLED)
  mutable std::atomic<uint8_t> deferred_refcount_enabled;
#endif
  PyObject* keep_alive;  // Owned reference kept alive for reference_internal.
  StatusStorage storage;
#if defined(Py_GIL_DISABLED)
  // Copy-on-first-mutation storage for kOwned instances under free-threading.
  // While null, storage.owned is immutable after construction and may be read
  // lock-free from any thread without synchronization. On the first mutation or
  // external mutable pointer export, a copy is allocated under the object's
  // PyCriticalSection and published here; all subsequent reads and writes
  // synchronize on PyCriticalSection and operate on *mutated_status.
  std::atomic<absl::Status*> mutated_status;
#endif

  // Lazily enables CPython deferred refcounting the first time an owned,
  // keep_alive-free Status object is accessed from a thread other than its
  // creator. Single-threaded Status objects remain immediately freed on drop;
  // cross-thread shared Status objects avoid shared-refcount CAS storms in
  // Python bytecode frames.
  void MaybeEnableDeferredRefcount(PyObject* self) const noexcept {
#if defined(Py_GIL_DISABLED) && !defined(Py_LIMITED_API) && \
    PY_VERSION_HEX >= 0x030E0000
    if (ownership == StatusOwnership::kOwned && keep_alive == nullptr &&
        !_Py_IsOwnedByCurrentThread(self) &&
        deferred_refcount_enabled.load(std::memory_order_relaxed) == 0) {
      if (deferred_refcount_enabled.exchange(1, std::memory_order_relaxed) ==
          0) {
        PyUnstable_Object_EnableDeferredRefcount(self);
      }
    }
#else
    (void)self;
#endif
  }

  // Returns a pointer to an immutable absl::Status that can be read without
  // holding PyCriticalSection, or nullptr if PyCriticalSection is required.
  // Always returns non-null on GIL builds.
  const absl::Status* TryGetImmutablePtr(PyObject* self) const noexcept {
    switch (ownership) {
      case StatusOwnership::kOwned:
#if defined(Py_GIL_DISABLED)
        MaybeEnableDeferredRefcount(self);
        if (mutated_status.load(std::memory_order_acquire) == nullptr) {
          return &storage.owned;
        }
        return nullptr;
#else
        (void)self;
        return &storage.owned;
#endif
      case StatusOwnership::kOkSingleton:
      case StatusOwnership::kBorrowedConst:
        return storage.borrowed_const;
      case StatusOwnership::kBorrowedMutable:
#if defined(Py_GIL_DISABLED)
        return nullptr;
#else
        return storage.borrowed_mut;
#endif
    }
    return nullptr;
  }

  // Returns the active const absl::Status* when holding PyCriticalSection (or
  // the GIL).
  const absl::Status* ConstPtrLocked() const noexcept {
    switch (ownership) {
      case StatusOwnership::kOwned:
#if defined(Py_GIL_DISABLED)
        if (absl::Status* mut = mutated_status.load(std::memory_order_relaxed);
            mut != nullptr) {
          return mut;
        }
#endif
        return &storage.owned;
      case StatusOwnership::kBorrowedMutable:
        return storage.borrowed_mut;
      case StatusOwnership::kBorrowedConst:
      case StatusOwnership::kOkSingleton:
        return storage.borrowed_const;
    }
    return nullptr;
  }

  // Returns the latest const absl::Status* without locking (for raw C++ pointer
  // APIs where the caller guarantees no concurrent mutation).
  const absl::Status* ConstPtr() const noexcept {
    switch (ownership) {
      case StatusOwnership::kOwned:
#if defined(Py_GIL_DISABLED)
        if (absl::Status* mut = mutated_status.load(std::memory_order_acquire);
            mut != nullptr) {
          return mut;
        }
#endif
        return &storage.owned;
      case StatusOwnership::kBorrowedMutable:
        return storage.borrowed_mut;
      case StatusOwnership::kBorrowedConst:
      case StatusOwnership::kOkSingleton:
        return storage.borrowed_const;
    }
    return nullptr;
  }

  // Initializes free-threaded atomic fields and marks the payload initialized.
  // Callers must populate ownership, keep_alive, and storage first.
  void InitCommon() noexcept {
#if defined(Py_GIL_DISABLED)
    new (&deferred_refcount_enabled) std::atomic<uint8_t>(0);
    new (&mutated_status) std::atomic<absl::Status*>(nullptr);
#endif
    initialized = true;
  }

  bool CanMutate() const noexcept {
    return ownership == StatusOwnership::kOwned ||
           ownership == StatusOwnership::kBorrowedMutable;
  }

  // Returns a mutable absl::Status* when holding PyCriticalSection (or the
  // GIL), lazily copying storage.owned into mutated_status on first mutation
  // under Py_GIL_DISABLED so concurrent lock-free readers of storage.owned
  // never observe a data race.
  absl::Status* EnsureMutablePtrLocked() noexcept {
    switch (ownership) {
      case StatusOwnership::kOwned: {
#if defined(Py_GIL_DISABLED)
        absl::Status* mut = mutated_status.load(std::memory_order_relaxed);
        if (mut == nullptr) {
          mut = new absl::Status(storage.owned);
          mutated_status.store(mut, std::memory_order_release);
        }
        return mut;
#else
        return &storage.owned;
#endif
      }
      case StatusOwnership::kBorrowedMutable:
        return storage.borrowed_mut;
      case StatusOwnership::kBorrowedConst:
      case StatusOwnership::kOkSingleton:
        return nullptr;
    }
    return nullptr;
  }
};

// Verify that CPython's PyObject_GetTypeData alignment (at least pointer
// alignment) is sufficient for StatusObjectData.
static_assert(alignof(StatusObjectData) <= alignof(void*),
              "StatusObjectData alignment exceeds pointer alignment.");

// Per-module GC-tracked state stored via PyModuleDef::m_size.
struct StatusModuleState {
  PyTypeObject* status_type;
  allocfunc status_alloc;
  freefunc status_free;
  PyTypeObject* status_not_ok_type;
  PyObject* status_code_type;
  PyObject* init_from_tag_type;
  PyObject* status_code_members[kNumCanonicalStatusCodes];
  PyObject* init_from_tag_capsule;
  PyObject* init_from_tag_capsule_direct_only;
  PyObject* init_from_tag_serialized;
  PyObject* ok_status_singleton;
  PyObject* as_absl_status_str;
  PyObject* status_attr_str;
  PyObject* kw_code;
  PyObject* kw_msg;
  PyObject* kw_init_from_tag;
  PyObject* kw_status_proto;
  std::atomic<PyObject*> active_status_not_ok_type;
  PyModuleDef* module_def;
};

// Calls fn(ref) on every owned object reference in state (as an lvalue of
// PyObject* or PyTypeObject*), stopping at and returning the first non-zero
// result. active_status_not_ok_type is atomic and handled by callers.
template <typename F>
int ForEachOwnedRef(StatusModuleState* state, F&& fn) {
  if (const int rc = fn(state->status_type); rc != 0) {
    return rc;
  }
  if (const int rc = fn(state->status_not_ok_type); rc != 0) {
    return rc;
  }
  PyObject** const refs[] = {
      &state->status_code_type,
      &state->init_from_tag_type,
      &state->init_from_tag_capsule,
      &state->init_from_tag_capsule_direct_only,
      &state->init_from_tag_serialized,
      &state->ok_status_singleton,
      &state->as_absl_status_str,
      &state->status_attr_str,
      &state->kw_code,
      &state->kw_msg,
      &state->kw_init_from_tag,
      &state->kw_status_proto,
  };
  for (PyObject** ref : refs) {
    if (const int rc = fn(*ref); rc != 0) {
      return rc;
    }
  }
  for (PyObject*& member : state->status_code_members) {
    if (const int rc = fn(member); rc != 0) {
      return rc;
    }
  }
  return 0;
}

// Publishes candidate (a new reference) into cache if cache is empty and
// returns the winning borrowed reference. If another thread published first,
// releases candidate and returns the existing value.
inline PyObject* PublishOnce(std::atomic<PyObject*>& cache,
                             PyObject* candidate) {
  PyObject* expected = nullptr;
  if (cache.compare_exchange_strong(expected, candidate,
                                    std::memory_order_release,
                                    std::memory_order_acquire)) {
    return candidate;
  }
  Py_DECREF(candidate);
  return expected;
}

// Marks a freshly created, unpublished long-lived module-level object (such as
// a heap type or enum singleton) immortal under free-threaded CPython so C-API
// Py_INCREF/Py_DECREF calls skip atomic shared-refcount updates and avoid
// cross-core cache-line bouncing. Must never be called on external,
// already-published, or globally interned objects because its GC-untrack and
// refcount-header writes are non-atomic. Matches nanobind's make_immortal()
// pattern; no-op on GIL or Limited-API builds.
inline void MakeImmortalForFreeThreading(PyObject* obj) noexcept {
#if defined(Py_GIL_DISABLED) && !defined(Py_LIMITED_API)
  if (obj == nullptr) {
    return;
  }
  if (PyObject_IS_GC(obj)) {
    PyObject_GC_UnTrack(obj);
  }
  obj->ob_tid = _Py_UNOWNED_TID;
  obj->ob_ref_local = _Py_IMMORTAL_REFCNT_LOCAL;
  obj->ob_ref_shared = 0;
#else
  (void)obj;
#endif
}

// Calls fn(const absl::Status&) on a native Status instance and returns its
// result. Direct pointer access on GIL builds and for unmutated or immutable
// instances under Py_GIL_DISABLED; otherwise fn runs while holding the object's
// PyCriticalSection, so fn must not run arbitrary Python code.
template <typename F>
auto ReadStatus(PyObject* self, const StatusObjectData* data, F&& fn) {
#if defined(Py_GIL_DISABLED)
  if (const absl::Status* imm = data->TryGetImmutablePtr(self);
      imm != nullptr) {
    return fn(*imm);
  }
  PyCriticalSection cs;
  PyCriticalSection_Begin(&cs, self);
  auto result = fn(*data->ConstPtrLocked());
  PyCriticalSection_End(&cs);
  return result;
#else
  (void)self;
  return fn(*data->ConstPtrLocked());
#endif
}

// Calls fn(absl::Status*) with the mutable absl::Status of a native Status
// instance (nullptr for immutable instances) and returns its result. Under
// Py_GIL_DISABLED, fn runs while holding the object's PyCriticalSection, and
// unmutated owned storage is copied on first use so lock-free readers never
// race with the mutation.
template <typename F>
auto WriteStatus(PyObject* self, StatusObjectData* data, F&& fn) {
#if defined(Py_GIL_DISABLED)
  using Result = decltype(fn(static_cast<absl::Status*>(nullptr)));
  PyCriticalSection cs;
  PyCriticalSection_Begin(&cs, self);
  if constexpr (std::is_void_v<Result>) {
    fn(data->EnsureMutablePtrLocked());
    PyCriticalSection_End(&cs);
  } else {
    Result result = fn(data->EnsureMutablePtrLocked());
    PyCriticalSection_End(&cs);
    return result;
  }
#else
  (void)self;
  return fn(data->EnsureMutablePtrLocked());
#endif
}

// Process-wide active StatusModuleState and non-owning Status heap type pointer
// (defined in module.cc). g_status_type is never cleared on module teardown so
// GC and dealloc slots of surviving Status instances remain valid (every live
// instance holds a strong reference to Py_TYPE(self) and its MRO until the end
// of tp_dealloc).
extern std::atomic<StatusModuleState*> g_active_module_state;
extern std::atomic<PyTypeObject*> g_status_type;

// Returns the active StatusModuleState for the current process, or nullptr if
// the module has not been executed or has been freed.
inline StatusModuleState* GetActiveModuleState() noexcept {
  return g_active_module_state.load(std::memory_order_acquire);
}

inline void SetActiveModuleState(StatusModuleState* state) noexcept {
  g_active_module_state.store(state, std::memory_order_release);
}

// Returns the active StatusModuleState, or sets SystemError and returns nullptr
// if the module has not been executed or has been freed.
inline StatusModuleState* RequireActiveState() {
  StatusModuleState* state = GetActiveModuleState();
  if (state == nullptr) {
    PyErr_SetString(PyExc_SystemError,
                    "Native absl::Status module is not initialized.");
  }
  return state;
}

#if PY_VERSION_HEX < 0x030C0000
// Python 3.10-3.11 do not provide PyObject_GetTypeData / negative basicsize.
struct StatusPyObject {
  PyObject_HEAD StatusObjectData data;
};
#endif

// Returns the StatusObjectData for a validated native Status instance.
inline StatusObjectData* GetStatusData(PyObject* self,
                                       PyTypeObject* status_type) {
#if PY_VERSION_HEX >= 0x030C0000
  return static_cast<StatusObjectData*>(
      PyObject_GetTypeData(self, status_type));
#else
  (void)status_type;
  return &(reinterpret_cast<StatusPyObject*>(self)->data);
#endif
}

// Returns the StatusObjectData for a Status instance without touching
// RequireActiveState() or PyErr_*. Safe to call from tp_traverse, tp_clear, and
// tp_dealloc even after ClearNativeStatusModule has run.
inline StatusObjectData* GetStatusDataNoErr(PyObject* self) noexcept {
#if PY_VERSION_HEX >= 0x030C0000
  PyTypeObject* status_type = g_status_type.load(std::memory_order_acquire);
  if (status_type == nullptr) {
    return nullptr;
  }
  return GetStatusData(self, status_type);
#else
  return GetStatusData(self, nullptr);
#endif
}

// Returns the StatusObjectData for a Status instance, setting SystemError and
// returning nullptr if the module state is unavailable.
inline StatusObjectData* GetValidatedStatusData(
    PyObject* self, StatusModuleState** state_out = nullptr) {
  StatusModuleState* state = RequireActiveState();
  if (state == nullptr) {
    return nullptr;
  }
  if (state_out != nullptr) {
    *state_out = state;
  }
  return GetStatusData(self, state->status_type);
}

// Returns obj's StatusObjectData if obj is a native Status (or subclass), or
// nullptr without setting PyErr otherwise.
inline StatusObjectData* TryGetNativeStatusData(const StatusModuleState* state,
                                                PyObject* obj) {
  if (state == nullptr || state->status_type == nullptr || obj == nullptr ||
      PyObject_TypeCheck(obj, state->status_type) == 0) {
    return nullptr;
  }
  return GetStatusData(obj, state->status_type);
}

// Returns a raw absl::Status* pointer for capsule export or C-API mutable
// access. Under Py_GIL_DISABLED, transitions kOwned instances to mutated_status
// under PyCriticalSection so external C++ readers/writers always see the
// current mutable storage.
inline void* GetRawStatusPtrForExport(PyObject* self, StatusObjectData* data) {
  if (!data->CanMutate()) {
    return const_cast<void*>(static_cast<const void*>(data->ConstPtr()));
  }
  return WriteStatus(self, data, [](absl::Status* mut) { return mut; });
}

// Compares two native Status instances for equality without data races.
inline bool NativeStatusesEqual(PyObject* lhs_obj,
                                const StatusObjectData* lhs_data,
                                PyObject* rhs_obj,
                                const StatusObjectData* rhs_data) noexcept {
  if (lhs_obj == rhs_obj) {
    return true;
  }
  const absl::Status* lhs_imm = lhs_data->TryGetImmutablePtr(lhs_obj);
  const absl::Status* rhs_imm = rhs_data->TryGetImmutablePtr(rhs_obj);
  if (lhs_imm != nullptr && rhs_imm != nullptr) {
    return *lhs_imm == *rhs_imm;
  }
  bool equal = false;
#if defined(Py_GIL_DISABLED)
  Py_BEGIN_CRITICAL_SECTION2(lhs_obj, rhs_obj);
#endif
  equal = (*lhs_data->ConstPtrLocked() == *rhs_data->ConstPtrLocked());
#if defined(Py_GIL_DISABLED)
  Py_END_CRITICAL_SECTION2();
#endif
  return equal;
}

// Thread-safe snapshot copy of a native Status instance's absl::Status.
inline absl::Status SnapshotStatus(PyObject* self,
                                   const StatusObjectData* data) {
  return ReadStatus(self, data, [](const absl::Status& s) { return s; });
}

// Read-only view of a native Status instance's absl::Status.
// Zero-copy under the GIL and for unmutated/immutable instances under
// Py_GIL_DISABLED; takes a thread-safe SnapshotStatus copy only for mutated or
// borrowed-mutable instances under Py_GIL_DISABLED.
class StatusReadView {
 public:
  StatusReadView(PyObject* self, const StatusObjectData* data) {
#if defined(Py_GIL_DISABLED)
    if (const absl::Status* imm = data->TryGetImmutablePtr(self);
        imm != nullptr) {
      ptr_ = imm;
    } else {
      snapshot_ = SnapshotStatus(self, data);
      ptr_ = &snapshot_;
    }
#else
    (void)self;
    ptr_ = data->ConstPtrLocked();
#endif
  }

  StatusReadView(const StatusReadView&) = delete;
  StatusReadView& operator=(const StatusReadView&) = delete;

  const absl::Status& operator*() const noexcept { return *ptr_; }
  const absl::Status* operator->() const noexcept { return ptr_; }

 private:
#if defined(Py_GIL_DISABLED)
  absl::Status snapshot_;
#endif
  const absl::Status* ptr_;
};

// Returns a pointer to the immortal process-wide OkStatus instance.
const absl::Status* NativeOkStatusSingleton();

// Decodes UTF-8 with replacement characters on invalid byte sequences.
PyObject* DecodeUtf8Replace(absl::string_view text);

// Concatenates first + second and decodes as UTF-8 with replacement characters,
// using a stack buffer to avoid heap allocation for short strings.
inline PyObject* DecodeUtf8Pair(absl::string_view first,
                                absl::string_view second) {
  const std::size_t total = first.size() + second.size();
  constexpr std::size_t kStackSize = 256;
  if (total <= kStackSize) {
    std::array<char, kStackSize> buf;
    if (!first.empty()) {
      std::memcpy(buf.data(), first.data(), first.size());
    }
    if (!second.empty()) {
      std::memcpy(buf.data() + first.size(), second.data(), second.size());
    }
    return DecodeUtf8Replace(absl::string_view(buf.data(), total));
  }
  std::string joined;
  joined.reserve(total);
  joined.append(first.data(), first.size());
  joined.append(second.data(), second.size());
  return DecodeUtf8Replace(joined);
}

// Extracts UTF-8/raw bytes view from a Python str or bytes object without
// copying. Sets TypeError (or UnicodeEncodeError) and returns false on error.
bool PyArgToStringView(PyObject* obj, absl::string_view* out,
                       const char* arg_name);

// Parses a single required positional or keyword argument for a
// METH_FASTCALL | METH_KEYWORDS function without allocating a tuple.
inline bool ParseFastcallSingleArg(PyObject* const* args, Py_ssize_t nargs,
                                   PyObject* kwnames, const char* func_name,
                                   const char* kw_name, PyObject** out) {
  if (kwnames == nullptr) {
    if (nargs == 1) {
      *out = args[0];
      return true;
    }
    PyErr_Format(PyExc_TypeError, "%s() takes exactly one argument (%zd given)",
                 func_name, nargs);
    return false;
  }
  const Py_ssize_t nkwargs = PyTuple_Size(kwnames);
  if (nargs == 0 && nkwargs == 1) {
    PyObject* kw = PyTuple_GetItem(kwnames, 0);
    if (PyUnicode_CompareWithASCIIString(kw, kw_name) == 0) {
      *out = args[0];
      return true;
    }
    PyErr_Format(PyExc_TypeError,
                 "%s() got an unexpected keyword argument '%U'", func_name, kw);
    return false;
  }
  PyErr_Format(PyExc_TypeError, "%s() takes exactly one argument (%zd given)",
               func_name, nargs + nkwargs);
  return false;
}

// Parses two required positional or keyword arguments for a
// METH_FASTCALL | METH_KEYWORDS function without allocating a tuple.
inline bool ParseFastcallTwoArgs(PyObject* const* args, Py_ssize_t nargs,
                                 PyObject* kwnames, const char* func_name,
                                 const char* kw0, const char* kw1,
                                 PyObject** out0, PyObject** out1) {
  if (kwnames == nullptr) {
    if (nargs == 2) {
      *out0 = args[0];
      *out1 = args[1];
      return true;
    }
    PyErr_Format(PyExc_TypeError, "%s() takes exactly 2 arguments (%zd given)",
                 func_name, nargs);
    return false;
  }
  const Py_ssize_t nkwargs = PyTuple_Size(kwnames);
  if (nargs + nkwargs != 2) {
    PyErr_Format(PyExc_TypeError, "%s() takes exactly 2 arguments (%zd given)",
                 func_name, nargs + nkwargs);
    return false;
  }
  PyObject* v0 = nargs >= 1 ? args[0] : nullptr;
  PyObject* v1 = nargs >= 2 ? args[1] : nullptr;
  for (Py_ssize_t i = 0; i < nkwargs; ++i) {
    PyObject* kw = PyTuple_GetItem(kwnames, i);
    PyObject* val = args[nargs + i];
    if (PyUnicode_CompareWithASCIIString(kw, kw0) == 0) {
      if (v0 != nullptr) {
        PyErr_Format(PyExc_TypeError,
                     "%s() got multiple values for argument '%s'", func_name,
                     kw0);
        return false;
      }
      v0 = val;
    } else if (PyUnicode_CompareWithASCIIString(kw, kw1) == 0) {
      v1 = val;
    } else {
      PyErr_Format(PyExc_TypeError,
                   "%s() got an unexpected keyword argument '%U'", func_name,
                   kw);
      return false;
    }
  }
  *out0 = v0;
  *out1 = v1;
  return true;
}

// Parses a single required str/bytes argument for a
// METH_FASTCALL | METH_KEYWORDS function.
inline bool ParseFastcallSingleStringViewArg(
    PyObject* const* args, Py_ssize_t nargs, PyObject* kwnames,
    const char* func_name, const char* arg_name, absl::string_view* out) {
  PyObject* obj = nullptr;
  if (!ParseFastcallSingleArg(args, nargs, kwnames, func_name, arg_name,
                              &obj)) {
    return false;
  }
  return PyArgToStringView(obj, out, arg_name);
}

// Converts a Python int object to a C int, setting TypeError/OverflowError on
// failure.
inline bool PyLongToCInt(PyObject* obj, int* out) {
  int overflow = 0;
  const int64_t val = PyLong_AsLongAndOverflow(obj, &overflow);
  if (val == -1 && PyErr_Occurred() != nullptr) {
    return false;
  }
  if (overflow != 0 || val < std::numeric_limits<int>::min() ||
      val > std::numeric_limits<int>::max()) {
    PyErr_SetString(PyExc_OverflowError,
                    "Python int too large to convert to C int");
    return false;
  }
  *out = static_cast<int>(val);
  return true;
}

// Controls whether an optional argument may be passed positionally.
enum class ArgPassing : uint8_t {
  kPositionalOrKeyword = 0,
  kKeywordOnly = 1,
};

// Parses at most one optional argument named kw_name for a
// METH_FASTCALL | METH_KEYWORDS function. Leaves *out as nullptr when the
// argument is omitted.
inline bool ParseFastcallOptionalArg(PyObject* const* args, Py_ssize_t nargs,
                                     PyObject* kwnames, const char* func_name,
                                     const char* kw_name,
                                     ArgPassing arg_passing, PyObject** out) {
  *out = nullptr;
  if (arg_passing == ArgPassing::kKeywordOnly && nargs != 0) {
    PyErr_Format(PyExc_TypeError,
                 "%s() takes 0 positional arguments but %zd were given",
                 func_name, nargs);
    return false;
  }
  const Py_ssize_t nkwargs = kwnames != nullptr ? PyTuple_Size(kwnames) : 0;
  if (nargs + nkwargs > 1) {
    PyErr_Format(PyExc_TypeError, "%s() takes at most 1 argument (%zd given)",
                 func_name, nargs + nkwargs);
    return false;
  }
  if (nkwargs == 1) {
    PyObject* kw = PyTuple_GetItem(kwnames, 0);
    if (PyUnicode_CompareWithASCIIString(kw, kw_name) != 0) {
      PyErr_Format(PyExc_TypeError,
                   "%s() got an unexpected keyword argument '%U'", func_name,
                   kw);
      return false;
    }
  }
  if (nargs + nkwargs == 1) {
    *out = args[0];
  }
  return true;
}

// Validates the optional `protocol: int = -1` argument to `__reduce_ex__`.
inline bool ValidateReduceExProtocol(PyObject* const* args, Py_ssize_t nargs,
                                     PyObject* kwnames) {
  PyObject* proto_obj = nullptr;
  if (!ParseFastcallOptionalArg(args, nargs, kwnames, "__reduce_ex__",
                                "protocol", ArgPassing::kPositionalOrKeyword,
                                &proto_obj)) {
    return false;
  }
  int unused_protocol = 0;
  return proto_obj == nullptr || PyLongToCInt(proto_obj, &unused_protocol);
}

// Parses a single required C int argument for a METH_FASTCALL | METH_KEYWORDS
// function without allocating a tuple.
inline bool ParseFastcallSingleIntArg(PyObject* const* args, Py_ssize_t nargs,
                                      PyObject* kwnames, const char* func_name,
                                      const char* kw_name, int* out) {
  PyObject* obj = nullptr;
  if (!ParseFastcallSingleArg(args, nargs, kwnames, func_name, kw_name, &obj)) {
    return false;
  }
  return PyLongToCInt(obj, out);
}

// Returns a human-readable type name string for obj (Limited-API safe).
std::string PyObjectClassName(PyObject* obj);

// Controls whether capsule extraction may call obj.as_absl_Status() when obj is
// not itself a PyCapsule("::absl::Status").
enum class CapsuleLookupMode : uint8_t {
  kDirectOnly = 0,
  kAllowAsCapsuleMethod = 1,
};

// Result of ExtractStatusPtrFromCapsule. Keeps any newly created capsule (and
// its context/owner) alive for as long as ptr is in use.
struct ExtractedStatusCapsule {
  absl::Status* ptr = nullptr;
  PyRef capsule;

  explicit operator bool() const noexcept { return ptr != nullptr; }
};

// Extracts an absl::Status* from a PyCapsule("::absl::Status") or, when
// lookup_mode is kAllowAsCapsuleMethod, by calling obj.as_absl_Status().
// On failure, returns an empty result (ptr == nullptr) without setting PyErr;
// if error_out is non-null, populates *error_out with diagnostics matching
// cpp_capsule_tools messages.
ExtractedStatusCapsule ExtractStatusPtrFromCapsule(
    PyObject* obj, CapsuleLookupMode lookup_mode,
    std::string* error_out = nullptr);

// Copies the absl::Status held by obj into *out. When lookup_mode is
// kAllowAsCapsuleMethod, a native Status (or subclass) is snapshotted directly
// (equivalent to calling obj.as_absl_Status()); otherwise obj is resolved
// through ExtractStatusPtrFromCapsule. Returns false without setting PyErr if
// obj holds no absl::Status; if error_out is non-null it receives diagnostics.
bool CopyStatusFrom(const StatusModuleState* state, PyObject* obj,
                    CapsuleLookupMode lookup_mode, absl::Status* out,
                    std::string* error_out = nullptr);

// Returns "<module name>.<type_name>", or an empty string with PyErr set if the
// module name is unavailable.
std::string QualifiedTypeName(PyObject* module, const char* type_name);

// Returns true if C++ source location trace display is enabled and non-empty.
bool HasSourceLocationTrace(const absl::Status& status);

// Formats C++ source location trace when enabled (empty otherwise).
std::string FormatSourceLocationTrace(const absl::Status& status);

// Formats status_not_ok_str() directly into a new Python str object.
PyObject* FormatStatusNotOkPyStr(const absl::Status& status);

// Converts a StatusCode enum object to absl::StatusCode. Returns 1 on match,
// 0 on non-StatusCode (no PyErr), or -1 on PyErr.
int StatusCodeFromPyObject(const StatusModuleState* state, PyObject* obj,
                           absl::StatusCode* out);

// Converts a canonical absl::StatusCode to a new reference to its StatusCode
// enum member, or sets ValueError and returns nullptr if invalid.
PyObject* StatusCodeToPyObject(const StatusModuleState* state,
                               absl::StatusCode code);

// Allocates an uninitialized native Status object (or subclass) using the
// cached tp_alloc for the base type, or subtype's tp_alloc otherwise.
PyObject* AllocateStatusObject(StatusModuleState* state, PyTypeObject* subtype);

// Allocates a native Status object (or subclass) using subtype's tp_alloc.
PyObject* NewStatusOfType(StatusModuleState* state, PyTypeObject* subtype,
                          absl::Status status);
PyObject* NewStatus(StatusModuleState* state, absl::Status status);
PyObject* NewStatusFromRef(StatusModuleState* state, absl::Status& status,
                           PyObject* keep_alive);
PyObject* NewStatusFromConstRef(StatusModuleState* state,
                                const absl::Status& status,
                                PyObject* keep_alive);

// Returns the active StatusNotOk type (borrowed reference; resolves any
// registered StatusNotOk subclass lazily).
PyTypeObject* ResolveActiveStatusNotOkType(StatusModuleState* state);

// Creates the Status heap type and attaches it to module.
PyTypeObject* CreateStatusType(PyObject* module);

}  // namespace pybind11_abseil::native_status

#endif  // PYBIND11_ABSEIL_NATIVE_STATUS_INTERNAL_H_
