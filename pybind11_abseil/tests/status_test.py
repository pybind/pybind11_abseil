import gc
import importlib
import os
import pickle
import subprocess
import sys
import sysconfig
import threading
import unittest
import weakref

from absl.testing import absltest
from absl.testing import parameterized

from pybind11_abseil import status

_IS_FREE_THREADED = bool(
    sysconfig.get_config_var('Py_GIL_DISABLED')
    and os.environ.get('PYTHON_GIL') != '1'
)
_COLD_START_WORKER_ENV = 'PYBIND11_ABSEIL_COLD_START_OK_STATUS_WORKER'
_COLD_START_THREADS = 8
_COLD_START_PROCESSES = 4
_COLD_START_TIMEOUT_S = 30


def _cold_start_command() -> list[str]:
  if sys.executable and sys.argv[0].endswith('.py'):
    return [sys.executable, os.path.abspath(__file__)]
  return [sys.argv[0]]


def _cold_start_ok_status_worker(num_threads: int) -> None:
  barrier = threading.Barrier(num_threads)
  results: list[object] = [None] * num_threads
  errors: list[Exception] = []

  def caller(index: int) -> None:
    try:
      barrier.wait()
      results[index] = status.Status.OkStatus()
    # Capture any worker thread exception to report from the child process.
    except Exception as exc:  # pylint: disable=broad-exception-caught
      errors.append(exc)

  threads = [
      threading.Thread(target=caller, args=(i,)) for i in range(num_threads)
  ]
  for thread in threads:
    thread.start()
  for thread in threads:
    thread.join()

  if errors:
    raise RuntimeError(f'Worker errors: {errors!r}')
  first = results[0]
  if not isinstance(first, status.Status) or not all(
      item is first for item in results
  ):
    raise AssertionError(
        'Concurrent Status.OkStatus() calls did not return the same Status'
        f' singleton: {results!r}'
    )
  if not first.ok() or first.code() != status.StatusCode.OK:
    raise AssertionError(f'Expected OK status singleton, got {first!r}')
  if _IS_FREE_THREADED and sys._is_gil_enabled():
    raise AssertionError(
        'GIL was re-enabled during concurrent cold-start OkStatus test.'
    )


def _gc_collect() -> None:
  # Run two GC passes so cycles involving finalizers/capsule destructors or
  # deferred reclamation under free-threaded Python are fully collected.
  gc.collect()
  gc.collect()


class _KeepAliveHolder:

  def __init__(self):
    self.ref = None


class _TrackableStatus(status.Status):
  ref: object = None


class _CustomStatusNotOk(status.StatusNotOk):

  def __str__(self) -> str:
    return f'custom:{self.message}'


class NotACapsule:

  def __init__(self, not_a_capsule):
    self.not_a_capsule = not_a_capsule

  def as_absl_Status(self):  # pylint: disable=invalid-name
    return self.not_a_capsule


class StatusCodeTest(absltest.TestCase):

  def test_status_code_from_int_valid(self):
    self.assertEqual(status.StatusCodeFromInt(13), status.StatusCode.INTERNAL)

  def test_status_code_from_int_invalid(self):
    with self.assertRaises(ValueError) as ctx:
      status.StatusCodeFromInt(9876)
    self.assertEqual(
        str(ctx.exception), 'code_int=9876 is not a valid absl::StatusCode')

  def test_status_code_as_int(self):
    self.assertEqual(status.StatusCodeAsInt(status.StatusCode.UNAVAILABLE), 14)

  def test_status_code_value(self):
    self.assertEqual(
        status.StatusCodeFromInt(status.StatusCode.UNAVAILABLE.value),
        status.StatusCode.UNAVAILABLE,
    )

  def test_repr(self):
    self.assertEqual(
        repr(status.StatusCode.NOT_FOUND), '<StatusCode.NOT_FOUND: 5>')


