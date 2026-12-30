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
"""Unit tests for run_browser_tests."""

import contextlib
import io
import json
import os
import pathlib
import runpy
import signal
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import run_browser_tests


class RunBrowserTestsTest(unittest.TestCase):

  def setUp(self):
    stack = contextlib.ExitStack()
    self.addCleanup(stack.close)
    self.workspace = pathlib.Path(
        stack.enter_context(tempfile.TemporaryDirectory()))
    self.stdout_buffer = io.BytesIO()
    env = {
        'GITHUB_WORKSPACE': str(self.workspace),
        'PLATFORM': 'linux-x64x11',
        'CONFIG': 'devel',
        'XVFB_SERVER_ARGS': '-screen 0 1920x1080x24i',
        'PATH': '/usr/bin:/bin',
    }
    stack.enter_context(mock.patch.dict(os.environ, env, clear=True))
    stack.enter_context(
        mock.patch.object(
            sys, 'stdout',
            io.TextIOWrapper(self.stdout_buffer, write_through=True)))

  def _write_filter(self, payload):
    path = (
        self.workspace /
        'cobalt/testing/filters/linux-x64x11/cobalt_browsertests_filter.json')
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload), encoding='utf-8')
    return path

  def test_get_test_filter_variants(self):
    self.assertEqual(
        run_browser_tests.get_test_filter(self.workspace / 'missing.json'), '*')
    self.assertEqual(
        run_browser_tests.get_test_filter(
            self._write_filter({'failing_tests': []})), '*')
    self.assertEqual(
        run_browser_tests.get_test_filter(
            self._write_filter({'failing_tests': ['Suite.A', 'Suite.B']})),
        '-Suite.A:Suite.B')
    with self.assertRaises(ValueError):
      run_browser_tests.get_test_filter(
          self._write_filter({'failing_tests': None}))

  def test_run_and_tee_streams_output_unbuffered_and_returns_status(self):
    log_path = self.workspace / 'out.log'
    cmd = [
        sys.executable, '-c',
        'import sys; sys.stdout.buffer.write(b"out\\xff\\n"); '
        'sys.stdout.buffer.flush(); print("err", file=sys.stderr, flush=True); '
        'sys.stdout.buffer.write(b"tail"); sys.exit(3)'
    ]
    self.assertEqual(
        run_browser_tests.run_and_tee(cmd, log_path, cwd=self.workspace), 3)
    self.assertEqual(log_path.read_bytes(), b'out\xff\nerr\ntail')
    self.assertEqual(self.stdout_buffer.getvalue(),
                     b'+ ' + ' '.join(cmd).encode() + b'\nout\xff\nerr\ntail')

    sigsegv_cmd = [
        sys.executable, '-c',
        'import os, signal; os.kill(os.getpid(), signal.SIGSEGV)'
    ]
    self.assertEqual(
        run_browser_tests.run_and_tee(
            sigsegv_cmd, log_path, cwd=self.workspace), 128 + signal.SIGSEGV)

    def read_chunks():
      yield b'part'
      self.assertEqual(log_path.read_bytes(), b'part')
      yield b''

    with mock.patch.object(subprocess, 'Popen') as popen:
      proc = popen.return_value.__enter__.return_value
      proc.stdout.read1.side_effect = read_chunks()
      proc.returncode = -signal.SIGKILL
      self.assertEqual(
          run_browser_tests.run_and_tee(['x'], log_path, cwd=self.workspace),
          137)

  def test_script_invokes_tar_and_xvfb_and_exits_with_runner_status(self):
    self._write_filter({'failing_tests': ['T.One']})
    unit_test = self.workspace / 'unit_test'
    result_log = self.workspace / 'results' / 'cobalt_browsertests_log.txt'
    result_xml = self.workspace / 'results' / 'cobalt_browsertests_result.xml'
    argv = ['run_browser_tests.py', str(result_log), str(result_xml)]
    with mock.patch.object(sys, 'argv', argv), \
        mock.patch.object(subprocess, 'run') as mock_run, \
        mock.patch.object(subprocess, 'Popen') as popen, \
        self.assertRaises(SystemExit) as ctx:
      proc = popen.return_value.__enter__.return_value
      proc.stdout = io.BytesIO(b'')
      proc.returncode = 7
      runpy.run_path(run_browser_tests.__file__, run_name='__main__')
    self.assertEqual(ctx.exception.code, 7)
    mock_run.assert_called_once_with([
        'tar', '-I', 'zstd -T0', '-xf',
        self.workspace / 'artifacts' / 'cobalt_browsertests_deps.tar.zstd'
    ],
                                     cwd=unit_test,
                                     check=True)
    popen.assert_called_once_with([
        'xvfb-run', '-a', '--server-args=-screen 0 1920x1080x24i',
        './src/out/linux-x64x11_devel/bin/run_cobalt_browsertests', '--no-xvfb',
        '--gtest_filter=-T.One', f'--gtest_output=xml:{result_xml}'
    ],
                                  stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT,
                                  cwd=unit_test)
    self.assertEqual(
        os.environ['PATH'],
        f'{unit_test}{os.sep}depot_tools{os.pathsep}/usr/bin:/bin')
    self.assertTrue(result_log.exists())


if __name__ == '__main__':
  unittest.main()
