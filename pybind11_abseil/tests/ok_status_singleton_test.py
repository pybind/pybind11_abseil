# Copyright (c) 2019-2022 The Pybind Development Team. All rights reserved.
#
# All rights reserved. Use of this source code is governed by a
# BSD-style license that can be found in the LICENSE file.

import os
import sys
import sysconfig

from absl.testing import absltest

from pybind11_abseil import ok_status_singleton


class OkStatusSingletonTest(absltest.TestCase):

  def test_singleton(self):
    cap = ok_status_singleton.OkStatusSingleton()
    if 'pybind11_abseil.status' in sys.modules:  # OSS
      expected_repr_cap = '<pybind11_abseil.status.Status object at 0x'
    else:
      expected_repr_cap = '<capsule object "::absl::Status" at 0x'
    self.assertStartsWith(repr(cap), expected_repr_cap)

  def test_free_threaded_gil_remains_disabled(self):
    if (
        sysconfig.get_config_var('Py_GIL_DISABLED')
        and os.environ.get('PYTHON_GIL') != '1'
    ):
      self.assertFalse(sys._is_gil_enabled())


if __name__ == '__main__':
  absltest.main()