class StatusTest(parameterized.TestCase):

  def test_status_not_ok_status(self):
    e = status.StatusNotOk(status.Status(status.StatusCode.CANCELLED, 'Cnclld'))
    self.assertEqual(e.code, int(status.StatusCode.CANCELLED))
    self.assertEqual(e.message, 'Cnclld')

  def test_status_nok_ok_str(self):
    with self.assertRaises(AttributeError) as cm:
      status.StatusNotOk('')  # pyrefly: ignore[bad-argument-type]
    self.assertEqual(str(cm.exception), "'str' object has no attribute 'ok'")

  def test_status_nok_ok_none(self):
    with self.assertRaises(AssertionError) as cm:
      status.StatusNotOk(None)  # pyrefly: ignore[bad-argument-type]
    self.assertEqual(str(cm.exception), '')

  def test_canonical_error(self):
    test_status = status.aborted_error('test')
    self.assertEqual(test_status.code(), status.StatusCode.ABORTED)
    self.assertEqual(test_status.message(), 'test')

  def test_canonical_error_to_string(self):
    test_status = status.aborted_error('test')
    self.assertEqual(test_status.to_string(), 'ABORTED: test')
    self.assertEqual(str(test_status), 'ABORTED: test')

  def test_create_ok_status(self):
    ok_status = status.Status.OkStatus()
    self.assertEqual(ok_status.to_string(), 'OK')
    self.assertEqual(ok_status.raw_code(), 0)
    self.assertIsNone(ok_status.IgnoreError())

  def test_error_message_malformed_utf8(self):
    malformed_utf8 = b'\x80'
    stx80 = status.invalid_argument_error(malformed_utf8)
    self.assertEqual(stx80.message(), '�')
    self.assertEqual(stx80.message_bytes(), malformed_utf8)
    self.assertEqual(stx80.to_string(), 'INVALID_ARGUMENT: �')
    self.assertEqual(str(stx80), 'INVALID_ARGUMENT: �')
    e = status.StatusNotOk(stx80)
    self.assertEqual(str(e), '� [INVALID_ARGUMENT]')

  def test_payload_management_apis(self):
    st = status.Status(status.StatusCode.CANCELLED, '')
    self.assertEqual(st.AllPayloads(), ())
    st.SetPayload('Url1', 'Payload1')
    self.assertEqual(st.AllPayloads(), ((b'Url1', b'Payload1'),))
    st.SetPayload('Url0', 'Payload0')
    self.assertEqual(st.AllPayloads(),
                     ((b'Url0', b'Payload0'), (b'Url1', b'Payload1')))
    st.SetPayload('Url2', 'Payload2')
    self.assertEqual(st.AllPayloads(),
                     ((b'Url0', b'Payload0'), (b'Url1', b'Payload1'),
                      (b'Url2', b'Payload2')))
    st.SetPayload('Url2', 'Payload2B')
    self.assertEqual(st.AllPayloads(),
                     ((b'Url0', b'Payload0'), (b'Url1', b'Payload1'),
                      (b'Url2', b'Payload2B')))
    self.assertTrue(st.ErasePayload('Url1'))
    self.assertEqual(st.AllPayloads(),
                     ((b'Url0', b'Payload0'), (b'Url2', b'Payload2B')))
    self.assertFalse(st.ErasePayload('Url1'))
    self.assertEqual(st.AllPayloads(),
                     ((b'Url0', b'Payload0'), (b'Url2', b'Payload2B')))
    self.assertFalse(st.ErasePayload('UrlNeverExisted'))
    self.assertEqual(st.AllPayloads(),
                     ((b'Url0', b'Payload0'), (b'Url2', b'Payload2B')))
    self.assertTrue(st.ErasePayload('Url0'))
    self.assertEqual(st.AllPayloads(), ((b'Url2', b'Payload2B'),))
    self.assertTrue(st.ErasePayload('Url2'))
    self.assertEqual(st.AllPayloads(), ())
    self.assertFalse(st.ErasePayload('UrlNeverExisted'))
    self.assertEqual(st.AllPayloads(), ())

  def test_eq_and_hash(self):
    s0 = status.Status(status.StatusCode.CANCELLED, 'A')
    sb = status.Status(status.StatusCode.CANCELLED, 'A')
    sp = status.Status(status.StatusCode.CANCELLED, 'A')
    sp.SetPayload('Url1p', 'Payload1p')
    sc = status.Status(status.StatusCode.UNKNOWN, 'A')
    sm = status.Status(status.StatusCode.CANCELLED, 'B')
    sx = status.Status(status.StatusCode.UNKNOWN, 'B')

    self.assertTrue(bool(s0 == s0))  # pylint: disable=comparison-with-itself
    self.assertTrue(bool(s0 == sb))
    self.assertFalse(bool(s0 == sp))
    self.assertFalse(bool(s0 == sc))
    self.assertFalse(bool(s0 == sm))
    self.assertFalse(bool(s0 == sx))
    self.assertFalse(bool(s0 == 'AnyOtherType'))

    self.assertEqual(hash(sb), hash(s0))
    self.assertEqual(hash(sp), hash(s0))  # Payload ignored intentionally.
    self.assertNotEqual(hash(sc), hash(s0))
    self.assertNotEqual(hash(sm), hash(s0))
    self.assertNotEqual(hash(sx), hash(s0))

    st_set = {s0}
    self.assertLen(st_set, 1)
    st_set.add(sb)
    self.assertLen(st_set, 1)
    st_set.add(sp)
    self.assertLen(st_set, 2)
    st_set.add(sc)
    self.assertLen(st_set, 3)
    st_set.add(sm)
    self.assertLen(st_set, 4)
    st_set.add(sx)
    self.assertLen(st_set, 5)

  @parameterized.parameters(0, 1, 2)
  def test_pickle(self, payload_size):
    orig = status.Status(status.StatusCode.CANCELLED, 'Cucumber.')
    expected_all_payloads = []
    for i in range(payload_size):
      type_url = f'Url{i}'
      payload = f'Payload{i}'
      orig.SetPayload(type_url, payload)
      expected_all_payloads.append((type_url.encode(), payload.encode()))
    expected_all_payloads = tuple(expected_all_payloads)

    # Redundant with other tests, but here to reassure that the preconditions
    # for the tests below to be meaningful are met.
    self.assertEqual(orig.code(), status.StatusCode.CANCELLED)
    self.assertEqual(orig.message_bytes(), b'Cucumber.')
    self.assertEqual(orig.AllPayloads(), expected_all_payloads)

    # Exercises implementation details, but is simple and might be useful to
    # narrow down root causes for regressions.
    redx = orig.__reduce_ex__()
    self.assertLen(redx, 2)
    self.assertIs(redx[0], status.Status)
    self.assertEqual(
        redx[1],
        (status.InitFromTag.serialized,
         (status.StatusCode.CANCELLED, b'Cucumber.', expected_all_payloads)))

    ser = pickle.dumps(orig)
    deser = pickle.loads(ser)
    self.assertEqual(deser, orig)
    self.assertIs(deser.__class__, orig.__class__)

  def test_init_from_serialized_exception_unexpected_len_state(self):
    with self.assertRaisesRegex(
        ValueError, r'Unexpected len\(state\) == 4'
        r' \[.*register_status_bindings\.cc:[0-9]+\]'):
      status.Status(status.InitFromTag.serialized, (0, 0, 0, 0))

  def test_init_from_serialized_exception_unexpected_len_ap_item_tup(self):
    with self.assertRaisesRegex(
        ValueError,
        r'Unexpected len\(tuple\) == 3 where \(type_url, payload\) is expected'
        r' \[.*register_status_bindings\.cc:[0-9]+\]'):
      status.Status(
          status.InitFromTag.serialized,
          (status.StatusCode.CANCELLED, '', ((0, 0, 0),)),
      )

  def test_init_from_capsule_direct_ok(self):
    orig = status.Status(status.StatusCode.CANCELLED, 'Direct.')
    from_cap = status.Status(status.InitFromTag.capsule, orig.as_absl_Status())
    self.assertEqual(from_cap, orig)

  def test_init_from_capsule_as_capsule_method_ok(self):
    orig = status.Status(status.StatusCode.CANCELLED, 'AsCapsuleMethod.')
    from_cap = status.Status(status.InitFromTag.capsule, orig)
    self.assertEqual(from_cap, orig)

  @parameterized.parameters(None, '', 0)
  def test_init_from_capsule_direct_only_not_a_capsule(self, not_a_capsule):
    with self.assertRaises(ValueError) as ctx:
      status.Status(status.InitFromTag.capsule_direct_only, not_a_capsule)
    nm = not_a_capsule.__class__.__name__
    self.assertEqual(str(ctx.exception), f'{nm} object is not a capsule.')

  @parameterized.parameters(None, '', 0)
  def test_init_from_capsule_direct_not_a_capsule(self, not_a_capsule):
    with self.assertRaises(ValueError) as ctx:
      status.Status(status.InitFromTag.capsule, not_a_capsule)
    nm = not_a_capsule.__class__.__name__
    self.assertEqual(
        str(ctx.exception),
        f"{nm}.as_absl_Status() call failed: AttributeError: '{nm}' object"
        f" has no attribute 'as_absl_Status'")

  @parameterized.parameters(None, '', 0)
  def test_init_from_capsule_correct_method_not_a_capsule(self, not_a_capsule):
    with self.assertRaises(ValueError) as ctx:
      status.Status(status.InitFromTag.capsule, NotACapsule(not_a_capsule))
    nm = not_a_capsule.__class__.__name__
    self.assertEqual(
        str(ctx.exception),
        f'NotACapsule.as_absl_Status() returned an object ({nm})'
        f' that is not a capsule.')

  @unittest.skipIf(
      _IS_FREE_THREADED,
      'b/595147483: status module does not yet declare Py_MOD_GIL_NOT_USED.',
  )
  def test_free_threaded_gil_remains_disabled(self):
    if _IS_FREE_THREADED:
      self.assertFalse(sys._is_gil_enabled())

  @unittest.skipIf(
      _IS_FREE_THREADED,
      'b/581331317: Status.OkStatus() initialization is not yet'
      ' free-threading safe.',
  )
  def test_concurrent_cold_start_ok_status(self):
    env = {**os.environ, _COLD_START_WORKER_ENV: '1'}
    cmd = _cold_start_command()
    for _ in range(_COLD_START_PROCESSES):
      result = subprocess.run(
          cmd,
          env=env,
          capture_output=True,
          text=True,
          timeout=_COLD_START_TIMEOUT_S,
          check=False,
      )
      self.assertEqual(
          result.returncode,
          0,
          msg=f'stdout:\n{result.stdout}\nstderr:\n{result.stderr}',
      )

  @unittest.skipIf(
      _IS_FREE_THREADED,
      'b/595147483: py::class_<absl::Status> is not free-threading safe under'
      ' concurrent mutation.',
  )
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
      # Capture worker thread exceptions to assert on the main thread.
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
      # Capture worker thread exceptions to assert on the main thread.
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

  @unittest.skipIf(
      _IS_FREE_THREADED,
      'b/595147483: py::class_<absl::Status> is not free-threading safe under'
      ' concurrent mutation.',
  )
  def test_concurrent_first_mutation_transition(self):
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
      # Capture worker thread exceptions to assert on the main thread.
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
      # Capture worker thread exceptions to assert on the main thread.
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

  @unittest.skip(
      'b/595147483: register_status_bindings.cc as_absl_Status() does not yet'
      ' retain self in the capsule context.'
  )
  def test_as_absl_status_keeps_temporary_owner_alive(self):
    temp = _TrackableStatus(
        status.StatusCode.RESOURCE_EXHAUSTED, 'temporary payload'
    )
    temp.SetPayload('type.googleapis.com/example.Payload', b'abc123')
    owner_ref = weakref.ref(temp)
    capsule = temp.as_absl_Status()
    del temp
    _gc_collect()
    self.assertIsNotNone(owner_ref())

    copied = status.Status(status.InitFromTag.capsule, capsule)
    self.assertEqual(copied.code(), status.StatusCode.RESOURCE_EXHAUSTED)
    self.assertEqual(copied.message(), 'temporary payload')
    self.assertEqual(
        copied.AllPayloads(),
        ((b'type.googleapis.com/example.Payload', b'abc123'),),
    )

    del capsule
    _gc_collect()
    self.assertIsNone(owner_ref())

  @unittest.skip(
      'b/595147483: register_status_bindings.cc as_absl_Status() does not yet'
      ' retain self in the capsule context.'
  )
  def test_duck_typed_as_absl_status_keeps_temporary_owner_alive(self):
    owner_refs: list[weakref.ReferenceType[_TrackableStatus]] = []

    class TempCapsuleDuck:

      def __init__(self, make_status):
        self._make_status = make_status

      def as_absl_Status(self):  # pylint: disable=invalid-name
        return self._make_status().as_absl_Status()

    def make_error():
      s = _TrackableStatus(
          status.StatusCode.RESOURCE_EXHAUSTED, 'temporary duck payload ' * 8
      )
      s.SetPayload('type.googleapis.com/example.Payload', b'xyz789')
      owner_refs.append(weakref.ref(s))
      return s

    err_duck = TempCapsuleDuck(make_error)
    ok_duck = TempCapsuleDuck(status.Status.OkStatus)

    capsule = err_duck.as_absl_Status()
    _gc_collect()
    self.assertIsNotNone(owner_refs[-1]())
    del capsule
    _gc_collect()
    self.assertIsNone(owner_refs[-1]())

    self.assertFalse(status.is_ok(err_duck))
    self.assertTrue(status.is_ok(ok_duck))
    self.assertEqual(make_error(), err_duck)
    self.assertNotEqual(status.Status.OkStatus(), err_duck)

    copied = status.Status(status.InitFromTag.capsule, err_duck)
    self.assertEqual(copied, make_error())
    _gc_collect()
    for owner_ref in owner_refs:
      self.assertIsNone(owner_ref())

  def test_module_reexecution_preserves_singleton_types(self):
    mod_name = status.__name__
    saved_module = sys.modules[mod_name]
    parent_name, _, attr_name = mod_name.rpartition('.')
    parent_pkg = sys.modules.get(parent_name) if parent_name else None
    sentinel = object()
    saved_parent_attr = (
        getattr(parent_pkg, attr_name, sentinel)
        if parent_pkg is not None
        else sentinel
    )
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
      if parent_pkg is not None:
        if saved_parent_attr is sentinel:
          if hasattr(parent_pkg, attr_name):
            delattr(parent_pkg, attr_name)
        else:
          setattr(parent_pkg, attr_name, saved_parent_attr)


