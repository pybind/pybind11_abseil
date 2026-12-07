import gc
import importlib
import sys
import threading
from typing import Any
import weakref

from absl.testing import absltest
from absl.testing import parameterized

from pybind11_abseil.tests import native_status_api_test_ext as api

# Exercise ImportAbslStatusApi() before Python imports status directly so
# nested dotted module paths (e.g. google3.third_party.pybind11_abseil.status)
# are verified to import cleanly on first use.
_STATUS_IMPORTED_BEFORE_COLD_CALL = any(
    name == 'pybind11_abseil.status' or name.endswith('.pybind11_abseil.status')
    for name in sys.modules
)
_COLD_IMPORT_OK_SINGLETON = api.get_ok_singleton()

from pybind11_abseil import status  # pylint: disable=g-import-not-at-top,g-bad-import-order


class _SkippedInitStatus(status.Status):
  """Subclass that intentionally skips super().__init__()."""

  def __init__(self):  # pylint: disable=super-init-not-called
    pass


class _KeepAliveHolder:
  """Helper object for testing keep_alive lifetime and GC cycles."""

  def __init__(self):
    self.ref = None


class _CustomStatusNotOk(status.StatusNotOk):
  """Subclass overriding __str__ to verify StatusNotOk.__init__ dispatch."""

  def __str__(self) -> str:
    return f'custom:{self.message}'


