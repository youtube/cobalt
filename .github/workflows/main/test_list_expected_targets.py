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
"""Tests for .github/workflows/main/list_expected_targets.py."""

import contextlib
import io
import os
import runpy
import sys
import tempfile
import unittest
from unittest import mock

sys.path.append(os.path.dirname(__file__))

import list_expected_targets  # pylint: disable=wrong-import-position


class ListExpectedTargetsTest(unittest.TestCase):
  """Tests for list_expected_targets."""

  def _run(self, expected_json, browser_result, filters):
    with tempfile.TemporaryDirectory() as tmpdir:
      filter_dir = os.path.join(tmpdir, 'filters')
      os.makedirs(filter_dir)
      for name, content in filters.items():
        with open(
            os.path.join(filter_dir, name), 'w',
            encoding='utf-8') as filter_file:
          filter_file.write(content)
      output_path = os.path.join(tmpdir, 'github_output')
      with open(output_path, 'w', encoding='utf-8') as output_file:
        output_file.write('existing=1\n')
      env = {
          'EXPECTED_TESTS_JSON': expected_json,
          'BROWSER_TEST_RESULT': browser_result,
          'BROWSER_TEST_TARGETS_JSON': '["cb:cobalt_browsertests"]',
          'NUM_GTEST_SHARDS': '4',
          'FILTER_DIR': filter_dir,
          'GITHUB_OUTPUT': output_path,
      }
      stdout = io.StringIO()
      script = os.path.abspath(list_expected_targets.__file__)
      with mock.patch.dict(os.environ, env, clear=True):
        with contextlib.redirect_stdout(stdout), self.assertRaises(
            SystemExit) as ctx:
          runpy.run_path(script, run_name='__main__')
      self.assertEqual(ctx.exception.code, 0)
      with open(output_path, 'r', encoding='utf-8') as output_file:
        return stdout.getvalue(), output_file.read()

  def test_mixed_targets_filters_and_browser_failure(self):
    tests = ('[{"target":"a:g","test_type":"gtest","required":true},'
             '{"target":"a:j","test_type":"junit","required":true},'
             '{"target":"x","test_type":"gtest","shards":2,"required":true},'
             '{"target":"a:b:c","test_type":"e2e_test","required":false},'
             '{"target":"a:d","test_type":"gtest","required":true}]')
    filters = {
        'g_filter.json': '{"tests_to_run":["S.T"]}',
        'j_filter.json': '{"failing_tests":["S.F"]}',
        'd_filter.json': '{"failing_tests":["*"]}',
    }
    stdout, output = self._run(tests, 'failure', filters)
    self.assertEqual(stdout, 'd was skipped due to test filter.\n')
    self.assertEqual(
        output,
        'existing=1\nnum_results=12\ntargets<<EOF\n'
        'g 4 true\nj 4 true\nx 2 true\nb:c 1 false\n'
        'cobalt_browsertests 1 true\nEOF\n',
    )

  def test_all_filtered_omits_targets_and_skips_browser(self):
    tests = '[{"target":"a:d","test_type":"gtest","required":true}]'
    filters = {'d_filter.json': '{"failing_tests":["*"]}'}
    stdout, output = self._run(tests, 'skipped', filters)
    self.assertEqual(stdout, 'd was skipped due to test filter.\n')
    self.assertEqual(output, 'existing=1\nnum_results=0\n')

  def test_browser_success_empty_expected(self):
    stdout, output = self._run('[]', 'success', {})
    self.assertEqual(stdout, '')
    self.assertEqual(
        output,
        'existing=1\nnum_results=1\ntargets<<EOF\n'
        'cobalt_browsertests 1 true\nEOF\n',
    )

  def test_browser_filtered_out(self):
    filters = {'cobalt_browsertests_filter.json': '{"failing_tests":["*"]}'}
    stdout, output = self._run('[]', 'success', filters)
    self.assertEqual(stdout,
                     'cobalt_browsertests was skipped due to test filter.\n')
    self.assertEqual(output, 'existing=1\nnum_results=0\n')


if __name__ == '__main__':
  unittest.main()
