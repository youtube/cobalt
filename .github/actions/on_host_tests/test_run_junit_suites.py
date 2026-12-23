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
"""Unit tests for run_junit_suites."""

import argparse
import io
import os
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import run_junit_suites


class RunJUnitSuitesTest(unittest.TestCase):

  def _make_args(self, test_output: str, filter_dir: str = '/filters'):
    return argparse.Namespace(
        test_executables_json='[]',
        filter_dir=filter_dir,
        shard_index='0',
        test_output=test_output,
    )

  def test_parse_executables_mixed(self):
    raw = '["out/a/run_foo", {"target": "out/b/run_bar"}]'
    self.assertEqual(
        run_junit_suites.parse_executables(raw),
        ['out/a/run_foo', 'out/b/run_bar'],
    )

  def test_parse_executables_invalid_raises(self):
    with self.assertRaises(ValueError):
      run_junit_suites.parse_executables('')

  def test_suite_name_variants(self):
    cases = [
        ('out/android-arm_devel/bin/run_cobalt_coat_junit_tests',
         'cobalt_coat_junit_tests'),
        ('out/x/lbl:run_a.b', 'a.b'),
        ('out/x/plain_junit_tests', 'plain_junit_tests'),
    ]
    for path, expected in cases:
      with self.subTest(path=path):
        self.assertEqual(run_junit_suites.suite_name(path), expected)

  def test_get_test_filter(self):
    completed = subprocess.CompletedProcess(
        args=[], returncode=0, stdout=' -* \n')
    with mock.patch.object(
        run_junit_suites.subprocess, 'run', return_value=completed) as mock_run:
      result = run_junit_suites.get_test_filter('/filters', 'coat_junit_tests',
                                                '0')
    self.assertEqual(result, '-*')
    mock_run.assert_called_once_with(
        [
            sys.executable, run_junit_suites.TEST_FILTER_SCRIPT, '--filter-dir',
            '/filters', '--target', 'coat_junit_tests', '--shard', '0'
        ],
        check=True,
        stdout=subprocess.PIPE,
        text=True,
    )

  def test_write_skipped_result(self):
    with tempfile.TemporaryDirectory() as tmp:
      log_path = os.path.join(tmp, 'suite_log.txt')
      xml_path = os.path.join(tmp, 'suite_result.xml')
      run_junit_suites.write_skipped_result(log_path, xml_path)
      with open(log_path, 'rb') as f:
        self.assertEqual(f.read(), b'Skipped due to test filter.\n')
      with open(xml_path, 'rb') as f:
        self.assertEqual(
            f.read(),
            b'<?xml version="1.0" encoding="UTF-8"?>\n'
            b'<testsuites tests="0" failures="0" errors="0" time="0">'
            b'</testsuites>\n',
        )

  def test_run_and_tee(self):
    with tempfile.TemporaryDirectory() as tmp:
      log_path = os.path.join(tmp, 'tee_log.txt')
      buf = io.BytesIO()
      fake_stdout = io.TextIOWrapper(buf, encoding='utf-8')
      cmd = [
          sys.executable,
          '-c',
          'import sys; sys.stdout.write("jout\\n"); sys.stdout.flush(); '
          'sys.stderr.write("jerr\\n"); sys.exit(2)',
      ]
      with mock.patch.object(sys, 'stdout', fake_stdout):
        code = run_junit_suites.run_and_tee(cmd, log_path)
      self.assertEqual(code, 2)
      with open(log_path, 'rb') as f:
        self.assertEqual(f.read(), b'jout\njerr\n')
      captured = buf.getvalue()
      self.assertIn(b'+ ', captured)
      self.assertTrue(captured.endswith(b'jout\njerr\n'))

  def test_run_suite_skip(self):
    with tempfile.TemporaryDirectory() as tmp:
      args = self._make_args(tmp)
      with mock.patch.object(
          run_junit_suites, 'get_test_filter', return_value='-*'), \
          mock.patch.object(run_junit_suites, 'run_and_tee') as mock_tee:
        ok = run_junit_suites.run_suite('out/bin/run_coat_junit', args)
      self.assertTrue(ok)
      mock_tee.assert_not_called()
      self.assertTrue(os.path.isfile(os.path.join(tmp, 'coat_junit_log.txt')))
      self.assertTrue(
          os.path.isfile(os.path.join(tmp, 'coat_junit_result.xml')))

  def test_run_suite_json_present_converts(self):
    for exit_code, expected_ok in ((0, True), (1, False)):
      with self.subTest(exit_code=exit_code), \
          tempfile.TemporaryDirectory() as tmp:
        args = self._make_args(tmp)
        json_path = os.path.join(tmp, 'coat_junit_result.json')
        xml_path = os.path.join(tmp, 'coat_junit_result.xml')
        log_path = os.path.join(tmp, 'coat_junit_log.txt')

        def _fake_tee(unused_cmd, unused_log, path=json_path, rc=exit_code):
          with open(path, 'w', encoding='utf-8') as f:
            f.write('{}')
          return rc

        with mock.patch.object(
            run_junit_suites, 'get_test_filter', return_value='*'), \
            mock.patch.object(
                run_junit_suites, 'run_and_tee',
                side_effect=_fake_tee) as mock_tee, \
            mock.patch.object(run_junit_suites.subprocess, 'run') as mock_run:
          ok = run_junit_suites.run_suite('out/bin/run_coat_junit', args)
        self.assertEqual(ok, expected_ok)
        mock_tee.assert_called_once_with(
            [
                'stdbuf',
                '-i0',
                '-o0',
                '-e0',
                './out/bin/run_coat_junit',
                f'--json-results-file={json_path}',
            ],
            log_path,
        )
        mock_run.assert_called_once_with(
            [
                sys.executable, run_junit_suites.JSON_TO_XML_SCRIPT, json_path,
                xml_path
            ],
            check=True,
        )

  def test_run_suite_no_json_with_log_runs_crash_report(self):
    with tempfile.TemporaryDirectory() as tmp:
      args = self._make_args(tmp)
      log_path = os.path.join(tmp, 'coat_junit_log.txt')
      xml_path = os.path.join(tmp, 'coat_junit_result.xml')

      def _fake_tee(unused_cmd, path):
        with open(path, 'w', encoding='utf-8') as f:
          f.write('segfault\n')
        return 139

      with mock.patch.object(
          run_junit_suites, 'get_test_filter', return_value='*'), \
          mock.patch.object(
              run_junit_suites, 'run_and_tee', side_effect=_fake_tee), \
          mock.patch.object(run_junit_suites.subprocess, 'run') as mock_run:
        ok = run_junit_suites.run_suite('out/bin/run_coat_junit', args)
      self.assertFalse(ok)
      mock_run.assert_called_once_with(
          [
              sys.executable, run_junit_suites.CRASH_REPORT_SCRIPT, log_path,
              xml_path
          ],
          check=True,
      )

  def test_main_with_failures(self):
    stdout = io.StringIO()
    with mock.patch.object(
        run_junit_suites, 'run_suite', side_effect=[True, False]), \
        mock.patch.object(sys, 'stdout', stdout):
      rc = run_junit_suites.main([
          '--test-executables-json=["out/run_ok_suite", "out/run_bad_suite"]',
          '--filter-dir=/filters',
          '--shard-index=0',
          '--test-output=/out',
      ])
    self.assertEqual(rc, 1)
    self.assertEqual(
        stdout.getvalue(),
        'Finished running JUnit tests...\nTest suites failed: bad_suite\n',
    )

  def test_main_all_pass(self):
    stdout = io.StringIO()
    with mock.patch.object(run_junit_suites, 'run_suite', return_value=True), \
        mock.patch.object(sys, 'stdout', stdout):
      rc = run_junit_suites.main([
          '--test-executables-json=["out/run_ok_suite"]',
          '--filter-dir=/filters',
          '--shard-index=0',
          '--test-output=/out',
      ])
    self.assertEqual(rc, 0)
    self.assertEqual(stdout.getvalue(), 'Finished running JUnit tests...\n')

  def test_entrypoint_main(self):
    script = os.path.abspath(run_junit_suites.__file__)
    with tempfile.TemporaryDirectory() as tmp:
      argv = [
          script,
          '--test-executables-json=[]',
          f'--filter-dir={tmp}',
          '--shard-index=0',
          f'--test-output={tmp}',
      ]
      with mock.patch.object(sys, 'argv', argv), \
          self.assertRaises(SystemExit) as cm:
        runpy.run_path(script, run_name='__main__')
    self.assertEqual(cm.exception.code, 0)


if __name__ == '__main__':
  unittest.main()
