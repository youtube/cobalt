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
"""Unit tests for generate_expected_test_targets_json."""

import contextlib
import io
import json
import os
import runpy
import shutil
import tempfile
import unittest
from unittest import mock

import generate_expected_test_targets_json as mod

_SCRIPT = os.path.join(
    os.path.dirname(os.path.abspath(__file__)),
    'generate_expected_test_targets_json.py',
)
_ALL_TRUE = {
    'TEST_ON_HOST': 'true',
    'TEST_ON_DEVICE': 'true',
    'TEST_E2E': 'true',
    'TEST_YTS': 'true',
    'TEST_YTS_PLAYBACK': 'true',
    'TEST_YTS_WPT': 'true',
    'TEST_YTS_FINCH': 'true',
    'LABELS': '["yts_playback_test"]',
    'IS_NON_DRAFT_PULL_REQUEST': 'true',
}


def _t(runs_on, test_type, **kw):
  return {'runs_on': runs_on, 'test_type': test_type, **kw}


_TARGETS = [
    _t('device', 'e2e_test', target=None),
    _t('device', 'gtest', target=0, internal_target='bad'),
    _t('device',
       'e2e_test',
       target=False,
       internal_target='f:e1',
       required=False),
    _t('device',
       'yts_test',
       target=None,
       internal_target='f:y1',
       required='false'),
    _t('device', 'yts_test', target='', note='café', required=False),
    _t('device', 'yts_playback_test', target='f:p1'),
    _t('device', 'yts_wpt_test', internal_target='f:w1', required=0),
    _t('device', 'yts_finch_test', target='f:f1', required=None),
    _t('device', 'browsertest', target='f:db'),
    _t('host', 'gtest', target='f:hg'),
    _t('host', 'junit', target='f:hj'),
    _t('host', 'browsertest', target='f:hb'),
    _t('other', 'gtest', target='f:og'),
]


def _m(suite, ttype, gtype, coe):
  return (f'{{"platform":"pa","name":"inc","config":"devel","suite":"{suite}",'
          f'"target_test_type":"{ttype}","gateway_test_type":"{gtype}",'
          f'"continue_on_error":{coe}}}')


def _e(runs_on, test_type, rest):
  return f'{{"runs_on":"{runs_on}","test_type":"{test_type}",{rest}}}'