class StatusNotOkTest(absltest.TestCase):

  def test_status_not_ok_subclass_str(self):
    error_status = status.internal_error('boom')
    exc = _CustomStatusNotOk(error_status)
    self.assertEqual(str(exc), 'custom:boom')
    self.assertEqual(exc.args, ('custom:boom',))

  def test_status_not_ok_gc_cycle(self):
    trackable_status = _TrackableStatus(status.StatusCode.INTERNAL, 'boom')
    status_weak = weakref.ref(trackable_status)
    holder = _KeepAliveHolder()
    holder_weak = weakref.ref(holder)

    cycle_exc = status.StatusNotOk(trackable_status)
    exc_weak = weakref.ref(cycle_exc)
    trackable_status.ref = cycle_exc
    setattr(cycle_exc, 'cycle_holder', holder)
    holder.ref = cycle_exc

    del trackable_status
    del holder
    del cycle_exc
    _gc_collect()
    self.assertIsNone(status_weak())
    self.assertIsNone(holder_weak())
    self.assertIsNone(exc_weak())

  def test_status_not_ok_clone_via_dict(self):
    original = status.StatusNotOk(status.unavailable_error('retry me'))
    cloned = BaseException.__new__(type(original), *original.args)
    cloned.__dict__.update(original.__dict__)
    self.assertEqual(cloned.status, original.status)
    self.assertEqual(cloned.code, original.code)
    self.assertEqual(cloned.message, 'retry me')

  def test_build_status_not_ok_enum(self):
    e = status.BuildStatusNotOk(status.StatusCode.INVALID_ARGUMENT, 'Msg enum.')
    self.assertEqual(e.status.code(), status.StatusCode.INVALID_ARGUMENT)
    self.assertEqual(e.code, int(status.StatusCode.INVALID_ARGUMENT))
    self.assertEqual(e.message, 'Msg enum.')

  def test_build_status_not_ok_int(self):
    with self.assertRaises(TypeError) as cm:
      status.BuildStatusNotOk(1, 'Msg int.')  # pyrefly: ignore[bad-argument-type]
    self.assertIn('incompatible function arguments', str(cm.exception))

  def test_eq(self):
    sa1 = status.BuildStatusNotOk(status.StatusCode.UNKNOWN, 'sa')
    sa2 = status.BuildStatusNotOk(status.StatusCode.UNKNOWN, 'sa')
    sb = status.BuildStatusNotOk(status.StatusCode.UNKNOWN, 'sb')
    self.assertTrue(bool(sa1 == sa1))  # pylint: disable=comparison-with-itself
    self.assertTrue(bool(sa1 == sa2))
    self.assertFalse(bool(sa1 == sb))
    self.assertFalse(bool(sa1 == 'x'))
    self.assertFalse(bool('x' == sa1))

  def test_pickle(self):
    orig = status.BuildStatusNotOk(status.StatusCode.UNKNOWN, 'Cabbage')
    ser = pickle.dumps(orig)
    deser = pickle.loads(ser)
    self.assertEqual(deser.message, 'Cabbage')
    self.assertEqual(deser, orig)
    self.assertIs(deser.__class__, orig.__class__)


if __name__ == '__main__':
  if os.environ.get(_COLD_START_WORKER_ENV) == '1':
    _cold_start_ok_status_worker(_COLD_START_THREADS)
  else:
    absltest.main()