class NativeStatusApiTest(parameterized.TestCase):

  def test_cold_import_ok_status_singleton(self):
    self.assertFalse(_STATUS_IMPORTED_BEFORE_COLD_CALL)
    self.assertTrue(_COLD_IMPORT_OK_SINGLETON.ok())
    self.assertIs(_COLD_IMPORT_OK_SINGLETON, status.Status.OkStatus())

  def test_is_status(self):
    ok_status = status.Status()
    error_status = status.internal_error('boom')
    subclass_status = _SkippedInitStatus()

    self.assertTrue(api.is_status(ok_status))
    self.assertTrue(api.is_status(error_status))
    self.assertTrue(api.is_status(subclass_status))
    self.assertFalse(api.is_status(None))
    self.assertFalse(api.is_status('not a status'))

  def test_copy_status_and_status_code_round_trip(self):
    original = status.invalid_argument_error('bad input')
    original.SetPayload('url/a', b'val_a')

    copied = api.copy_status(original, False)
    self.assertEqual(copied, original)
    self.assertIsNot(copied, original)

    copied_from_capsule = api.copy_status(original.as_absl_Status(), True)
    self.assertEqual(copied_from_capsule, original)

    self.assertIsNone(api.copy_status(original.as_absl_Status(), False))
    self.assertIsNone(api.copy_status('invalid', True))

    self.assertIs(
        api.round_trip_status_code(status.StatusCode.NOT_FOUND),
        status.StatusCode.NOT_FOUND,
    )
    self.assertIsNone(api.round_trip_status_code(5))

  @parameterized.named_parameters(
      dict(testcase_name='copy', use_move=False),
      dict(testcase_name='move', use_move=True),
  )
  def test_from_status(self, use_move: bool):
    not_found_status = api.from_status('missing item', use_move)
    self.assertIsInstance(not_found_status, status.Status)
    self.assertEqual(not_found_status.code(), status.StatusCode.NOT_FOUND)
    self.assertEqual(not_found_status.message(), 'missing item')

  def test_ok_singleton_and_const_borrowed_are_immutable(self):
    singleton = api.get_ok_singleton()
    self.assertIs(singleton, status.Status.OkStatus())
    self.assertTrue(api.has_const_ptr(singleton))
    self.assertFalse(api.has_mutable_ptr(singleton))

    with self.assertRaisesRegex(TypeError, 'immutable'):
      singleton.update(status.internal_error('nope'))
    with self.assertRaisesRegex(TypeError, 'immutable'):
      singleton.SetPayload('k', 'v')
    with self.assertRaisesRegex(TypeError, 'immutable'):
      singleton.ErasePayload('k')
    with self.assertRaisesRegex(TypeError, 'immutable'):
      singleton.__init__(status.StatusCode.INTERNAL, 'nope')

    const_borrowed = api.make_const_borrowed(None)
    self.assertEqual(const_borrowed.code(), status.StatusCode.PERMISSION_DENIED)
    self.assertTrue(api.has_const_ptr(const_borrowed))
    self.assertFalse(api.has_mutable_ptr(const_borrowed))
    with self.assertRaisesRegex(TypeError, 'immutable'):
      const_borrowed.SetPayload('k', 'v')

    mutable_borrowed = api.make_mutable_borrowed(None)
    self.assertTrue(api.has_mutable_ptr(mutable_borrowed))
    mutable_borrowed.SetPayload('k', 'v')
    self.assertEqual(mutable_borrowed.AllPayloads(), ((b'k', b'v'),))

  def test_partial_initialization_is_safe(self):
    raw_status = status.Status.__new__(status.Status)
    self.assertTrue(raw_status.ok())
    self.assertEqual(raw_status.code(), status.StatusCode.OK)
    self.assertEqual(raw_status.message(), '')

    subclass_status = _SkippedInitStatus()
    self.assertTrue(subclass_status.ok())
    self.assertEqual(subclass_status.to_string(), 'OK')

  def test_keep_alive_and_gc_cycle_collection(self):
    holder = _KeepAliveHolder()
    holder_weak = weakref.ref(holder)
    borrowed = api.make_const_borrowed(holder)
    # Create a reference cycle: holder -> borrowed -> keep_alive(holder).
    holder.ref = borrowed

    del holder
    gc.collect()
    self.assertIsNotNone(holder_weak())
    self.assertEqual(borrowed.message(), 'const borrowed')

    del borrowed
    gc.collect()
    self.assertIsNone(holder_weak())

  @parameterized.named_parameters(
      dict(testcase_name='copy', use_move=False),
      dict(testcase_name='move', use_move=True),
  )
  def test_set_error_if_not_ok(self, use_move: bool):
    self.assertEqual(api.set_error_if_not_ok(None, use_move), 0)

    with self.assertRaisesRegex(
        status.StatusNotOk, 'failed precondition'
    ) as context:
      api.set_error_if_not_ok('failed precondition', use_move)
    self.assertEqual(
        context.exception.status.code(), status.StatusCode.FAILED_PRECONDITION
    )
    self.assertEqual(context.exception.message, 'failed precondition')

  def test_concurrent_mutations_and_reads(self):
    shared = status.internal_error('initial')
    other = status.internal_error('other')
    errors: list[Exception] = []
    barrier = threading.Barrier(8)

    def writer(thread_id: int) -> None:
      try:
        barrier.wait()
        for i in range(200):
          key = f'key_{thread_id}_{i % 5}'
          shared.SetPayload(key, f'val_{i}')
          if i % 3 == 0:
            shared.ErasePayload(key)
      # Collect worker thread failures for assertion on the main thread.
      except Exception as exc:  # pylint: disable=broad-exception-caught
        errors.append(exc)

    def reader() -> None:
      try:
        barrier.wait()
        for _ in range(200):
          _ = shared.code()
          _ = shared.message()
          _ = shared.to_string()
          _ = shared.AllPayloads()
          _ = hash(shared)
          _ = shared == other
      # Collect worker thread failures for assertion on the main thread.
      except Exception as exc:  # pylint: disable=broad-exception-caught
        errors.append(exc)

    threads = [threading.Thread(target=writer, args=(i,)) for i in range(4)] + [
        threading.Thread(target=reader) for _ in range(4)
    ]
    for thread in threads:
      thread.start()
    for thread in threads:
      thread.join()
    self.assertEmpty(errors)

  def test_concurrent_first_mutation_transition(self):
    # Hammer the unmutated -> mutated_status transition on many fresh Status
    # objects so readers on the lock-free path race directly with the first
    # SetPayload / update / __init__ / as_absl_Status mutation.
    statuses = [status.internal_error(f'msg_{i}') for i in range(200)]
    ok_statuses = [status.Status() for _ in range(200)]
    replacement = status.invalid_argument_error('updated')
    errors: list[Exception] = []
    barrier = threading.Barrier(6)

    def mutator(kind: int) -> None:
      try:
        barrier.wait()
        for i in range(200):
          if kind == 0:
            statuses[i].SetPayload('k', f'v_{i}')
          else:
            ok_statuses[i].update(replacement)
            if i % 4 == 0:
              _ = statuses[i].as_absl_Status()
      # Collect worker thread failures for assertion on the main thread.
      except Exception as exc:  # pylint: disable=broad-exception-caught
        errors.append(exc)

    def reader() -> None:
      try:
        barrier.wait()
        for i in range(200):
          item_status = statuses[i]
          _ = item_status.ok()
          _ = item_status.code()
          _ = item_status.message()
          _ = item_status.AllPayloads()
          _ = item_status == replacement
          ok_status = ok_statuses[i]
          _ = ok_status.ok()
          _ = ok_status.code()
          _ = ok_status.message()
      # Collect worker thread failures for assertion on the main thread.
      except Exception as exc:  # pylint: disable=broad-exception-caught
        errors.append(exc)

    threads = [
        threading.Thread(target=mutator, args=(0,)),
        threading.Thread(target=mutator, args=(1,)),
        *[threading.Thread(target=reader) for _ in range(4)],
    ]
    for thread in threads:
      thread.start()
    for thread in threads:
      thread.join()
    self.assertEmpty(errors)
    for i, item_status in enumerate(statuses):
      self.assertEqual(item_status.AllPayloads(), ((b'k', f'v_{i}'.encode()),))
    for ok_status in ok_statuses:
      self.assertEqual(ok_status, replacement)

  def test_status_not_ok_gc_cycle_and_subclass_str(self):
    error_status = status.internal_error('boom')
    exc = _CustomStatusNotOk(error_status)
    self.assertEqual(str(exc), 'custom:boom')
    self.assertEqual(exc.args, ('custom:boom',))

    # Verify _status attribute and GC cycle collection through __dict__.
    holder = _KeepAliveHolder()
    holder_weak = weakref.ref(holder)
    cycle_exc = status.StatusNotOk(error_status)
    setattr(cycle_exc, '_status', holder)
    self.assertIs(getattr(cycle_exc, '_status'), holder)
    holder.ref = cycle_exc

    del holder
    del cycle_exc
    gc.collect()
    self.assertIsNone(holder_weak())

  def test_two_arg_fastcall_keyword_validation(self):
    error_status = status.internal_error('boom')
    error_status.SetPayload(payload='v1', type_url='k1')
    self.assertEqual(error_status.AllPayloads(), ((b'k1', b'v1'),))

    set_payload: Any = error_status.SetPayload
    build_status_not_ok: Any = status.BuildStatusNotOk
    with self.assertRaisesRegex(
        TypeError, r"multiple values for argument 'type_url'"
    ):
      set_payload('k2', type_url='k3')
    with self.assertRaisesRegex(
        TypeError, r"unexpected keyword argument 'unknown'"
    ):
      set_payload('k2', unknown='v2')
    with self.assertRaisesRegex(TypeError, r'takes exactly 2 arguments'):
      set_payload('k2')
    with self.assertRaisesRegex(
        TypeError, r"multiple values for argument 'code'"
    ):
      build_status_not_ok(
          status.StatusCode.INTERNAL, code=status.StatusCode.INTERNAL
      )

  def test_as_absl_status_keeps_temporary_owner_alive(self):
    def make_temp_status():
      s = status.resource_exhausted_error('temporary payload')
      s.SetPayload('type.googleapis.com/example.Payload', b'abc123')
      return s

    copied = status.Status(
        status.InitFromTag.capsule, make_temp_status().as_absl_Status()
    )
    self.assertEqual(copied.code(), status.StatusCode.RESOURCE_EXHAUSTED)
    self.assertEqual(copied.message(), 'temporary payload')
    self.assertEqual(
        copied.AllPayloads(),
        ((b'type.googleapis.com/example.Payload', b'abc123'),),
    )

  def test_duck_typed_as_absl_status_keeps_temporary_owner_alive(self):
    class TempCapsuleDuck:

      def __init__(self, make_status):
        self._make_status = make_status

      def as_absl_Status(self):  # pylint: disable=invalid-name
        return self._make_status().as_absl_Status()

    def make_error():
      s = status.resource_exhausted_error('temporary duck payload ' * 8)
      s.SetPayload('type.googleapis.com/example.Payload', b'xyz789')
      return s

    err_duck = TempCapsuleDuck(make_error)
    ok_duck = TempCapsuleDuck(status.Status.OkStatus)

    self.assertFalse(status.is_ok(err_duck))
    self.assertTrue(status.is_ok(ok_duck))
    self.assertEqual(make_error(), err_duck)
    self.assertNotEqual(status.Status.OkStatus(), err_duck)

    copied = api.copy_status(err_duck, True)
    self.assertEqual(copied, make_error())

  def test_status_not_ok_clone_via_dict(self):
    original = status.StatusNotOk(status.unavailable_error('retry me'))
    cloned = BaseException.__new__(type(original), *original.args)
    cloned.__dict__.update(original.__dict__)
    self.assertEqual(cloned.status, original.status)
    self.assertEqual(cloned.code, original.code)
    self.assertEqual(cloned.message, 'retry me')

  def test_module_reexecution_preserves_singleton_types(self):
    mod_name = status.__name__
    saved_module = sys.modules[mod_name]
    try:
      del sys.modules[mod_name]
      reloaded = importlib.import_module(mod_name)
      self.assertIs(reloaded.Status, status.Status)
      self.assertIs(reloaded.StatusCode, status.StatusCode)
      self.assertIs(reloaded.StatusNotOk, status.StatusNotOk)
      self.assertEqual(
          reloaded.StatusCodeAsInt(reloaded.StatusCode.NOT_FOUND),
          int(status.StatusCode.NOT_FOUND),
      )
      self.assertEqual(
          reloaded.not_found_error('again'), status.not_found_error('again')
      )
    finally:
      sys.modules[mod_name] = saved_module


if __name__ == '__main__':
  absltest.main()
