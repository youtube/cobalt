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
"""Unit tests for check_test_results."""

import contextlib
import io
import json
import os
import pathlib
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

_ACTION_DIR = os.path.dirname(os.path.abspath(__file__))
if _ACTION_DIR not in sys.path:
  sys.path.insert(0, _ACTION_DIR)

import check_test_results  # pylint: disable=wrong-import-position

_PASSING_XML = (
    '<?xml version="1.0" encoding="UTF-8"?>\n'
    '<testsuites><testsuite><testcase name="T"/></testsuite></testsuites>\n')
_FAILING_XML = (
    '<?xml version="1.0" encoding="UTF-8"?>\n'
    '<testsuites><testsuite><testcase name="T">'
    '<failure message="bad"/></testcase></testsuite></testsuites>\n')
_ERROR_XML = ('<?xml version="1.0" encoding="UTF-8"?>\n'
              '<testsuites><testsuite><testcase name="T">'
              '<error message="boom"/></testcase></testsuite></testsuites>\n')
_NO_CASES_XML = ('<?xml version="1.0" encoding="UTF-8"?>\n'
                 '<testsuites tests="0"></testsuites>\n')


def _target(name, **config):
  return {'target': f'//cobalt:{name}', **config}


def _script_args(calls, script_name):
  return [c[0][2:] for c in calls if c[0][1].endswith(script_name)]


