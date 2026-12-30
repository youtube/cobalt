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
"""Unit tests for set_upstream_branches."""

import contextlib
import io
import json
import os
import pathlib
import runpy
import tempfile
import unittest
from unittest import mock

import set_upstream_branches

_CONFIG = {
    'diff_label_prefix':
        'diff-',
    'stable_branches': [
        {
            'milestone': 'm114',
            'branch_num': 5735
        },
        {
            'milestone': 'm120',
            'branch_num': 6099
        },
        {
            'milestone': 'm138',
            'branch_num': 7204
        },
    ],
}


class SetUpstreamBranchesTest(unittest.TestCase):
  """Tests for select_upstream_branches and main."""

  def test_manual_input_precedence_and_order(self):
    labels = json.dumps([{'name': 'diff-m120'}])
    result = set_upstream_branches.select_upstream_branches(
        _CONFIG, 'm138, m114, m138', labels)
    self.assertEqual(
        result,
        '[{"milestone":"m114","branch_num":5735},'
        '{"milestone":"m138","branch_num":7204}]',
    )

  def test_manual_input_unmatched_and_empty_segments(self):
    result = set_upstream_branches.select_upstream_branches(
        _CONFIG, 'm999,, ', '[]')
    self.assertEqual(result, '')

  def test_label_path_filters_orders_and_strips_single_prefix(self):
    labels = json.dumps([{
        'name': name
    } for name in (
        'diff-m138',
        'x-diff-m120',
        'diff-diff-m120',
        'skip-m120',
        'bug',
        'diff-m114',
        'diff-m114',
        'diff-',
    )])
    result = set_upstream_branches.select_upstream_branches(_CONFIG, '', labels)
    self.assertEqual(
        result,
        '[{"milestone":"m114","branch_num":5735},'
        '{"milestone":"m138","branch_num":7204}]',
    )

  def test_label_path_empty_and_no_prefixed_labels(self):
    self.assertEqual(
        set_upstream_branches.select_upstream_branches(_CONFIG, '', '[]'), '')
    self.assertEqual(
        set_upstream_branches.select_upstream_branches(_CONFIG, '',
                                                       '[{"name":"bug"}]'), '')

  def test_label_path_null_fails_loudly(self):
    with self.assertRaises(TypeError):
      set_upstream_branches.select_upstream_branches(_CONFIG, '', 'null')

  def test_script_entrypoint_appends_output_and_prints_line(self):
    with tempfile.TemporaryDirectory() as tmp:
      out_path = pathlib.Path(tmp) / 'github_output'
      out_path.write_text('existing=1\n', encoding='utf-8')
      env = {
          'UPSTREAM_BRANCHES': '',
          'PR_LABELS': '[]',
          'GITHUB_OUTPUT': str(out_path),
      }
      stdout = io.StringIO()
      with mock.patch.dict(os.environ, env, clear=True):
        with contextlib.redirect_stdout(stdout):
          runpy.run_path(set_upstream_branches.__file__, run_name='__main__')
      self.assertEqual(stdout.getvalue(), 'upstream_branches=\n')
      self.assertEqual(
          out_path.read_text(encoding='utf-8'),
          'existing=1\nupstream_branches=\n',
      )


if __name__ == '__main__':
  unittest.main()
