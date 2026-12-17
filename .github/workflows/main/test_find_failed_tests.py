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
"""Tests for .github/workflows/main/find_failed_tests.py."""

import contextlib
import io
import os
import pathlib
import runpy
import shutil
import tempfile
import unittest
from unittest import mock

import find_failed_tests

_SCRIPT_PATH = os.path.abspath(find_failed_tests.__file__)


class FindFailedTestsTest(unittest.TestCase):
  """Tests for find_failed_tests."""

  def setUp(self):
    self.tmpdir = tempfile.mkdtemp()
    self.addCleanup(shutil.rmtree, self.tmpdir)
    self.addCleanup(os.chdir, os.getcwd())
    os.chdir(self.tmpdir)

  def _write(self, rel_path, content=b'<testsuite/>'):
    path = pathlib.Path(self.tmpdir) / rel_path
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content)

  def _run(self, targets, include_github_vars=True):
    env = {'TARGETS': targets}
    out_path = pathlib.Path(self.tmpdir) / 'github_output'
    sum_path = pathlib.Path(self.tmpdir) / 'step_summary'
    if include_github_vars:
      out_path.write_text('pre=1\n', encoding='utf-8')
      sum_path.write_text('prev\n', encoding='utf-8')
      env['GITHUB_OUTPUT'] = str(out_path)
      env['GITHUB_STEP_SUMMARY'] = str(sum_path)
    stdout = io.StringIO()
    with mock.patch.dict(os.environ, env, clear=True):
      with contextlib.redirect_stdout(stdout), self.assertRaises(
          SystemExit) as ctx:
        runpy.run_path(_SCRIPT_PATH, run_name='__main__')
    if not include_github_vars:
      return ctx.exception.code, stdout.getvalue(), '', ''
    return (ctx.exception.code, stdout.getvalue(),
            out_path.read_text(encoding='utf-8'),
            sum_path.read_text(encoding='utf-8'))

  def test_passing_metachar_and_hidden_ignored(self):
    for rel_path, content in (
        ('results/foo_bar.xml', b'<testsuite failures="0"/>'),
        ('results/shard_0/foo_0.xml', b'<testsuite/>'),
        ('results/bar[1]_r.xml', b'<testsuite/>'),
        ('results/bar1_r.xml', b'<failure/>'),
        ('results/.hidden/foo_h.xml', b'<failure/>'),
        ('results/.foo.xml', b'<failure/>'),
        ('results/foo.log', b'ignored log'),
    ):
      self._write(rel_path, content)

    code, stdout, output, summary = self._run(
        '\n  foo   2   true  \n\tbar[1] 1 false\n')
    self.assertEqual((code, stdout, summary), (0, '', 'prev\n'))
    self.assertEqual(
        output,
        'pre=1\nxmls<<EOF\nresults/foo_bar.xml\nresults/shard_0/foo_0.xml\n'
        'results/bar[1]_r.xml\nEOF\noutcomes<<EOF\nfoo success\n'
        'bar[1] success\nEOF\n',
    )

  def test_mixed_failures_log_order_and_outputs(self):
    for rel_path, content in (
        ('results/miss_0.xml', b'<testsuite/>'),
        ('results/extra_0.xml', b'<testsuite/>'),
        ('results/extra_1.xml', b'<testsuite/>'),
        ('results/err_t.xml', b'<error type="E"/>'),
        ('results/fail_t.xml', b'\xff\x00<failure msg="x"/>\n'),
        ('results/s/fail_t_a.log', b'log'),
        ('results/fail_t_b.log', b'log'),
        ('results/fail_t_log.txt', b'log'),
        ('results/fail_t_logcat.txt', b'log'),
        ('results/fail_t_symbolized_crash.txt', b'log'),
        ('results/fail_t.crash', b'log'),
    ):
      self._write(rel_path, content)

    code, stdout, output, summary = self._run(
        'miss 2 true\nextra 1 false\nerr_t 1 false\nfail_t 1 true\n')
    entries = [
        ('error', 'miss', 1, 2),
        ('warning', 'extra', 2, 1),
        ('warning', 'err_t', 1, 1),
        ('error', 'fail_t', 1, 1),
    ]
    msgs = [(lvl, f'{name} has failed tests or missing results '
             f'(found {got} of {exp} result xmls).')
            for lvl, name, got, exp in entries]
    self.assertEqual(code, 1)
    self.assertEqual(stdout, ''.join(f'::{lvl}::{msg}\n' for lvl, msg in msgs))
    self.assertEqual(
        summary,
        'prev\n' + ''.join(f'- **{lvl}**: {msg}\n' for lvl, msg in msgs))
    self.assertEqual(
        output,
        'pre=1\nxmls<<EOF\nresults/miss_0.xml\nresults/extra_0.xml\n'
        'results/extra_1.xml\nresults/err_t.xml\nresults/fail_t.xml\nEOF\n'
        'logs<<EOF\nresults/fail_t_log.txt\nresults/fail_t_b.log\n'
        'results/s/fail_t_a.log\nresults/fail_t_logcat.txt\n'
        'results/fail_t_symbolized_crash.txt\nEOF\noutcomes<<EOF\n'
        'miss failure\nextra failure\nerr_t failure\nfail_t failure\nEOF\n',
    )

  def test_optional_failure_missing_results_and_blank_targets(self):
    code, stdout, output, summary = self._run('opt 1 false\n')
    msg = 'opt has failed tests or missing results (found 0 of 1 result xmls).'
    self.assertEqual(code, 0)
    self.assertEqual(stdout, f'::warning::{msg}\n')
    self.assertEqual(summary, f'prev\n- **warning**: {msg}\n')
    self.assertEqual(output, 'pre=1\noutcomes<<EOF\nopt failure\nEOF\n')

    code2, stdout2, output2, summary2 = self._run(
        '\n   \n', include_github_vars=False)
    self.assertEqual((code2, stdout2, output2, summary2), (0, '', '', ''))


if __name__ == '__main__':
  unittest.main()
