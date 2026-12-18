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
"""Unit tests for merge_artifacts."""

import os
import runpy
import shutil
import stat
import subprocess
import tempfile
import unittest
from unittest import mock

import merge_artifacts

_SCRIPT_PATH = os.path.abspath(merge_artifacts.__file__)


class MergeArtifactsTest(unittest.TestCase):
  """Tests sequential artifact merging across attempts."""

  def setUp(self):
    super().setUp()
    old_cwd = os.getcwd()
    self.tmpdir = tempfile.mkdtemp()
    self.addCleanup(shutil.rmtree, self.tmpdir)
    self.addCleanup(os.chdir, old_cwd)
    os.chdir(self.tmpdir)

  def _write(self, rel_path, content='x'):
    os.makedirs(os.path.dirname(rel_path) or '.', exist_ok=True)
    with open(rel_path, 'w', encoding='utf-8') as handle:
      handle.write(content)

  def _read(self, rel_path):
    with open(rel_path, encoding='utf-8') as handle:
      return handle.read()

  def _assert_merge_fails(self, error, attempt='1'):
    with self.assertRaises(error):
      merge_artifacts.merge_artifacts('dest', {'GITHUB_RUN_ATTEMPT': attempt})
    self.assertTrue(os.path.isdir('raw_artifacts'))

  def test_without_raw_artifacts_only_creates_dest(self):
    merge_artifacts.merge_artifacts('dest', {})
    self.assertEqual(os.listdir('dest'), [])

  def test_empty_run_attempt_fails_preserving_raw_artifacts(self):
    self._write('raw_artifacts/a_1/x.txt')
    self._assert_merge_fails(ValueError, attempt='')

  def test_sequential_merge_crashes_dotfiles_and_main(self):
    for rel in ('dest/keep.txt', 'dest/.keep_dot', 'dest/a.b.crash',
                'dest/sub/deep/t.crash', 'dest/d.crash', 'dest/foo.xml.crash',
                'dest/.x.crash', 'dest/.d/n.crash'):
      self._write(rel, 'keep')

    files = {
        'raw_artifacts/b_1/order.txt': 'b1',
        'raw_artifacts/b_1/same.xml': '<xml/>',
        'raw_artifacts/b_1/same.crash': 'same1',
        'raw_artifacts/a_1/order.txt': 'a1',
        'raw_artifacts/a_1/shared.txt': 'v1',
        'raw_artifacts/a_1/.dot': 'd1',
        'raw_artifacts/a[x]_1/sub/deep/t.xml': '<xml/>',
        'raw_artifacts/a[x]_1/foo.xml.xml': '<xml/>',
        'raw_artifacts/c_0/skip0.txt': 'no',
        'raw_artifacts/c_2/shared.txt': 'v2',
        'raw_artifacts/c_2/a.b.xml': '<xml/>',
        'raw_artifacts/c_2/.x.xml': '<xml/>',
        'raw_artifacts/c_2/.d/n.xml': '<xml/>',
        'raw_artifacts/c_2/d.xml/inner.txt': 'dir-xml',
        'raw_artifacts/c_3/skip.txt': 'no',
        'raw_artifacts/c_11/skip11.txt': 'no',
        'raw_artifacts/.h_1/hidden.txt': 'no',
        'raw_artifacts/foo/no_attempt.txt': 'no',
    }
    for rel, body in files.items():
      self._write(rel, body)
    os.symlink('target_sym', 'raw_artifacts/a_1/sym')

    with mock.patch.dict(
        os.environ, {
            'DEST_PATH': 'dest',
            'GITHUB_RUN_ATTEMPT': '2'
        },
        clear=True):
      runpy.run_path(_SCRIPT_PATH, run_name='__main__')

    self.assertFalse(os.path.exists('raw_artifacts'))
    for rel, expected in (('dest/keep.txt', 'keep'), ('dest/.keep_dot', 'keep'),
                          ('dest/.dot', 'd1'), ('dest/order.txt', 'b1'),
                          ('dest/shared.txt', 'v2'),
                          ('dest/same.crash', 'same1'), ('dest/d.xml/inner.txt',
                                                         'dir-xml')):
      self.assertEqual(self._read(rel), expected)
    self.assertEqual(os.readlink('dest/sym'), 'target_sym')
    for gone in ('a.b.crash', 'sub/deep/t.crash', 'd.crash', 'foo.xml.crash',
                 'skip0.txt', 'skip.txt', 'skip11.txt', 'hidden.txt',
                 'no_attempt.txt'):
      self.assertFalse(os.path.exists(f'dest/{gone}'))
    self.assertTrue(os.path.isfile('dest/.x.crash'))
    self.assertTrue(os.path.isfile('dest/.d/n.crash'))

  def test_preserves_existing_dest_mode(self):
    os.makedirs('dest')
    os.chmod('dest', 0o777)
    self._write('raw_artifacts/a_1/x.txt')
    os.chmod('raw_artifacts/a_1', 0o700)
    merge_artifacts.merge_artifacts('dest', {'GITHUB_RUN_ATTEMPT': '1'})
    self.assertEqual(stat.S_IMODE(os.stat('dest').st_mode), 0o777)
    self.assertEqual(self._read('dest/x.txt'), 'x')

  def test_crash_marker_directory_fails(self):
    os.makedirs('dest/t.crash')
    self._write('raw_artifacts/a_1/t.xml')
    self._assert_merge_fails(IsADirectoryError)

  def test_directory_over_file_fails(self):
    self._write('dest/sub')
    self._write('raw_artifacts/a_1/sub/t.xml')
    self._assert_merge_fails(subprocess.CalledProcessError)

  def test_file_over_directory_fails(self):
    os.makedirs('dest/col')
    self._write('raw_artifacts/a_1/col')
    self._assert_merge_fails(subprocess.CalledProcessError)


if __name__ == '__main__':
  unittest.main()
