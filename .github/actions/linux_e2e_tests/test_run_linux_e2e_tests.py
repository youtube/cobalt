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
"""Exercises run_linux_e2e_tests.py with mocked subprocesses and temp dirs."""

import contextlib
import io
import os
import pathlib
import runpy
import shutil
import subprocess
import tempfile
import unittest
from unittest import mock

_SCRIPT = str(pathlib.Path(__file__).with_name('run_linux_e2e_tests.py'))
_XVFB_ARGS = '-screen 0 1920x1080x24i +render +extension GLX -noreset'


class RunLinuxE2ETestsTest(unittest.TestCase):

  def setUp(self):
    self.workspace = pathlib.Path(tempfile.mkdtemp())
    self.addCleanup(shutil.rmtree, self.workspace)
    env = {
        'GITHUB_WORKSPACE': str(self.workspace),
        'PLATFORM': 'linux-x64x11-modular',
        'CONFIG': 'qa',
        'XVFB_SERVER_ARGS': _XVFB_ARGS,
    }
    self.enterContext(mock.patch.dict(os.environ, env, clear=True))
    self.popen = self.enterContext(mock.patch.object(subprocess, 'Popen'))
    self.call = self.enterContext(
        mock.patch.object(subprocess, 'call', return_value=3))

  def _run_main(self):
    with self.assertRaises(SystemExit) as ctx:
      runpy.run_path(_SCRIPT, run_name='__main__')
    return ctx.exception.code

  def _make_binary(self, out_dir, name):
    binary = out_dir / name
    binary.write_bytes(b'')
    binary.chmod(0o644)
    return binary

  def test_cobalt_src_layout_runs_tee_and_copies_lifecycle_log(self):
    src_dir = self.workspace / 'cobalt' / 'src'
    out_dir = src_dir / 'out' / 'linux-x64x11-modular_qa'
    out_dir.mkdir(parents=True)
    binaries = [
        self._make_binary(out_dir, 'loader_app'),
        self._make_binary(out_dir, 'elf_loader_sandbox'),
    ]
    (src_dir / 'lifecycle_run.log').write_text('lifecycle', encoding='utf-8')
    log_path = (
        self.workspace / 'results' / 'e2e_linux-x64x11-modular_qa_log.txt')
    self.assertEqual(self._run_main(), 3)
    self.assertEqual([b.stat().st_mode & 0o777 for b in binaries],
                     [0o755, 0o755])
    cmd = [
        'xvfb-run', '-a', f'--server-args={_XVFB_ARGS}', 'python3',
        'cobalt/tools/test_lifecycle_e2e.py', '--platform',
        'linux-x64x11-modular', '--config', 'qa', '--out-dir',
        str(out_dir)
    ]
    self.popen.assert_called_once_with(['tee', log_path], stdin=subprocess.PIPE)
    tee_stdin = self.popen.return_value.__enter__.return_value.stdin
    self.call.assert_called_once_with(
        cmd, cwd=src_dir, stdout=tee_stdin, stderr=subprocess.STDOUT)
    self.assertEqual((self.workspace / 'results' /
                      'lifecycle_run.log').read_text(encoding='utf-8'),
                     'lifecycle')

  def test_workspace_fallback_when_cobalt_src_is_file_and_chmod_error(self):
    cobalt_dir = self.workspace / 'cobalt'
    cobalt_dir.mkdir()
    (cobalt_dir / 'src').write_bytes(b'')
    out_dir = self.workspace / 'out' / 'linux-x64x11-modular_qa'
    out_dir.mkdir(parents=True)
    loader = self._make_binary(out_dir, 'cobalt_loader')
    (self.workspace / 'preload_run.log').write_text('preload', encoding='utf-8')
    self.assertEqual(self._run_main(), 3)
    self.assertEqual(loader.stat().st_mode & 0o777, 0o755)
    self.assertEqual(self.call.call_args.kwargs['cwd'], self.workspace)
    self.assertEqual((self.workspace / 'results' /
                      'preload_run.log').read_text(encoding='utf-8'), 'preload')
    stderr = io.StringIO()
    with contextlib.redirect_stderr(stderr), mock.patch.object(
        shutil, 'copy', side_effect=OSError('full')):
      self.assertEqual(self._run_main(), 3)
    self.call.return_value = 0
    with contextlib.redirect_stderr(stderr), mock.patch.object(
        pathlib.Path, 'chmod', side_effect=PermissionError('denied')):
      self.assertEqual(self._run_main(), 0)
    self.assertIn('::warning::Failed to copy ', stderr.getvalue())
    self.assertIn('::warning::Failed to chmod ', stderr.getvalue())
    self.call.return_value = -9
    self.assertEqual(self._run_main(), 137)

  def test_non_main_does_not_execute(self):
    runpy.run_path(_SCRIPT, run_name='not_main')
    self.assertFalse((self.workspace / 'results').exists())
    self.popen.assert_not_called()
