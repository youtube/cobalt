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
"""Tests for run_host_gtest.py."""

from __future__ import annotations

import ast
import io
import json
import os
from pathlib import Path
import signal
import sys
import tempfile
import textwrap
import unittest
from unittest import mock
import xml.etree.ElementTree as ET

_TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
if _TOOLS_DIR not in sys.path:
  sys.path.insert(0, _TOOLS_DIR)

# pylint: disable=wrong-import-position
import run_host_gtest
# pylint: enable=wrong-import-position


def _entry(status='SUCCESS', ms=10, snippet=''):
  return {'status': status, 'elapsed_time_ms': ms, 'output_snippet': snippet}


class TestRunHostGtest(unittest.TestCase):
  """Unit tests for Android host GTest runner and XML conversion."""

  def test_python38_ast_and_cli_basics(self):
    src = Path(_TOOLS_DIR, 'run_host_gtest.py').read_text(encoding='utf-8')
    tree = ast.parse(src, filename='run_host_gtest.py', feature_version=(3, 8))
    self.assertTrue(
        any(
            isinstance(n, ast.ImportFrom) and n.module == '__future__' and any(
                a.name == 'annotations' for a in n.names) for n in tree.body))
    attrs = {n.attr for n in ast.walk(tree) if isinstance(n, ast.Attribute)}
    self.assertFalse(attrs & {'removesuffix', 'removeprefix', 'is_relative_to'})
    root = str(Path(_TOOLS_DIR).resolve().parents[3])
    self.assertEqual(run_host_gtest._DEFAULT_SRC_DIR, root)  # pylint: disable=protected-access
    with mock.patch('sys.stdout', new_callable=io.StringIO) as out:
      self.assertEqual(run_host_gtest.run_host_gtest(['--help']), 0)
    self.assertIn('--src-dir', out.getvalue())

  def test_infer_suite_and_strip_wrapper_args(self):
    infer = run_host_gtest.infer_suite
    for args, expect in ((('s', '/a/url.apk', 'net.xml', ()),
                          's'), ((None, '/a/base_unittests-debug.apk', None,
                                  ()), 'base_unittests'),
                         ((None, '/a/nplb-debug_incremental.apk', None, ()),
                          'nplb'), ((None, '/a/build.apk',
                                     'bssl_shard_1_results.xml', ()),
                                    'bssl'), ((None, '/a/test.apk', 'out.xml',
                                               ['cobalt_browsertests_loader']),
                                              'cobalt_browsertests_loader'),
                         ((None, '/a/build.apk', 'results.xml', ()), None),
                         ((None, '/a/build.apk', 'test_detail.xml', ()), None)):
      self.assertEqual(infer(*args), expect)
    # pylint: disable=protected-access
    self.assertEqual(
        run_host_gtest._strip_wrapper_args([
            'cobalt_browsertests', 'url_unittests', '--gtest_output=xml:/a.xml',
            '--gtest-output', 'xml:/b.xml', '--gtest_filter=-Slow*', '-v'
        ], 'url_unittests'), ['--gtest_filter=-Slow*', '-v'])

  def test_stage_shared_depot_tools_cache_eviction_and_fallback(self):
    stage = run_host_gtest.stage_shared_depot_tools
    with tempfile.TemporaryDirectory() as tmp:
      cache = os.path.join(tmp, 'dt_cache')

      def make_dt(ver: str) -> str:
        dt = Path(tmp, f'src_{ver}')
        dt.mkdir(exist_ok=True)
        (dt / 'cipd_manifest.versions').write_text(ver, encoding='utf-8')
        vpy = dt / 'vpython3'
        vpy.write_text('#!/bin/sh\n', encoding='utf-8')
        vpy.chmod(0o755)
        return str(dt)

      plain = Path(tmp, 'plain')
      plain.mkdir()
      with mock.patch.dict(os.environ, {'COBALT_DEPOT_TOOLS_CACHE_DIR': cache}):
        self.assertEqual(stage(str(plain)), str(plain))
        first = stage(make_dt('v1'))
        self.assertEqual(first, stage(make_dt('v1')))
        os.utime(first, (100.0, 100.0))
        for ver in ('v2', 'v3', 'v4'):
          self.assertNotEqual(stage(make_dt(ver)), first)
        cached = [n for n in os.listdir(cache) if n.startswith('depot_tools_')]
        self.assertEqual(len(cached), 3)
        self.assertNotIn(os.path.basename(first), cached)
        v5 = make_dt('v5')
        with mock.patch('shutil.copytree', side_effect=OSError('disk full')):
          self.assertEqual(stage(v5), v5)

  def test_convert_launcher_summary_to_xml_and_guards(self):
    conv = run_host_gtest.convert_launcher_summary_to_xml
    with tempfile.TemporaryDirectory() as tmp:
      s_path, x_path = os.path.join(tmp, 's.json'), os.path.join(tmp, 'r.xml')
      per = {
          'A.Retry': [_entry('FAILURE', 50),
                      _entry('SUCCESS', 250)],
          'A.Skip': [_entry('SKIPPED', 10)],
          'A.Crash': [_entry('CRASH', None, 'boom\x00\x08\x1b!')]
      }
      Path(s_path).write_text(
          json.dumps({
              'all_tests': ['A.Retry', 'A.Skip', 'A.Crash', 'B.Unrun'],
              'per_iteration_data': [per]
          }),
          encoding='utf-8')
      self.assertTrue(conv(s_path, x_path, exit_code=1))
      root = ET.parse(x_path).getroot()
      self.assertEqual(
          [root.attrib[k] for k in ('tests', 'failures', 'skipped', 'time')],
          ['4', '2', '1', '0.260'])
      self.assertEqual(
          root.find(".//testcase[@name='Crash']/failure").text, 'boom!')
      self.assertEqual(
          root.find(".//testcase[@name='Unrun']/failure").attrib['message'],
          'NOTRUN')
      self.assertEqual(
          root.find(".//testcase[@name='Skip']/skipped").attrib['message'],
          'SKIPPED')
      guards = ((1, {}, (), False), (1, {
          'S.P': 'SUCCESS'
      }, (), False), (0, {}, ('UNRELIABLE_RESULTS',), False), (0, {}, (), True))
      for i, (code, ran, tags, expect) in enumerate(guards):
        sp, xp = os.path.join(tmp, f's{i}.json'), os.path.join(tmp, f'x{i}.xml')
        it = {k: [_entry(v, 5)] for k, v in ran.items()}
        Path(sp).write_text(
            json.dumps({
                'all_tests': [],
                'per_iteration_data': [it],
                'global_tags': list(tags)
            }),
            encoding='utf-8')
        self.assertEqual(conv(sp, xp, exit_code=code), expect)
        self.assertEqual(os.path.isfile(xp), expect)

  def _write_runner(self, path: Path, body: str) -> None:
    path.write_text(
        '#!/usr/bin/env python3\n' + textwrap.dedent(body), encoding='utf-8')
    path.chmod(0o755)

  def test_end_to_end_test_apk_flags_tee_and_sigterm(self):
    with tempfile.TemporaryDirectory() as tmp:
      src = Path(tmp, 'src')
      out_dir, dt = src / 'out' / 'android-arm_devel', Path(tmp, 'depot_tools')
      for d in (out_dir, src / 'build/android', dt):
        d.mkdir(parents=True, exist_ok=True)
      vpy = dt / 'vpython3'
      vpy.write_text(
          '#!/bin/sh\nexport USED_VPY="$0"\nexec "$@"\n', encoding='utf-8')
      vpy.chmod(0o755)
      (dt / 'cipd_manifest.versions').write_text('v1\n', encoding='utf-8')
      probe = Path(tmp, 'probe.json')
      summary = json.dumps({'per_iteration_data': [{'S.T': [_entry(ms=12)]}]})
      runner = src / 'build/android/test_runner.py'
      self._write_runner(
          runner, f'''
        import json, os, sys
        for a in sys.argv[1:]:
          if a.startswith('--json-results-file='):
            open(a.split('=', 1)[1], 'w', encoding='utf-8').write({summary!r})
        open({str(probe)!r}, 'w', encoding='utf-8').write(json.dumps({{
            'args': sys.argv[1:], 'vpy': os.environ.get('USED_VPY'),
            'src': os.environ.get('CHROME_SRC'),
            'ld': os.environ.get('LD_LIBRARY_PATH')}}))
        print('runner stdout line')
      ''')
      cache, out_gen = os.path.join(tmp, 'cache'), os.path.join(tmp, 'gen')
      apk_blob = Path(tmp, 'blob_1234')
      apk_blob.write_text('apk', encoding='utf-8')
      apk = Path(tmp, 'apks_in', 'url_unittests-debug.apk')
      apk.parent.mkdir(parents=True, exist_ok=True)
      apk.symlink_to(apk_blob)
      base = ['--src-dir', str(src), '--output-dir', out_gen]
      with mock.patch.dict(os.environ, {'COBALT_DEPOT_TOOLS_CACHE_DIR': cache}):
        self.assertEqual(
            run_host_gtest.run_host_gtest(base + ['--apk', f'{tmp}/nope.apk']),
            1)
        rc = run_host_gtest.run_host_gtest(base + [
            '--apk',
            str(apk), '--result-xml', 'url_unittests_testoutput.xml',
            '--device-serial', 'adb-1234', '--gtest_output=xml:/sdcard/x.xml',
            '--gtest_filter=-Slow*', '--test-launcher-shard-index=0', '--',
            '--extra-flag', '-h'
        ])
      self.assertEqual(rc, 0)
      info = json.loads(probe.read_text(encoding='utf-8'))
      self.assertTrue(info['vpy'].startswith(cache))
      self.assertEqual(info['src'], os.path.abspath(str(src)))
      self.assertIn(
          os.path.join(os.path.abspath(str(out_dir)), 'starboard'), info['ld'])
      s_json = os.path.join(
          os.path.abspath(out_gen), 'test_launcher_summary.json')
      self.assertEqual(info['args'], [
          'gtest', '--output-directory',
          os.path.abspath(str(out_dir)), '--suite', 'url_unittests',
          '--use-existing-test-data', '--test-apk',
          os.path.abspath(str(apk)), '--disable-test-server',
          '--shard-timeout=600', '--gtest_filter=-Slow*',
          '--test-launcher-shard-index=0', f'--json-results-file={s_json}',
          '-d', 'adb-1234', '--', '--extra-flag', '-h'
      ])
      self.assertIn(
          'runner stdout line',
          Path(out_gen, 'test_results.txt').read_text(encoding='utf-8'))
      xml_path = os.path.join(out_gen, 'url_unittests_testoutput.xml')
      self.assertEqual(ET.parse(xml_path).getroot().attrib['tests'], '1')

      if os.name == 'posix':
        payload = json.dumps({
            'all_tests': ['S.Done', 'S.Pending'],
            'per_iteration_data': [{
                'S.Done': [_entry(ms=10)]
            }]
        })
        self._write_runner(
            runner, f'''
          import os, signal, sys, time
          out = [a.split('=', 1)[1] for a in sys.argv
                 if a.startswith('--json-results-file=')][0]
          def on_term(*_):
            open(out, 'w', encoding='utf-8').write({payload!r})
            sys.exit(87)
          signal.signal(signal.SIGTERM, on_term)
          os.kill({os.getpid()}, signal.SIGTERM)
          time.sleep(10)
        ''')
        with mock.patch.dict(os.environ,
                             {'COBALT_DEPOT_TOOLS_CACHE_DIR': cache}):
          rc = run_host_gtest.run_host_gtest(base + [
              '--apk',
              str(apk), '--result-xml', 'url_unittests_testoutput.xml', '-t',
              '120'
          ])
        self.assertEqual(rc, 128 + signal.SIGTERM)
        root = ET.parse(xml_path).getroot()
        self.assertEqual((root.attrib['tests'], root.attrib['failures']),
                         ('2', '1'))


if __name__ == '__main__':
  unittest.main()