class CheckTestResultsTest(unittest.TestCase):

  def setUp(self):
    self.root_dir = tempfile.mkdtemp()
    self.addCleanup(shutil.rmtree, self.root_dir)
    self.results_dir = os.path.join(self.root_dir, 'results', 'linux')
    self.filter_dir = os.path.join(self.root_dir, 'filters')
    os.makedirs(self.results_dir, exist_ok=True)
    os.makedirs(self.filter_dir, exist_ok=True)

  def _path(self, *parts: str) -> str:
    return os.path.join(self.results_dir, *parts)

  def _read(self, *parts: str) -> str:
    return pathlib.Path(self._path(*parts)).read_text(encoding='utf-8')

  def _write_file(self, rel_path: str, content) -> str:
    path = pathlib.Path(self._path(rel_path))
    path.parent.mkdir(parents=True, exist_ok=True)
    data = content.encode('utf-8') if isinstance(content, str) else content
    path.write_bytes(data)
    return str(path)

  def _make_subprocess_mock(
      self,
      *,
      filters=None,
      convert_rc=0,
      convert_xml=None,
      write_crash_xml=True,
  ):
    filters = filters or {}
    calls = []

    def fake_run(command, **kwargs):
      calls.append((list(command), dict(kwargs)))
      self.assertNotIn('stderr', kwargs)
      self.assertNotIn('capture_output', kwargs)
      script = command[1]
      if script.endswith('test_filter.py'):
        self.assertIs(kwargs.get('check'), True)
        self.assertEqual(kwargs.get('stdout'), subprocess.PIPE)
        target = command[command.index('--target') + 1]
        shard = (
            command[command.index('--shard') +
                    1] if '--shard' in command else None)
        out = filters.get((target, shard), '*')
        return subprocess.CompletedProcess(command, 0, stdout=f'{out}\n')

      if script.endswith('generate_crash_report.py'):
        self.assertIs(kwargs.get('check'), True)
        self.assertIsNone(kwargs.get('stdout'))
        if write_crash_xml:
          pathlib.Path(command[3]).parent.mkdir(parents=True, exist_ok=True)
          pathlib.Path(command[3]).write_text(_ERROR_XML, encoding='utf-8')
        return subprocess.CompletedProcess(command, 0)

      if script.endswith('convert_json_to_junit_xml.py'):
        self.assertIs(kwargs.get('check'), False)
        self.assertIsNone(kwargs.get('stdout'))
        if convert_rc == 0 and convert_xml is not None:
          pathlib.Path(command[-1]).write_text(convert_xml, encoding='utf-8')
        return subprocess.CompletedProcess(command, convert_rc)

      raise AssertionError(f'Unexpected script: {script}')

    return fake_run, calls

  def _run_checked(
      self,
      targets,
      test_type='unit_test',
      run_attempt=1,
      **mock_kwargs,
  ):
    fake_run, calls = self._make_subprocess_mock(**mock_kwargs)
    stdout = io.StringIO()
    stderr = io.StringIO()
    with mock.patch.object(
        check_test_results.subprocess, 'run', side_effect=fake_run):
      with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(
          stderr):
        rc = check_test_results.check_test_results(
            targets,
            self.results_dir,
            self.filter_dir,
            test_type,
            run_attempt,
        )
    return rc, stdout.getvalue(), stderr.getvalue(), calls

  def test_invalid_shards_required_and_optional(self):
    bad = [
        ('req_zero', 0, True),
        ('req_bool', True, True),
        ('opt_false', False, False),
        ('opt_float', 2.0, False),
        ('opt_bad', 'abc', False),
        ('opt_none', None, False),
    ]
    targets = [
        _target(name, shards=val, required=req) for name, val, req in bad
    ]
    rc, out, _, calls = self._run_checked(targets)
    self.assertEqual(rc, 1)
    self.assertEqual(calls, [])
    expected = ''.join(
        f'::error::Invalid shards value ({val}) for //cobalt:{name}; '
        'expected integer in 1..10.\n' for name, val, _ in bad)
    self.assertEqual(out, expected)

    rc_opt, out_opt, _, _ = self._run_checked(
        [_target('opt_hi', shards=11, required=False)])
    self.assertEqual(rc_opt, 0)
    self.assertIn('Invalid shards value (11)', out_opt)

  def test_target_level_skip(self):
    rc, out, _, calls = self._run_checked(
        [_target('skip_unsharded'),
         _target('skip_sharded', shards=10)],
        filters={
            ('skip_unsharded', None): '-*',
            ('skip_sharded', None): '-*',
        },
    )
    self.assertEqual(rc, 0)
    self.assertEqual(out, '')
    self.assertEqual(len(calls), 2)
    self.assertEqual(os.listdir(self.results_dir), [])

  def test_unsharded_pass_failure_error_and_non_utf8(self):
    self._write_file('nested/pass:test_testoutput.xml',
                     b'\xff\xfe' + _PASSING_XML.encode('utf-8'))
    self._write_file('t[1]_testoutput.xml', _PASSING_XML)
    self._write_file('.hidden/t[1]_fail.xml', _FAILING_XML)
    self._write_file('t1_fail.xml', _FAILING_XML)
    self._write_file('shard_0/fail_req_testoutput.xml', _PASSING_XML)
    self._write_file('fail_req_testoutput.xml', _FAILING_XML)
    self._write_file('err_opt_testoutput.xml', _ERROR_XML)

    targets = [
        _target('pass:test', shards=1),
        _target('t[1]'),
        _target('fail_req', required=None),
        _target('err_opt', required=False),
    ]
    rc, out, err, _ = self._run_checked(targets)
    self.assertEqual(rc, 1)
    self.assertTrue(err.startswith('+ '))
    self.assertEqual(
        out,
        '::error::Test results are missing or contain failures for fail_req.\n'
        'Test results are missing or contain failures for non-required '
        'target err_opt; ignoring.\n',
    )

    rc_opt, _, _, _ = self._run_checked([_target('err_opt', required=False)])
    self.assertEqual(rc_opt, 0)

  def test_unsharded_empty_xml_deletes_and_generates_crash_report(self):
    empty_req = self._write_file('empty_req_testoutput.xml', _NO_CASES_XML)
    extra_req = self._write_file('sub/empty_req_extra.xml', _NO_CASES_XML)
    log_req = self._write_file('sub/empty_req_log.txt', b'crash')
    empty_opt = self._write_file('empty_opt_testoutput.xml', _NO_CASES_XML)
    log_opt = self._write_file('empty_opt_log.txt', b'crash')

    rc, out, _, calls = self._run_checked(
        [_target('empty_req'),
         _target('empty_opt', required=False)])
    self.assertEqual(rc, 1)
    self.assertEqual(
        out,
        '::error::Test result xml has no test cases for empty_req.\n'
        '::error::Test result xml has no test cases for empty_opt.\n',
    )
    self.assertFalse(os.path.exists(extra_req))
    self.assertTrue(os.path.isfile(empty_req))
    self.assertTrue(os.path.isfile(empty_opt))
    self.assertEqual(
        _script_args(calls, 'generate_crash_report.py'),
        [[log_req, empty_req], [log_opt, empty_opt]],
    )

    # Non-required target alone returns 0 even with empty XML.
    self._write_file('empty_opt_testoutput.xml', _NO_CASES_XML)
    rc_opt, _, _, _ = self._run_checked([_target('empty_opt', required=False)])
    self.assertEqual(rc_opt, 0)

  def test_unsharded_missing_xml_crash_priority_and_no_logs(self):
    self._write_file('prio_device_logcat.txt', b'logcat')
    self._write_file('prio_yts.log', b'yts')
    self._write_file('prio_cobalt.log', b'cobalt')
    self._write_file('prio_log.txt', b'log')
    sym = self._write_file('sub/prio_symbolized_crash.txt', b'sym')
    low = self._write_file('fallback_device_logcat.txt', b'logcat_only')

    rc, out, _, calls = self._run_checked(
        [_target('prio'),
         _target('fallback'),
         _target('nolog')])
    self.assertEqual(rc, 1)
    self.assertIn('Test results are missing for prio.\n', out)
    self.assertIn('Test results are missing for nolog.\n', out)
    self.assertIn(
        '::error::Test results are missing or contain failures for nolog.\n',
        out)
    self.assertEqual(
        _script_args(calls, 'generate_crash_report.py'),
        [
            [sym, self._path('prio_testoutput.xml')],
            [low, self._path('fallback_testoutput.xml')],
        ],
    )

  def test_json_report_conversion_e2e_yts_and_unit_ignored(self):
    rep_b = self._write_file('sub/my_e2e_b_report.json', '{}')
    rep_a = self._write_file('my_e2e_a_report.json', '{}')

    rc, out, _, calls = self._run_checked(
        [_target('my_e2e')],
        test_type='e2e_test',
        convert_rc=0,
        convert_xml=_PASSING_XML,
    )
    self.assertEqual(rc, 0)
    self.assertEqual(out, '')
    self.assertEqual(
        _script_args(calls, 'convert_json_to_junit_xml.py'),
        [[rep_a, rep_b, self._path('my_e2e_testoutput.xml')]],
    )

    # Conversion failure for yts_test logs error and falls back to crash log.
    os.remove(self._path('my_e2e_testoutput.xml'))
    yts_rep = self._write_file('my_yts_0_report.json', '{}')
    yts_log = self._write_file('my_yts_yts.log', 'crash')
    rc, out, _, calls = self._run_checked([_target('my_yts')],
                                          test_type='yts_test',
                                          convert_rc=2)
    self.assertEqual(rc, 1)
    self.assertIn('::error::Failed to convert JSON reports for my_yts.\n', out)
    self.assertIn('Test results are missing for my_yts.\n', out)
    self.assertEqual(
        [c[0][2:] for c in calls if not c[0][1].endswith('test_filter.py')],
        [
            [yts_rep, self._path('my_yts_testoutput.xml')],
            [yts_log, self._path('my_yts_testoutput.xml')],
        ],
    )

    # unit_test ignores *_report.json; e2e_test with no reports skips convert.
    self._write_file('unit_0_report.json', '{}')
    rc, _, _, calls = self._run_checked(
        [_target('unit')],
        test_type='unit_test',
        convert_rc=0,
        convert_xml=_PASSING_XML,
    )
    self.assertEqual(rc, 1)
    self.assertEqual(_script_args(calls, 'convert_json_to_junit_xml.py'), [])

    rc, out, _, calls = self._run_checked([_target('e2e_missing')],
                                          test_type='e2e_test')
    self.assertEqual(rc, 1)
    self.assertIn('Test results are missing for e2e_missing.\n', out)
    self.assertEqual(_script_args(calls, 'convert_json_to_junit_xml.py'), [])

  def test_sharded_targets_skip_and_attempts(self):
    self._write_file('shard_1/s_test_testoutput.xml', _PASSING_XML)
    self._write_file('shard_1/nested/s_test_fail.xml', _FAILING_XML)
    rc, out, _, _ = self._run_checked(
        [_target('s_test', shards=2)],
        run_attempt=1,
        filters={('s_test', '0'): '-*'},
    )
    self.assertEqual(rc, 0)
    self.assertEqual(out, '')
    self.assertEqual(
        self._read('shard_0', 's_test_log.txt'),
        'Skipped due to test filter.\n',
    )
    self.assertEqual(
        self._read('shard_0', 's_test_testoutput.xml'),
        check_test_results._EMPTY_XML,  # pylint: disable=protected-access
    )

    # On retry attempt > 1, skipped shard is left untouched.
    shutil.rmtree(self._path('shard_0'))
    rc, _, _, _ = self._run_checked(
        [_target('s_test', shards=2)],
        run_attempt=2,
        filters={('s_test', '0'): '-*'},
    )
    self.assertEqual(rc, 0)
    self.assertFalse(os.path.exists(self._path('shard_0')))

  def test_sharded_mixed_pass_and_fail(self):
    self._write_file('shard_0/mix_test_testoutput.xml', _PASSING_XML)
    log1 = self._write_file('shard_1/mix_test_log.txt', 'crash1')
    self._write_file('shard_2/mix_test_testoutput.xml', _PASSING_XML)
    rc, out, _, calls = self._run_checked(
        [_target('mix_test', shards=3)],
        filters={('mix_test', '1'): '-Foo.Bar'},
    )
    self.assertEqual(rc, 1)
    self.assertEqual(out, 'Test result xml is missing for mix_test shard 1.\n')
    self.assertEqual(
        _script_args(calls, 'generate_crash_report.py'),
        [[log1, self._path('shard_1', 'mix_test_testoutput.xml')]],
    )

  def test_sharded_targets_failures_missing_empty_and_non_required(self):
    # Shard 0: missing XML with log -> crash XML generated.
    log0 = self._write_file('shard_0/sh_test_log.txt', 'crash0')
    # Shard 1: missing XML without log -> no crash XML.
    # Shard 2: XML with failure.
    self._write_file('shard_2/sh_test_testoutput.xml', _FAILING_XML)
    # Shard 3: empty XML with log -> removed and crash XML generated.
    xml3 = self._write_file('shard_3/sh_test_testoutput.xml', _NO_CASES_XML)
    log3 = self._write_file('shard_3/sh_test_log.txt', 'crash3')
    # Shard 4: empty XML without log -> removed, no crash XML.
    xml4 = self._write_file('shard_4/sh_test_testoutput.xml', _NO_CASES_XML)

    rc, out, _, calls = self._run_checked([_target('sh_test', shards=5)])
    self.assertEqual(rc, 1)
    self.assertEqual(
        out,
        'Test result xml is missing for sh_test shard 0.\n'
        'Test result xml is missing for sh_test shard 1.\n'
        '::error::Found failures in the test xml for sh_test shard 2.\n'
        '::error::Test result xml has no test cases for sh_test shard 3.\n'
        '::error::Test result xml has no test cases for sh_test shard 4.\n',
    )
    self.assertFalse(os.path.exists(xml4))
    self.assertEqual(
        _script_args(calls, 'generate_crash_report.py'),
        [
            [log0, self._path('shard_0', 'sh_test_testoutput.xml')],
            [log3, xml3],
        ],
    )

    # Non-required sharded target executes side effects and exits 0.
    os.remove(self._path('shard_0', 'sh_test_testoutput.xml'))
    self._write_file('shard_4/sh_test_testoutput.xml', _NO_CASES_XML)
    rc_opt, out_opt, _, _ = self._run_checked(
        [_target('sh_test', shards=5, required=False)])
    self.assertEqual(rc_opt, 0)
    self.assertIn('Found failures in the test xml for sh_test shard 2.',
                  out_opt)

  def test_main_entrypoint(self):
    self._write_file('cli_test_testoutput.xml', _PASSING_XML)
    fake_run, calls = self._make_subprocess_mock()
    argv = [
        check_test_results.__file__, '--results-dir', self.results_dir,
        '--targets-json',
        json.dumps([_target('cli_test')]), '--test-type', 'unit_test',
        '--filter-dir', self.filter_dir, '--run-attempt', '2'
    ]
    with mock.patch.object(sys, 'argv', argv):
      with mock.patch.object(subprocess, 'run', side_effect=fake_run):
        with contextlib.redirect_stderr(io.StringIO()):
          with self.assertRaises(SystemExit) as exit_ctx:
            runpy.run_path(check_test_results.__file__, run_name='__main__')
    self.assertEqual(exit_ctx.exception.code, 0)
    self.assertEqual(len(calls), 1)


if __name__ == '__main__':
  unittest.main()
