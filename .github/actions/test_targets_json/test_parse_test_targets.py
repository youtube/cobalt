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

import json
import os
import pathlib
import runpy
import tempfile
import unittest
from unittest import mock

_SCRIPT = pathlib.Path(__file__).resolve().with_name('parse_test_targets.py')

_TEST_TARGETS_JSON = """[
  {"comment": "metadata only"},
  {"test_type": "gtest", "runs_on": "host", "target": "//base:é_tests",
   "executable": "é_tests", "shards": 2},
  {"test_type": "gtest", "runs_on": "device", "internal_target": "x:smoke"},
  {"test_type": "junit", "runs_on": "device", "executable": "junit_runner"}
]"""


class ParseTestTargetsTest(unittest.TestCase):

  def _run(self, payload=_TEST_TARGETS_JSON, **extra_env):
    with tempfile.TemporaryDirectory() as temp_dir:
      tmp = pathlib.Path(temp_dir)
      json_path = tmp / 'test_targets.json'
      output_path = tmp / 'github_output'
      json_path.write_text(payload, encoding='utf-8')
      output_path.write_text('existing=1\n', encoding='utf-8')
      env = {
          'JSON_FILE': str(json_path),
          'GITHUB_OUTPUT': str(output_path),
          **extra_env,
      }
      with mock.patch.dict(os.environ, env, clear=True):
        runpy.run_path(str(_SCRIPT), run_name='__main__')
      return output_path.read_text(encoding='utf-8')

  def test_unfiltered_with_omitted_optional_env_vars(self):
    self.assertEqual(
        self._run(), 'existing=1\n'
        'test_targets_json=["//base:é_tests","x:smoke"]\n'
        'test_targets_count=2\n'
        'test_target_configs_json=['
        '{"test_type":"gtest","runs_on":"host","target":"//base:é_tests",'
        '"executable":"é_tests","shards":2},'
        '{"test_type":"gtest","runs_on":"device","target":"x:smoke"}]\n'
        'test_executables_json=["é_tests","junit_runner"]\n')

  def test_filters(self):
    cases = [
        ('gtest', '', ['//base:é_tests', 'x:smoke'], ['é_tests']),
        ('', 'device', ['x:smoke'], ['junit_runner']),
        ('gtest', 'device', ['x:smoke'], []),
        ('webtest', 'host', [], []),
    ]
    for test_type, runs_on, targets, executables in cases:
      with self.subTest(test_type=test_type, runs_on=runs_on):
        output = self._run(TEST_TYPE=test_type, RUNS_ON=runs_on)
        parsed = dict(line.split('=', 1) for line in output.splitlines())
        self.assertEqual(json.loads(parsed['test_targets_json']), targets)
        self.assertEqual(int(parsed['test_targets_count']), len(targets))
        self.assertEqual(
            json.loads(parsed['test_executables_json']), executables)

  def test_jq_fallback_and_falsy_values(self):
    payload = ('[{"a":1,"target":false,"internal_target":"fb","b":2},'
               '{"target":"","internal_target":"skip","executable":false},'
               '{"target":0,"internal_target":"skip","executable":null},'
               '{"target":false},{"internal_target":false}]')
    self.assertEqual(
        self._run(payload), 'existing=1\n'
        'test_targets_json=["fb","",0,false]\n'
        'test_targets_count=4\n'
        'test_target_configs_json=['
        '{"a":1,"target":"fb","b":2},'
        '{"target":"","executable":false},'
        '{"target":0,"executable":null},'
        '{"target":false}]\n'
        'test_executables_json=[false]\n')

  def test_import_does_not_execute_main(self):
    with mock.patch.dict(os.environ, {}, clear=True):
      self.assertIn('parse_test_targets', runpy.run_path(str(_SCRIPT)))


if __name__ == '__main__':
  unittest.main()
