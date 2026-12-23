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
"""Unit tests for check_failed_tests."""

import contextlib
import glob
import io
import os
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_failed_tests  # pylint: disable=wrong-import-position

_PARSER = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'cobalt',
    'tools', 'junit_mini_parser.py')
_BANNER = '\n'.join(check_failed_tests.BANNER) + '\n'
_SUMMARY = '10 of 11 tests passed (1 skipped).\n'
_FAILED = '::error::unittests has 2 failed test(s).\n'


@mock.patch.object(check_failed_tests, '_JUNIT_PARSER', _PARSER)
class CheckFailedTestsTest(unittest.TestCase):

  def setUp(self):
    self.tmp = tempfile.mkdtemp()
    self.addCleanup(shutil.rmtree, self.tmp)

  def touch(self, name: str, content: str = '') -> str:
    path = os.path.join(self.tmp, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='') as f:
      f.write(content)
    return path

  def run_main(self, xml: str = '<testsuites/>', **overrides: str):
    env = {
        'TESTS_FAILED': '0',
        'TESTS_PASSED': '10',
        'TESTS_SKIPPED': '1',
        'TESTS_TOTAL': '11',
        'TARGET_NAME': 'unittests',
        'GTEST_SHARDS': '1',
        'RESULTS_GLOB': self.touch('a.xml', xml),
        'LOG_GLOB': self.touch('a.log'),
        **overrides,
    }
    stdout = io.StringIO()
    with contextlib.redirect_stdout(stdout):
      exit_code = check_failed_tests.main(env)
    return exit_code, stdout.getvalue()

  def test_expand_globs(self):
    root_xml = self.touch('a.xml')
    nested_xml = self.touch('sub/b.xml')
    self.touch('.hidden.xml')
    xml_glob = os.path.join(self.tmp, '*.xml')
    missing = os.path.join(self.tmp, 'missing.xml')
    self.assertEqual(
        check_failed_tests.expand_globs(os.path.join(self.tmp, '**/*.xml')),
        [root_xml, nested_xml])
    self.assertEqual(
        check_failed_tests.expand_globs(f' {missing}\n{xml_glob} '),
        [missing, root_xml])
    self.assertEqual(check_failed_tests.expand_globs(missing + '*'), [])
    with mock.patch.object(glob, 'glob', return_value=['b.xml', 'a.xml']):
      self.assertEqual(
          check_failed_tests.expand_globs('*.xml'), ['a.xml', 'b.xml'])

  def test_pass(self):
    self.assertEqual(self.run_main(), (0, _SUMMARY))

  def test_shard_mismatch(self):
    self.assertEqual(
        self.run_main(GTEST_SHARDS='0'),
        (1, '::error::Some targets may have failed to run. '
         'Found 1 test results, 1 logs, expected 0.\n' + _SUMMARY))
    self.touch('b.log')
    self.assertEqual(
        self.run_main(
            GTEST_SHARDS='2', LOG_GLOB=f'{self.tmp}/*.log', TESTS_FAILED='2'),
        (1, '::error::Some targets likely crashed. '
         'Found 1 test results, 2 logs, expected 2.\n' + _BANNER + _FAILED +
         _SUMMARY))

  def test_failed_tests_listed(self):
    xml_a = ('<testsuites><testsuite name="S"><testcase name="Ok"/>'
             '<testcase name="Multi"><failure message="m">a\n\nb</failure>'
             '</testcase></testsuite></testsuites>')
    xml_b = ('<testsuites><testsuite name="T"><testcase name="Bare">'
             '<error/></testcase></testsuite></testsuites>')
    rel_a = os.path.relpath(os.path.join(self.tmp, 'a.xml'))
    rel_b = os.path.relpath(self.touch('b.xml', xml_b))
    self.assertEqual(
        self.run_main(
            xml_a,
            RESULTS_GLOB=os.path.join(self.tmp, '*.xml'),
            GTEST_SHARDS='2',
            TESTS_FAILED='2'),
        (1, _BANNER + f'{rel_a}\n'
         '  [  FAILED  ] S.Multi\n    m\n    a\n    \n    b\n\n'
         f'{rel_b}\n  [  FAILED  ] T.Bare\n\n' + _FAILED + _SUMMARY))

  def test_no_listing_when_parser_passes_or_crashes(self):
    for xml in ('<testsuites/>', 'not xml'):
      self.assertEqual(
          self.run_main(xml, TESTS_FAILED='1'),
          (1, _BANNER + _FAILED.replace('2', '1') + _SUMMARY))

  def test_parser_skipped_without_result_files(self):
    os.mkdir(os.path.join(self.tmp, 'dir.xml'))
    for results_glob, shards in (('*.nope', '0'), ('missing.xml', '1'),
                                 ('dir.xml', '1')):
      with mock.patch.object(subprocess, 'run') as run:
        self.assertEqual(
            self.run_main(
                RESULTS_GLOB=os.path.join(self.tmp, results_glob),
                GTEST_SHARDS=shards,
                TESTS_FAILED='2'), (1, _BANNER + _FAILED + _SUMMARY))
      run.assert_not_called()

  def test_empty_summary_outputs(self):
    self.assertEqual(
        self.run_main(
            TESTS_FAILED='', TESTS_PASSED='', TESTS_SKIPPED='', TESTS_TOTAL=''),
        (0, ' of  tests passed ( skipped).\n'))

  def test_entrypoint(self):
    env = dict.fromkeys([
        'RESULTS_GLOB', 'LOG_GLOB', 'TESTS_FAILED', 'TESTS_PASSED',
        'TESTS_SKIPPED', 'TESTS_TOTAL'
    ], '')
    env['GTEST_SHARDS'] = '0'
    with mock.patch.dict(os.environ, env, clear=True), \
        self.assertRaises(SystemExit) as cm:
      with contextlib.redirect_stdout(io.StringIO()):
        runpy.run_path(check_failed_tests.__file__, run_name='__main__')
    self.assertEqual(cm.exception.code, 0)
    del env['TESTS_FAILED']
    with self.assertRaisesRegex(KeyError, 'TESTS_FAILED'):
      check_failed_tests.main(env)


if __name__ == '__main__':
  unittest.main()
