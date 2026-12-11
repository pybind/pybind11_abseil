# Copyright (c) 2019-2022 The Pybind Development Team. All rights reserved.
#
# All rights reserved. Use of this source code is governed by a
# BSD-style license that can be found in the LICENSE file.

import os
import subprocess
import sys
import sysconfig
import threading
import unittest

from absl.testing import absltest

from pybind11_abseil import ok_status_singleton

_IS_FREE_THREADED = bool(
    sysconfig.get_config_var('Py_GIL_DISABLED')
    and os.environ.get('PYTHON_GIL') != '1'
)
_COLD_START_WORKER_ENV = 'PYBIND11_ABSEIL_COLD_START_SINGLETON_WORKER'
_COLD_START_THREADS = 8
_COLD_START_PROCESSES = 4
_COLD_START_TIMEOUT_S = 30


def _cold_start_command() -> list[str]:
  if sys.executable and sys.argv[0].endswith('.py'):
    return [sys.executable, os.path.abspath(__file__)]
  return [sys.argv[0]]


def _expected_singleton_repr_prefix() -> str:
  if 'pybind11_abseil.status' in sys.modules:  # OSS
    return '<pybind11_abseil.status.Status object at 0x'
  return '<capsule object "::absl::Status" at 0x'


def _cold_start_ok_status_singleton_worker(num_threads: int) -> None:
  barrier = threading.Barrier(num_threads)
  results: list[object] = [None] * num_threads
  errors: list[Exception] = []

  def caller(index: int) -> None:
    try:
      barrier.wait()
      results[index] = ok_status_singleton.OkStatusSingleton()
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
  if first is None or not all(cap is first for cap in results):
    raise AssertionError(
        'Concurrent OkStatusSingleton() calls did not return the same object:'
        f' {results!r}'
    )
  expected_prefix = _expected_singleton_repr_prefix()
  if not repr(first).startswith(expected_prefix):
    raise AssertionError(
        f'Unexpected singleton repr {repr(first)!r}; expected prefix'
        f' {expected_prefix!r}'
    )
  if _IS_FREE_THREADED and sys._is_gil_enabled():
    raise AssertionError(
        'GIL was re-enabled during concurrent cold-start singleton test.'
    )


class OkStatusSingletonTest(absltest.TestCase):

  def test_singleton(self):
    cap = ok_status_singleton.OkStatusSingleton()
    self.assertStartsWith(repr(cap), _expected_singleton_repr_prefix())

  @unittest.skipIf(
      _IS_FREE_THREADED,
      'b/581331317: ok_status_singleton does not yet declare'
      ' Py_MOD_GIL_NOT_USED.',
  )
  def test_free_threaded_gil_remains_disabled(self):
    if _IS_FREE_THREADED:
      self.assertFalse(sys._is_gil_enabled())

  @unittest.skip(
      'b/581331317: OkStatusSingleton() initialization races when'
      ' PyImport_ImportModule releases the GIL or under free-threading.'
  )
  def test_concurrent_cold_start_singleton(self):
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


if __name__ == '__main__':
  if os.environ.get(_COLD_START_WORKER_ENV) == '1':
    _cold_start_ok_status_singleton_worker(_COLD_START_THREADS)
  else:
    absltest.main()
