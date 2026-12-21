#!/usr/bin/env python3
#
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
"""Unit tests for check_public_text.py."""

import io
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

_DIR = os.path.dirname(os.path.abspath(__file__))
if _DIR not in sys.path:
  sys.path.insert(0, _DIR)

# pylint: disable=wrong-import-position
import check_public_text


class CheckPublicTextTest(unittest.TestCase):
  """Tests public text hygiene scanning logic."""

  def test_clean_text_passes(self):
    errors, warnings = check_public_text.scan_text(
        'media: Fix buffer alignment on 4 GB devices.\n\nBug: 123456789\n',
        denylist=['project alpha', 'gizmo 9'],
    )
    self.assertEqual(errors, [])
    self.assertEqual(warnings, [])

  def test_denylist_word_boundary_and_normalization(self):
    denylist = ['project_alpha', 'gizmo 9']
    errors, _ = check_public_text.scan_text(
        'Enable support for Project-Alpha hardware.',
        denylist=denylist,
    )
    self.assertEqual(len(errors), 1)
    self.assertIn('denylist term matched', errors[0])
    self.assertNotIn('project_alpha', errors[0])

    # Numeric suffix boundary should avoid matching unit suffixes like "9gb".
    errors_unit, _ = check_public_text.scan_text(
        'Configure gizmo 9gb memory tier.',
        denylist=denylist,
    )
    self.assertEqual(errors_unit, [])

  def test_secret_detection_blocks(self):
    fake_pat = 'ghp_' + ('A' * 36)
    errors, _ = check_public_text.scan_text(f'token={fake_pat}', denylist=[])
    self.assertEqual(len(errors), 1)
    self.assertIn('GitHub PAT', errors[0])

  def test_generic_warnings(self):
    errors, warnings = check_public_text.scan_text(
        'Fix dogfood crash; see go/internal-doc.',
        denylist=[],
    )
    self.assertEqual(errors, [])
    self.assertEqual(len(warnings), 2)

  def test_no_private_list_is_visible_and_nonblocking(self):
    with mock.patch.object(check_public_text, 'load_denylist', return_value=[]):
      with mock.patch('sys.stderr', new_callable=io.StringIO) as stderr:
        self.assertEqual(check_public_text.main(['--text', 'Clean message']), 0)
    self.assertIn('no private term list loaded', stderr.getvalue())

  def test_verbose_commit_diff_is_not_message_text(self):
    message = ('Remove obsolete value.\n# comment\n'
               '# ------------------------ >8 ------------------------\n'
               'diff --git a/foo b/foo\n-private_value\n')
    self.assertEqual(
        check_public_text.strip_commit_comments(message),
        'Remove obsolete value.')
    self.assertEqual(
        check_public_text.strip_commit_comments('Keep >8 text.'),
        'Keep >8 text.')

  def test_shortlinks_skip_go_paths_and_trailing_punctuation(self):
    _, warnings = check_public_text.scan_text(
        'import "go/ast"\ncd go/src\nSee go/one. Also go/two.', denylist=[])
    self.assertEqual(len(warnings), 2)
    self.assertIn("'go/one'", warnings[0])
    self.assertIn("'go/two'", warnings[1])

  def test_report_all_matches_without_printing_private_values(self):
    value = 'ghp_' + 'A' * 36
    errors, _ = check_public_text.scan_text(
        f'{value} {value} private_value private_value',
        denylist=['private_value'])
    self.assertEqual(len(set(errors)), 4)
    self.assertNotIn(value, str(errors))
    self.assertNotIn('private_value', str(errors))

  def test_load_denylist_from_env_and_cli_commit_msg(self):
    with tempfile.TemporaryDirectory() as tmpdir:
      deny_file = Path(tmpdir) / 'terms.txt'
      deny_file.write_text('# comment\nsecret_codename\n', encoding='utf-8')
      msg_file = Path(tmpdir) / 'COMMIT_EDITMSG'
      msg_file.write_text(
          'Add support for secret-codename.\n# comment ignored\n',
          encoding='utf-8',
      )
      clean_file = Path(tmpdir) / 'CLEAN_MSG'
      clean_file.write_text(
          'Add generic device check.\n# secret_codename in git comment\n',
          encoding='utf-8',
      )
      with mock.patch.dict(os.environ,
                           {'COBALT_PRIVATE_TERMS_FILE': str(deny_file)}):
        rc_bad = check_public_text.main(['--commit-msg', str(msg_file)])
        rc_clean = check_public_text.main(['--commit-msg', str(clean_file)])
      self.assertEqual(rc_bad, 1)
      self.assertEqual(rc_clean, 0)

  def test_extract_added_diff_lines_ignores_removed_and_headers(self):
    diff_sample = ('+++ b/foo.cc\n'
                   '--- a/foo.cc\n'
                   '-// secret_codename removed\n'
                   '+// Generic device comment\n')
    added = check_public_text.extract_added_diff_lines(diff_sample)
    self.assertEqual(added, '// Generic device comment')

  def test_staged_diff_empty_returns_zero(self):
    with mock.patch.object(
        check_public_text, 'get_staged_diff_text', return_value=''):
      self.assertEqual(check_public_text.main(['--staged-diff']), 0)


if __name__ == '__main__':
  unittest.main()
