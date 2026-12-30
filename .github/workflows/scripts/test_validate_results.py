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
"""Tests for validate_results."""

import contextlib
import io
import json
import os
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import validate_results

_SCRIPT_PATH = os.path.abspath(validate_results.__file__)
_JUNIT_PARSER = os.path.join(
    os.path.abspath(
        os.path.join(os.path.dirname(_SCRIPT_PATH), '..', '..', '..')),
    'cobalt',
    'tools',
    'junit_mini_parser.py',
)
_BASE_ENV = {
    'PLATFORM_INPUT': 'linux-x64x11',
    'PLATFORM_NAME': 'Linux X11',
    'WORKFLOW_NAME': 'Cobalt CI',
    'RUN_ID': '12345',
    'RUN_ATTEMPT': '2',
    'RUN_URL': 'https://example.com/runs/12345',
    'NEEDS_JSON': '{"build": {"result": "success"}}',
    'EXPECTED_TESTS_JSON': '[{"target": "//a/b:nr", "required": false}]',
}
_FAIL_PREFIX = '::error title=Platform Validation Failed::'
_PASS_OUT = 'Platform validation passed.\n'


def _fail_payload(path, msg='m'):
  return {'failing_tests': {path: [{'name': 'S.T', 'message': msg}]}}


def _proc(rc, stdout):
  return subprocess.CompletedProcess([], rc, stdout)


