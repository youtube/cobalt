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
"""Unit tests for run_gtest_suites."""

import argparse
import io
import os
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import run_gtest_suites


class RunGTestSuitesTest(unittest.TestCase):

  def _make_args(self, test_output: str, filter_dir: str = '/filters'):
    return argparse.Namespace(
        test_executables_json='[]',
        filter_dir=filter_dir,
        shard_index='1',
        total_shards='4',
        test_output=test_output,
        xvfb_server_args='-screen 0 1920x1080x24i',
    )

  def test_parse_executables_mixed(self):
    raw = '["out/a/foo_test", {"target": "out/b/bar_test"}]'
    self.assertEqual(
        run_gtest_suites.parse_executables(raw),
        ['out/a/foo_test', 'out/b/bar_test'],
    )

  def test_parse_executables_invalid_raises(self):
    with self.assertRaises(ValueError):
      run_gtest_suites.parse_executables('')

  def test_executable_name_variants(self):
    cases = [
        ('out/linux-x64x11_devel/base_unittests', 'base_unittests'),
        ('out/evergreen-x64_devel/base_perftests_loader.py',
         'base_perftests_loader'),
        ('out/x/base:base_unittests', 'base_unittests'),
        ('out/x/run_foo', 'run_foo'),
    ]
    for path, expected in cases:
      with self.subTest(path=path):
        self.assertEqual(run_gtest_suites.executable_name(path), expected)

  def test_get_test_filter(self):
    completed = subprocess.CompletedProcess(
        args=[], returncode=0, stdout='TestA.*\n')
    with mock.patch.object(
        run_gtest_suites.subprocess, 'run', return_value=completed) as mock_run:
      result = run_gtest_suites.get_test_filter('/filters', 'base_unittests',
                                                '0')
    self.assertEqual(result, 'TestA.*')
    mock_run.assert_called_once_with(
        [
            sys.executable, run_gtest_suites.TEST_FILTER_SCRIPT, '--filter-dir',
            '/filters', '--target', 'base_unittests', '--shard', '0'
        ],
        check=True,
        stdout=subprocess.PIPE,
        text=True,
    )

  def test_resolve_entrypoint(self):
    with tempfile.TemporaryDirectory() as tmp:
      orig_cwd = os.getcwd()
      os.chdir(tmp)
      try:
        os.makedirs('out/bin')
        wrapper = 'out/bin/run_foo_test'
        with open(wrapper, 'w', encoding='utf-8') as f:
          f.write('#!/bin/sh\n')
        os.chmod(wrapper, 0o755)
        self.assertEqual(
            run_gtest_suites.resolve_entrypoint('out/foo_test', 'foo_test'),
            './out/bin/run_foo_test',
        )
        os.chmod(wrapper, 0o644)
        self.assertEqual(
            run_gtest_suites.resolve_entrypoint('out/foo_test', 'foo_test'),
            './out/foo_test',
        )
        self.assertEqual(
            run_gtest_suites.resolve_entrypoint('out/bar_test', 'bar_test'),
            './out/bar_test',
        )
      finally:
        os.chdir(orig_cwd)

  def test_write_skipped_result(self):
    with tempfile.TemporaryDirectory() as tmp:
      log_path = os.path.join(tmp, 'foo_log.txt')
      xml_path = os.path.join(tmp, 'foo_result.xml')
      run_gtest_suites.write_skipped_result(log_path, xml_path)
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
          'import sys; sys.stdout.write("out\\n"); sys.stdout.flush(); '
          'sys.stderr.write("err\\n"); sys.exit(3)',
      ]
      with mock.patch.object(sys, 'stdout', fake_stdout):
        code = run_gtest_suites.run_and_tee(cmd, log_path)
      self.assertEqual(code, 3)
      with open(log_path, 'rb') as f:
        log_bytes = f.read()
      self.assertEqual(log_bytes, b'out\nerr\n')
      captured = buf.getvalue()
      self.assertIn(b'+ ', captured)
      self.assertTrue(captured.endswith(b'out\nerr\n'))

  def test_run_suite_skip(self):
    with tempfile.TemporaryDirectory() as tmp:
      args = self._make_args(tmp)
      with mock.patch.object(
          run_gtest_suites, 'get_test_filter', return_value='-*'), \
          mock.patch.object(run_gtest_suites, 'run_and_tee') as mock_tee:
        ok = run_gtest_suites.run_suite('out/run_foo_test', args)
      self.assertTrue(ok)
      mock_tee.assert_not_called()
      self.assertTrue(os.path.isfile(os.path.join(tmp, 'run_foo_test_log.txt')))
      self.assertTrue(
          os.path.isfile(os.path.join(tmp, 'run_foo_test_result.xml')))

  def test_run_suite_pass_preserves_shards(self):
    for test_filter in ('*', '-A.B'):
      with self.subTest(test_filter=test_filter), \
          tempfile.TemporaryDirectory() as tmp:
        args = self._make_args(tmp)
        with mock.patch.object(
            run_gtest_suites, 'get_test_filter', return_value=test_filter), \
            mock.patch.object(
                run_gtest_suites,
                'resolve_entrypoint',
                return_value='./out/foo_test'), \
            mock.patch.object(
                run_gtest_suites, 'run_and_tee', return_value=0) as mock_tee:
          ok = run_gtest_suites.run_suite('out/foo_test', args)
        self.assertTrue(ok)
        cmd = mock_tee.call_args[0][0]
        xml_path = os.path.join(tmp, 'foo_test_result.xml')
        self.assertEqual(cmd, [
            run_gtest_suites.XVFB_RUN,
            '-a',
            '--server-args=-screen 0 1920x1080x24i',
            'stdbuf',
            '-i0',
            '-o0',
            '-e0',
            './out/foo_test',
            '--single-process-tests',
            '--gtest_shard_index=1',
            '--gtest_total_shards=4',
            f'--gtest_output=xml:{xml_path}',
            f'--gtest_filter={test_filter}',
        ])

  def test_run_suite_retry_overrides_shards(self):
    with tempfile.TemporaryDirectory() as tmp:
      args = self._make_args(tmp)
      stdout = io.StringIO()
      with mock.patch.object(
          run_gtest_suites, 'get_test_filter', return_value='A.B:C.D'), \
          mock.patch.object(
              run_gtest_suites,
              'resolve_entrypoint',
              return_value='./out/foo_test'), \
          mock.patch.object(
              run_gtest_suites, 'run_and_tee', return_value=0) as mock_tee, \
          mock.patch.object(sys, 'stdout', stdout):
        ok = run_gtest_suites.run_suite('out/foo_test', args)
      self.assertTrue(ok)
      self.assertIn(
          'Retrying specific failed tests for this shard. Disabling sharding.',
          stdout.getvalue(),
      )
      cmd = mock_tee.call_args[0][0]
      self.assertIn('--gtest_shard_index=0', cmd)
      self.assertIn('--gtest_total_shards=1', cmd)

  def test_run_suite_failure_runs_crash_report(self):
    with tempfile.TemporaryDirectory() as tmp:
      args = self._make_args(tmp)
      with mock.patch.object(
          run_gtest_suites, 'get_test_filter', return_value='*'), \
          mock.patch.object(
              run_gtest_suites,
              'resolve_entrypoint',
              return_value='./out/run_foo_test'), \
          mock.patch.object(run_gtest_suites, 'run_and_tee', return_value=1), \
          mock.patch.object(run_gtest_suites.subprocess, 'run') as mock_run:
        ok = run_gtest_suites.run_suite('out/run_foo_test', args)
      self.assertFalse(ok)
      mock_run.assert_called_once_with(
          [
              sys.executable,
              run_gtest_suites.CRASH_REPORT_SCRIPT,
              os.path.join(tmp, 'run_foo_test_log.txt'),
              os.path.join(tmp, 'run_foo_test_result.xml'),
          ],
          check=True,
      )

  def test_main_with_failures(self):
    stdout = io.StringIO()
    with mock.patch.object(
        run_gtest_suites, 'run_suite', side_effect=[True, False]), \
        mock.patch.object(sys, 'stdout', stdout):
      rc = run_gtest_suites.main([
          '--test-executables-json=["out/ok_test", "out/run_bad_test"]',
          '--filter-dir=/filters',
          '--shard-index=0',
          '--total-shards=1',
          '--test-output=/out',
          '--xvfb-server-args=-screen 0 1x1x24',
      ])
    self.assertEqual(rc, 1)
    self.assertEqual(
        stdout.getvalue(),
        'Finished running GTest tests...\nTest suites failed: run_bad_test\n',
    )

  def test_main_all_pass(self):
    stdout = io.StringIO()
    with mock.patch.object(run_gtest_suites, 'run_suite', return_value=True), \
        mock.patch.object(sys, 'stdout', stdout):
      rc = run_gtest_suites.main([
          '--test-executables-json=["out/ok_test"]',
          '--filter-dir=/filters',
          '--shard-index=0',
          '--total-shards=1',
          '--test-output=/out',
          '--xvfb-server-args=-screen 0 1x1x24',
      ])
    self.assertEqual(rc, 0)
    self.assertEqual(stdout.getvalue(), 'Finished running GTest tests...\n')

  def test_entrypoint_main(self):
    script = os.path.abspath(run_gtest_suites.__file__)
    with tempfile.TemporaryDirectory() as tmp:
      argv = [
          script,
          '--test-executables-json=[]',
          f'--filter-dir={tmp}',
          '--shard-index=0',
          '--total-shards=1',
          f'--test-output={tmp}',
          '--xvfb-server-args=-screen 0 1x1x24',
      ]
      with mock.patch.object(sys, 'argv', argv), \
          self.assertRaises(SystemExit) as cm:
        runpy.run_path(script, run_name='__main__')
    self.assertEqual(cm.exception.code, 0)


if __name__ == '__main__':
  unittest.main()
