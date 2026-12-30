#!/usr/bin/env python3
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
"""Tests for generate_retry_filter."""

import contextlib
import io
import json
import pathlib
import runpy
import shutil
import tempfile
import unittest
from unittest import mock

import generate_retry_filter

_SKIP_ALL = {'failing_tests': ['*'], 'tests_to_run': []}


def _run_only(*tests):
  return {'failing_tests': [], 'tests_to_run': list(tests)}


def _junit(*failing_tests):
  failures = ''.join(f'<testcase name="{name}"><failure/></testcase>'
                     for name in failing_tests)
  return ('<testsuites><testsuite name="S"><testcase name="Ok"/>'
          f'{failures}</testsuite></testsuites>')


def _write_text(path, content):
  path.parent.mkdir(parents=True, exist_ok=True)
  with open(path, 'w', encoding='utf-8', newline='') as test_file:
    test_file.write(content)


class GenerateRetryFilterTest(unittest.TestCase):
  """Tests for generate_retry_filter."""

  def setUp(self):
    self.temp_root = pathlib.Path(tempfile.mkdtemp())
    self.addCleanup(shutil.rmtree, self.temp_root)
    self.results_dir = self.temp_root / 'results'
    self.filter_dir = self.temp_root / 'retry_filters_artifact'

  def _write(self, rel_path, content):
    _write_text(self.results_dir / rel_path, content)

  def _argv(self, targets):
    return [
        f'--targets={targets}',
        f'--results-dir={self.results_dir}',
        f'--filter-dir={self.filter_dir}',
    ]

  def _generate(self, targets):
    """Runs the CLI and returns the written filters as {filename: filter}."""
    self.assertEqual(generate_retry_filter.main(self._argv(targets)), 0)
    return {
        path.name: json.loads(path.read_text(encoding='utf-8'))
        for path in self.filter_dir.iterdir()
    }

  def test_resets_existing_filter_dir_and_skips_blank_lines(self):
    self.assertEqual(self._generate(''), {})
    _write_text(self.filter_dir / 'stale_filter.json', '{}')
    self.assertEqual(self._generate('\n   \t\nmy_target success\n'), {})
    shutil.rmtree(self.filter_dir)
    _write_text(self.filter_dir, 'not a dir')
    self.assertEqual(self._generate(''), {})
    stale_target = self.temp_root / 'stale_dir'
    _write_text(stale_target / 'keep.txt', 'keep')
    shutil.rmtree(self.filter_dir)
    self.filter_dir.symlink_to(stale_target)
    self.assertEqual(self._generate(''), {})
    self.assertTrue((stale_target / 'keep.txt').is_file())
    shutil.rmtree(self.filter_dir)
    self.filter_dir.symlink_to(self.temp_root / 'missing_target')
    self.assertEqual(self._generate(''), {})

  def test_unsharded_failures_are_deduplicated_sorted_and_utf8(self):
    self._write('sub/sub:my_target_a.xml', _junit('Z_café', 'M_mid', 'K_3'))
    self._write(
        'sub:my_target_b.xml',
        _junit('Z_café', 'X_4', 'B_2', 'A_first').replace('failure', 'error'))
    self._write('other_sub:my_target.xml', _junit('Ignored'))
    self.assertEqual(
        self._generate('sub:my_target failure'), {
            'sub:my_target_filter.json':
                _run_only('S.A_first', 'S.B_2', 'S.K_3', 'S.M_mid', 'S.X_4',
                          'S.Z_café')
        })
    self.assertEqual(
        (self.filter_dir / 'sub:my_target_filter.json').read_bytes().decode(),
        '{\n  "failing_tests": [],\n  "tests_to_run": [\n'
        '    "S.A_first",\n    "S.B_2",\n    "S.K_3",\n'
        '    "S.M_mid",\n    "S.X_4",\n    "S.Z_café"\n  ]\n}\n')

  def test_target_is_matched_literally_with_leading_dash(self):
    self.results_dir = self.temp_root / 'res_[1]'
    self._write('-dash[0]_tests.xml', _junit())
    self._write('-dash0_tests.xml', _junit('WrongMatch'))
    self.assertEqual(
        self._generate('-dash[0] success'), {'-dash[0]_filter.json': _SKIP_ALL})

  def test_unsharded_without_failures_depends_on_outcome(self):
    self._write('my_target.xml', _junit())
    self.assertEqual(
        self._generate('my_target success'),
        {'my_target_filter.json': _SKIP_ALL})
    self.assertEqual(self._generate('my_target failure'), {})
    self.assertEqual(self._generate('my_target success\r'), {})

  def test_multi_target_skips_missing_and_aggregates_without_clobbering(self):
    self._write('alpha.xml', _junit('FailA'))
    self._write('gamma.xml', _junit())
    self._write('solo.xml', _junit())
    self.assertEqual(
        self._generate(
            'alpha   failure \r\n\r\nmissing success\nsolo\n  gamma\tsuccess  '
        ), {
            'alpha_filter.json': _run_only('S.FailA'),
            'gamma_filter.json': _SKIP_ALL,
        })

  def test_crash_marker_and_corrupt_xml_suppress_filter(self):
    self._write('crashed.xml', _junit('F'))
    self._write('crashed.crash', 'S.F\n')
    self._write('ok_dir.xml', _junit())
    (self.results_dir / 'ok_dir.crash').mkdir()
    self._write('truncated.xml', '<testsuites><testsuite>')
    self._write('bad_enc.xml',
                '<?xml version="1.0" encoding="bogus-enc-999"?><testsuites/>')
    self._write('multibyte.xml',
                '<?xml version="1.0" encoding="shift_jis"?><testsuites/>')
    (self.results_dir / 'dir_xml.xml').mkdir()
    self.assertEqual(
        self._generate('crashed success\nok_dir success'),
        {'ok_dir_filter.json': _SKIP_ALL})
    for target in ('truncated', 'bad_enc', 'multibyte', 'dir_xml'):
      stderr = io.StringIO()
      with contextlib.redirect_stderr(stderr):
        self.assertEqual(self._generate(f'{target} success'), {})
      self.assertIn('Failed to parse JUnit XML', stderr.getvalue())

  def test_sharded_writes_target_filter_only_on_success(self):
    self._write('shard_00/app_test.xml', _junit())
    self._write('shard_1/app_test.xml', _junit('Fail'))
    self._write('myshard_9/app_test.xml', _junit())
    self._write('shard_9x/app_test.xml', _junit())
    shard_filters = {
        'app_test_00_filter.json': _SKIP_ALL,
        'app_test_1_filter.json': _run_only('S.Fail'),
    }
    self.assertEqual(self._generate('app_test failure'), shard_filters)
    self.assertEqual(
        self._generate('app_test success'), {
            **shard_filters,
            'app_test_filter.json': _run_only('S.Fail'),
        })

  def test_sharded_sorted_order_and_non_first_crash_aggregation(self):
    self._write('shard_0/app_a.xml', _junit('F1'))
    self._write('shard_0/app_b.xml', _junit())
    self._write('shard_1/app_c.xml', _junit())
    self._write('shard_1/app_c.crash', 'S.Crash\n')
    self._write('shard_2/app_d.xml', _junit())
    self.assertEqual(
        self._generate('app success'), {
            'app_0_filter.json': _SKIP_ALL,
            'app_2_filter.json': _SKIP_ALL,
        })

  def test_script_entrypoint(self):
    script = generate_retry_filter.__file__
    with mock.patch('sys.argv', [script] + self._argv('none success')):
      with self.assertRaises(SystemExit) as raised:
        runpy.run_path(script, run_name='__main__')
    self.assertEqual(raised.exception.code, 0)


if __name__ == '__main__':
  unittest.main()