class GenerateExpectedTestTargetsJsonTest(unittest.TestCase):

  def setUp(self):
    self.ws = tempfile.mkdtemp()
    self.addCleanup(shutil.rmtree, self.ws)
    self.out = os.path.join(self.ws, 'out')
    with open(self.out, 'w', encoding='utf-8'):
      pass
    self.cfg_dir = os.path.join(self.ws, '.github', 'config')
    os.makedirs(self.cfg_dir)
    self.base = {
        'GITHUB_WORKSPACE': self.ws,
        'GITHUB_OUTPUT': self.out,
        'PLATFORM': 'plat',
    }
    self._cfg({'platforms': ['pa'], 'includes': [{'name': 'inc'}]})

  def _cfg(self, data):
    path = os.path.join(self.cfg_dir, 'plat.json')
    with open(path, 'w', encoding='utf-8') as f:
      json.dump(data, f)
    return path

  def _targets(self, targets):
    tdir = os.path.join(self.ws, 'cobalt/build/testing/targets/pa')
    os.makedirs(tdir, exist_ok=True)
    path = os.path.join(tdir, 'test_targets.json')
    with open(path, 'w', encoding='utf-8') as f:
      json.dump(targets, f)

  def _run(self, extra):
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
      rc = mod.main(dict(self.base, **extra))
    with open(self.out, encoding='utf-8') as f:
      return rc, buf.getvalue(), f.read()

  def test_all_enabled_happy_path(self):
    self._targets(_TARGETS)
    rc, stdout, out = self._run(_ALL_TRUE)
    matrix = ','.join([
        _m('e2e', 'e2e_test', 'e2e_test', 'true'),
        _m('yts', 'yts_test', 'yts_test', 'false'),
        _m('yts_playback', 'yts_playback_test', 'yts_test', 'false'),
        _m('yts_wpt', 'yts_wpt_test', 'e2e_test', 'false'),
        _m('yts_finch', 'yts_finch_test', 'yts_test', 'false'),
    ])
    expected = ','.join([
        _e('device', 'gtest', '"target":0,"required":true'),
        _e('device', 'e2e_test', '"target":"f:e1","required":false'),
        _e('device', 'yts_test', '"target":"f:y1","required":true'),
        _e('device', 'yts_test', '"target":"","note":"café","required":false'),
        _e('device', 'yts_playback_test', '"target":"f:p1","required":true'),
        _e('device', 'yts_wpt_test', '"required":true,"target":"f:w1"'),
        _e('device', 'yts_finch_test', '"target":"f:f1","required":true'),
        _e('host', 'gtest', '"target":"f:hg","required":true'),
        _e('host', 'junit', '"target":"f:hj","required":true'),
    ])
    want = (f'run_on_device_test=true\ninternal_test_matrix=[{matrix}]\n'
            f'expected_tests_json=[{expected}]\n')
    self.assertEqual((rc, stdout, out), (0, want, want))

  def test_nothing_enabled_and_omitted_suite(self):
    self._targets(_TARGETS)
    want = ('run_on_device_test=false\ninternal_test_matrix=[]\n'
            'expected_tests_json=[]\n')
    self.assertEqual(self._run({})[::2], (0, want))
    os.truncate(self.out, 0)
    self._targets([_t('host', 'e2e_test', target='x')])
    env = {'TEST_E2E': 'true', 'IS_NON_DRAFT_PULL_REQUEST': 'true'}
    self.assertEqual(self._run(env)[::2], (0, want))

  def test_missing_targets(self):
    self._cfg({'platforms': ['pa']})
    env = {'TEST_ON_DEVICE': 'true', 'IS_NON_DRAFT_PULL_REQUEST': 'true'}
    want = ('run_on_device_test=true\ninternal_test_matrix=[]\n'
            'expected_tests_json=[]\n')
    self.assertEqual(self._run(env)[::2], (0, want))
    msg = ('::error::Missing cobalt/build/testing/targets/pa/'
           'test_targets.json while internal test suites are enabled '
           'for pa.\n')
    for key in ('TEST_E2E', 'TEST_YTS', 'TEST_YTS_PLAYBACK', 'TEST_YTS_WPT',
                'TEST_YTS_FINCH'):
      with self.subTest(key=key):
        os.truncate(self.out, 0)
        self.assertEqual(self._run({key: 'true'}), (1, msg, ''))

  def test_include_name_validation(self):
    self._targets([])
    for inc in ({'name': None}, {'name': False}, {}):
      with self.subTest(inc=inc):
        cfg_path = self._cfg({'platforms': ['pa'], 'includes': [inc]})
        msg = f'::error::Missing includes[0].name in {cfg_path}.\n'
        self.assertEqual(self._run({}), (1, msg, ''))
    for valid in ('', 0):
      with self.subTest(valid=valid):
        os.truncate(self.out, 0)
        self._cfg({'platforms': ['pa'], 'includes': [{'name': valid}]})
        rc, _, out = self._run({})
        self.assertEqual(rc, 0)
        self.assertIn('internal_test_matrix=[]\n', out)

  def test_device_test_types_to_run_gates(self):

    def c(name, enabled, **env):
      return name, env, enabled

    all_suites = dict.fromkeys(('TEST_E2E', 'TEST_YTS', 'TEST_YTS_PLAYBACK',
                                'TEST_YTS_WPT', 'TEST_YTS_FINCH'), 'true')
    cases = [
        c('runtest', {'gtest'}, TEST_ON_DEVICE='true', LABELS='["runtest"]'),
        c('nightly', {'e2e_test'}, TEST_E2E='true', RUN_ODT_ON_NIGHTLY='true'),
        c('push_odt', {'yts_test', 'yts_finch_test'},
          TEST_YTS='true',
          TEST_YTS_FINCH='true',
          RUN_ODT_ON_PUSH='true'),
        c('pr_wpt', {'yts_wpt_test'},
          TEST_YTS_WPT='true',
          IS_NON_DRAFT_PULL_REQUEST='true'),
        c('sched_wpt', {'yts_wpt_test'},
          TEST_YTS_WPT='true',
          IS_NIGHTLY_OR_SCHEDULE='true'),
        c('push_wpt', {'yts_wpt_test'}, TEST_YTS_WPT='true', IS_PUSH='true'),
        c('playback', {'yts_playback_test'},
          TEST_YTS_PLAYBACK='true',
          LABELS='["yts_playback_test"]'),
        c('no_triggers', set(), **all_suites),
        c('playback_label_only', set(), LABELS='["yts_playback_test"]'),
        c('blank_labels', set(), TEST_ON_DEVICE='true', LABELS=''),
        c('ws_labels', set(), TEST_ON_DEVICE='true', LABELS='   '),
        c('non_true',
          set(),
          TEST_ON_DEVICE='True',
          TEST_E2E='false',
          TEST_YTS='null',
          IS_NON_DRAFT_PULL_REQUEST='true'),
    ]
    for name, env, enabled in cases:
      with self.subTest(name=name):
        flags = mod.device_test_types_to_run(env)
        self.assertEqual({k for k, v in flags.items() if v}, enabled)

  def test_main_entrypoint(self):
    with mock.patch.dict(os.environ, self.base, clear=True):
      buf = io.StringIO()
      with contextlib.redirect_stdout(buf):
        with self.assertRaises(SystemExit) as ctx:
          runpy.run_path(_SCRIPT, run_name='__main__')
    self.assertEqual(ctx.exception.code, 0)
    self.assertIn('run_on_device_test=false\n', buf.getvalue())


if __name__ == '__main__':
  unittest.main()
