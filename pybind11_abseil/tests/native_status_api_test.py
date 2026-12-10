import gc
import sys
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


class _KeepAliveHolder:
  """Helper object for testing keep_alive lifetime."""

  def __init__(self):
    self.ref = None


class NativeStatusApiTest(parameterized.TestCase):

  def test_cold_import_ok_status_singleton(self):
    self.assertFalse(_STATUS_IMPORTED_BEFORE_COLD_CALL)
    self.assertTrue(_COLD_IMPORT_OK_SINGLETON.ok())
    self.assertIs(_COLD_IMPORT_OK_SINGLETON, status.Status.OkStatus())

  def test_is_status(self):
    class _StatusSubclass(status.Status):
      pass

    ok_status = status.Status()
    error_status = status.internal_error('boom')
    subclass_status = _StatusSubclass()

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

  def test_copy_status_duck_typed_temporary_owner(self):
    class _TempCapsuleDuck:

      def as_absl_Status(self):  # pylint: disable=invalid-name
        s = status.resource_exhausted_error('temporary duck payload ' * 8)
        s.SetPayload('type.googleapis.com/example.Payload', b'xyz789')
        return s.as_absl_Status()

    copied = api.copy_status(_TempCapsuleDuck(), True)
    self.assertEqual(copied.code(), status.StatusCode.RESOURCE_EXHAUSTED)
    self.assertEqual(copied.message(), 'temporary duck payload ' * 8)
    self.assertEqual(
        copied.AllPayloads(),
        ((b'type.googleapis.com/example.Payload', b'xyz789'),),
    )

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

  def test_keep_alive_retains_owner_until_borrowed_released(self):
    holder = _KeepAliveHolder()
    holder_weak = weakref.ref(holder)
    borrowed = api.make_const_borrowed(holder)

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


if __name__ == '__main__':
  absltest.main()