class ValidateResultsTest(unittest.TestCase):
  """Unit tests for validate_results."""

  def setUp(self):
    super().setUp()
    old_cwd, tmpdir = os.getcwd(), tempfile.mkdtemp()
    self.addCleanup(shutil.rmtree, tmpdir)
    self.addCleanup(os.chdir, old_cwd)
    os.chdir(tmpdir)
    for patcher in (mock.patch.dict(os.environ, _BASE_ENV, clear=True),
                    mock.patch('validate_results.subprocess.run')):
      self.mock_run = patcher.start()
      self.addCleanup(patcher.stop)

  def _touch_xmls(self, *rel_paths):
    for rel_path in rel_paths:
      os.makedirs(os.path.dirname(rel_path), exist_ok=True)
      with open(rel_path, 'w', encoding='utf-8') as f:
        f.write('<testsuites/>')

  def _run_main(self):
    stdout = io.StringIO()
    with contextlib.redirect_stdout(stdout):
      return validate_results.main(), stdout.getvalue()

  def _assert_main_report(self, rc, out, req_fail, nr_fail):
    self.assertEqual(self._run_main(), (rc, out))
    with open('shepherd_report.json', 'rb') as f:
      raw = f.read()
    report = json.loads(raw.decode('utf-8'))
    self.assertEqual(
        (report['test_failures'], report['non_required_test_failures']),
        (req_fail, nr_fail))
    return raw, report

  def _assert_parser_exit(self, fn, rc):
    stderr = io.StringIO()
    with contextlib.redirect_stderr(stderr), self.assertRaises(
        SystemExit) as ctx:
      fn()
    self.assertEqual(ctx.exception.code, 1)
    self.assertEqual(stderr.getvalue(),
                     f'::error::junit_mini_parser.py failed (exit {rc}).\n')

  def test_non_required_targets(self):
    items = (
        '[{"target": "//a/b:r1", "required": true}, {"target": "//a/b:r2"}, '
        '{"target": "//a/b:r3", "required": "false"}, '
        '{"target": "z", "required": 0}, {"target": "n", "required": null}, '
        '{"target": "//a/b:o1", "required": false}, '
        '{"target": "o2", "required": false}]')
    for raw, exp in (('', set()), (' \n', set()), ('[]', set()),
                     (items, {'o1', 'o2'})):
      with self.subTest(raw=raw):
        self.assertEqual(validate_results.non_required_targets(raw), exp)

  def test_split_xmls(self):
    xmls = [
        'results/a/o_testoutput.xml', 'results/b/o_result.xml', 'results/o.xml',
        'results/o_extra.xml', 'results/c/other_testoutput.xml', 'results/r.xml'
    ]
    req, non_req = validate_results.split_xmls(xmls, {'o'})
    self.assertEqual(req, xmls[3:])
    self.assertEqual(non_req, xmls[:3])

  def test_parse_junit_failures(self):
    self.assertEqual(validate_results.parse_junit_failures([]), {})
    self.mock_run.assert_not_called()
    for rc, payload in ((0, {
        'failing_tests': {}
    }), (1, _fail_payload('a.xml'))):
      with self.subTest(rc=rc):
        self.mock_run.return_value = _proc(rc, json.dumps(payload))
        self.assertEqual(
            validate_results.parse_junit_failures(['a.xml']), payload)
        self.assertEqual(self.mock_run.call_args[0][0],
                         [sys.executable, _JUNIT_PARSER, 'a.xml'])
        self.assertIs(self.mock_run.call_args.kwargs['check'], False)
        self.assertEqual(self.mock_run.call_args.kwargs['stdout'],
                         subprocess.PIPE)

    bad = ((2, '{"failing_tests": {}}'), (-9, '{"failing_tests": {}}'),
           (0, 'not json'), (0, '[]'), (0, '{}'),
           (0, '{"failing_tests": null}'), (0, '{"failing_tests": false}'))
    for rc, stdout in bad:
      with self.subTest(rc=rc, stdout=stdout):
        self.mock_run.return_value = _proc(rc, stdout)
        self._assert_parser_exit(
            lambda: validate_results.parse_junit_failures(['a.xml']), rc)

  def test_main_scenarios(self):
    self._assert_main_report(0, _PASS_OUT, {}, {})

    self._touch_xmls('results/nr_testoutput.xml')
    nr_fail = _fail_payload('results/nr_testoutput.xml', 'ignored')
    self.mock_run.return_value = _proc(1, json.dumps(nr_fail))
    self._assert_main_report(0, _PASS_OUT, {}, nr_fail)

    self._touch_xmls('results/d.xml', 'results/a.xml')
    self.mock_run.reset_mock()
    req_fail = _fail_payload('results/a.xml', 'échec café')
    self.mock_run.side_effect = [
        _proc(1, json.dumps(req_fail, ensure_ascii=False)),
        _proc(1, json.dumps(nr_fail)),
    ]
    raw, report = self._assert_main_report(
        1, f'{_FAIL_PREFIX}Failing jobs: none, Failed tests: 1\n', req_fail,
        nr_fail)
    self.assertEqual(
        [call_args[0][0] for call_args in self.mock_run.call_args_list], [
            [sys.executable, _JUNIT_PARSER, 'results/a.xml', 'results/d.xml'],
            [sys.executable, _JUNIT_PARSER, 'results/nr_testoutput.xml'],
        ])
    self.assertRegex(report['completed_at'],
                     r'^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$')
    expected = {
        'platform': _BASE_ENV['PLATFORM_INPUT'],
        'platform_name': _BASE_ENV['PLATFORM_NAME'],
        'workflow': _BASE_ENV['WORKFLOW_NAME'],
        'run_id': _BASE_ENV['RUN_ID'],
        'run_attempt': _BASE_ENV['RUN_ATTEMPT'],
        'run_url': _BASE_ENV['RUN_URL'],
        'completed_at': report['completed_at'],
        'checks': {
            'build': 'success'
        },
        'test_failures': req_fail,
        'non_required_test_failures': nr_fail,
    }
    self.assertEqual(raw, (json.dumps(expected, indent=2, ensure_ascii=False) +
                           '\n').encode('utf-8'))

  def test_main_needs_short_circuit_and_entrypoint(self):
    self._touch_xmls('results/req.xml', 'results/nr.xml')
    self.mock_run.return_value = _proc(2, '')
    self._assert_parser_exit(self._run_main, 2)
    self.assertEqual(self.mock_run.call_count, 1)
    self.assertFalse(os.path.exists('shepherd_report.json'))

    shutil.rmtree('results')
    os.environ['NEEDS_JSON'] = (
        '{"build": {"result": "failure"}, "prep": {"result": "success"}, '
        '"lint": {"result": "cancelled"}, "extra": {"result": "skipped"}}')
    self.assertEqual(
        self._run_main(),
        (1, f'{_FAIL_PREFIX}Failing jobs: build, lint, Failed tests: 0\n'))

    os.environ['NEEDS_JSON'] = '{}'
    os.environ['EXPECTED_TESTS_JSON'] = ''
    stdout = io.StringIO()
    with contextlib.redirect_stdout(stdout), self.assertRaises(
        SystemExit) as ctx:
      runpy.run_path(_SCRIPT_PATH, run_name='__main__')
    self.assertEqual((ctx.exception.code, stdout.getvalue()), (0, _PASS_OUT))
