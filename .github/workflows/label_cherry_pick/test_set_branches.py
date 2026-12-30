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
"""Unit tests for set_branches."""

import os
import pathlib
import runpy
import subprocess
import tempfile
import unittest
from unittest import mock

import set_branches


class SetBranchesTest(unittest.TestCase):
  """Tests for filter_branches and main."""

  def test_filter_branches_order_base_literal_and_substring(self):
    self.assertEqual(
        set_branches.filter_branches('cp-26.eap', 'main'), ['26.eap'])
    self.assertEqual(
        set_branches.filter_branches(
            'cp-COBALT_9\ncp-main-extra\ncp-25.lts.1+\n'
            'cp-25xlts.1+\ncp-rc_11\n24.lts.1+\n',
            'rc_11',
        ),
        ['main', '25.lts.1+', 'COBALT_9'],
    )
    self.assertEqual(set_branches.filter_branches('bug', 'main'), [])

  def test_main_closed_empty_and_failure(self):
    with tempfile.TemporaryDirectory() as tmp:
      out_path = pathlib.Path(tmp) / 'github_output'
      env = {
          'EVENT_ACTION': 'closed',
          'PR_NUMBER': '42',
          'GITHUB_REPOSITORY': 'youtube/cobalt',
          'BASE_REF': 'main',
          'GITHUB_OUTPUT': str(out_path),
      }
      with mock.patch.dict(os.environ, env, clear=True):
        with mock.patch.object(
            subprocess,
            'check_output',
            side_effect=[
                'cp-COBALT_9\ncp-25.lts.1+\ncp-main\n',
                '',
                subprocess.CalledProcessError(1, 'gh'),
            ],
        ) as mock_gh:
          set_branches.main()
          mock_gh.assert_called_once_with(
              [
                  'gh',
                  'pr',
                  'view',
                  '42',
                  '--repo',
                  'youtube/cobalt',
                  '--json',
                  'labels',
                  '--jq',
                  '.labels[].name',
              ],
              encoding='utf-8',
          )
          set_branches.main()
          with self.assertRaises(subprocess.CalledProcessError):
            set_branches.main()
      self.assertEqual(
          out_path.read_text(encoding='utf-8'),
          'target_branch=["25.lts.1+","COBALT_9"]\ntarget_branch=[]\n',
      )

  def test_script_entrypoint_labeled_appends_and_skips_gh(self):
    with tempfile.TemporaryDirectory() as tmp:
      out_path = pathlib.Path(tmp) / 'github_output'
      out_path.write_text('existing=1\n', encoding='utf-8')
      env = {
          'EVENT_ACTION': 'labeled',
          'LABEL_NAME': 'cp-26.eap',
          'BASE_REF': 'main',
          'GITHUB_OUTPUT': str(out_path),
      }
      with mock.patch.dict(os.environ, env, clear=True):
        with mock.patch.object(subprocess, 'check_output') as mock_gh:
          runpy.run_path(set_branches.__file__, run_name='__main__')
      mock_gh.assert_not_called()
      self.assertEqual(
          out_path.read_text(encoding='utf-8'),
          'existing=1\ntarget_branch=["26.eap"]\n',
      )


if __name__ == '__main__':
  unittest.main()
