# Copyright 2026 The Cobalt Authors. All Rights Reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
"""Unit tests for parse_test_targets."""

import io
import os
import pathlib
import runpy
import sys
import tempfile
import unittest
from unittest import mock

import parse_test_targets

_TEST_TARGETS_JSON = """[
  {"comment": "missing target"},
  {"target": null, "runs_on": "host", "test_type": "gtest"},
  {"target": "h_gt1", "runs_on": "host", "test_type": "gtest"},
  {"target": "h_ju", "runs_on": "host", "test_type": "junit"},
  {"target": "h_ot", "runs_on": "host", "test_type": "other"},
  {"target": "d_gt1", "runs_on": "device", "test_type": "gtest"},
  {"target": "d_ju", "runs_on": "device", "test_type": "junit"},
  {"target": "d_browsertest", "runs_on": "device", "test_type": "gtest"},
  {"target": "d_browsertests", "runs_on": "device", "test_type": "gtest"},
  {"target": "h_browsertests", "runs_on": "host", "test_type": "gtest"},
  {"target": "d_bt", "runs_on": "device", "test_type": "browsertest"},
  {"target": "h_wt", "runs_on": "host", "test_type": "webtest"},
  {"target": "u_bt", "test_type": "browsertest"},
  {"target": "", "runs_on": "host", "test_type": "gtest"}
]"""


class ParseTestTargetsTest(unittest.TestCase):

  def test_parse_targets_empty(self):
    self.assertEqual(
        parse_test_targets.parse_targets([]),
        {
            'host_targets': '',
            'device_gtest_targets': '',
            'browser_web_targets': '',
        },
    )

  def test_cli_prints_and_appends_github_output(self):
    expected = ('host_targets=h_gt1,h_ju,h_browsertests,\n'
                'device_gtest_targets=d_gt1,d_browsertest\n'
                'browser_web_targets='
                'd_browsertests,h_browsertests,d_bt,h_wt,u_bt\n')
    with tempfile.TemporaryDirectory() as temp_dir:
      tmp = pathlib.Path(temp_dir)
      json_path, output_path = tmp / 'targets.json', tmp / 'github_output'
      json_path.write_text(_TEST_TARGETS_JSON, encoding='utf-8')
      output_path.write_text('existing=1\n', encoding='utf-8')
      with mock.patch.dict(os.environ, {'GITHUB_OUTPUT': str(output_path)}), \
          mock.patch.object(sys, 'argv', ['prog', str(json_path)]), \
          mock.patch('sys.stdout', new_callable=io.StringIO) as stdout:
        runpy.run_path(parse_test_targets.__file__, run_name='__main__')
      self.assertEqual(stdout.getvalue(), expected)
      self.assertEqual(
          output_path.read_text(encoding='utf-8'), 'existing=1\n' + expected)


if __name__ == '__main__':
  unittest.main()
