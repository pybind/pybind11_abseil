#ifndef PYBIND11_ABSEIL_ATOMIC_PY_OBJECT_SLOT_H_
#define PYBIND11_ABSEIL_ATOMIC_PY_OBJECT_SLOT_H_

#include <pybind11/conduit/wrap_include_python_h.h>

#include <atomic>
#include <utility>

namespace pybind11_abseil {
namespace internal {

// Lock-free publish-once slot for a process-lifetime Python object reference.
//
// Example usage:
//   PyObject* get_my_object() {
//     static AtomicPyObjectSlot slot;
//     return slot.GetNewRef([]() -> PyObject* {
//       return PyLong_FromLong(42);
//     });
//   }
//
// Safe under free-threaded Python (Py_GIL_DISABLED) without holding a C++
// mutex or __cxa_guard across Python calls. Once published, the stored
// reference is intentionally leaked for the lifetime of the interpreter.
class AtomicPyObjectSlot {
 public:
  constexpr AtomicPyObjectSlot() = default;
  AtomicPyObjectSlot(const AtomicPyObjectSlot&) = delete;
  AtomicPyObjectSlot& operator=(const AtomicPyObjectSlot&) = delete;

  // Returns the published borrowed reference, or nullptr if not yet published.
  // Thread-safe even without an attached Python thread state.
  PyObject* Load() const { return slot_.load(std::memory_order_acquire); }

  // Returns a borrowed reference owned by this slot, invoking factory() on a
  // miss. factory() must return a new strong reference (or nullptr on error)
  // and must be safe to call concurrently and discard if another thread wins.
  // Free-threading safe (requires an attached Python thread state).
  template <typename F>
  PyObject* GetBorrowed(F&& factory) {
    if (PyObject* cached = Load()) {
      return cached;
    }
    PyObject* candidate = std::forward<F>(factory)();
    if (candidate == nullptr) {
      return nullptr;
    }
    PyObject* expected = nullptr;
    if (slot_.compare_exchange_strong(expected, candidate,
                                      std::memory_order_release,
                                      std::memory_order_acquire)) {
      return candidate;
    }
    Py_DECREF(candidate);
    return expected;
  }

  // Same as GetBorrowed(), returning a new strong reference (or nullptr on
  // error).
  // Free-threading safe (requires an attached Python thread state).
  template <typename F>
  PyObject* GetNewRef(F&& factory) {
    return Py_XNewRef(GetBorrowed(std::forward<F>(factory)));
  }

 private:
  std::atomic<PyObject*> slot_{nullptr};
};

}  // namespace internal
}  // namespace pybind11_abseil

#endif  // PYBIND11_ABSEIL_ATOMIC_PY_OBJECT_SLOT_H_
