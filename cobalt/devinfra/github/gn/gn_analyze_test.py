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
"""Unit tests for gn_analyze.py."""

import contextlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from unittest import mock

import gn_analyze

_BUILD_NINJA = textwrap.dedent("""\
    subninja toolchain.ninja
    build blink_web_tests: phony phony/blink_web_tests
    build system_webview_apk: phony $
        phony/android_webview/system_webview_apk
    build $:blink_tests: phony phony/blink_web_tests
    build $:blink_web_tests: phony phony/blink_web_tests
    build android_webview$:system_webview_apk: phony $
        phony/android_webview/system_webview_apk
    build cobalt$:gn_all: phony phony/cobalt/gn_all
    build content/shell$:content_shell: phony ./content_shell
    build chrome/test/chromedriver$:chromedriver_server: phony $
        phony/chrome/test/chromedriver/chromedriver_server
    build third_party/breakpad$:dump_syms: phony $
        phony/third_party/breakpad/dump_syms
    build cobalt/updater$:crash_sandbox_loaded_content: phony $
        phony/cobalt/updater/crash_sandbox_loaded_content
    """)

_TOOLCHAIN_NINJA = textwrap.dedent("""\
    build phony/cobalt/gn_all: phony ./content_shell dump_syms || phony/deps
    build chromedriver.debug chromedriver | extra: __cd_rule | input
    build phony/chrome/test/chromedriver/chromedriver_server: $
        phony chromedriver.debug chromedriver || phony/order_only
    build dump_syms: copy clang_x64/dump_syms
    build phony/third_party/breakpad/dump_syms: phony dump_syms
    """)


class TestGnAnalyze(unittest.TestCase):
  """Tests target resolution, header expansion, and fail-fast gn analyze."""

  def setUp(self) -> None:
    self.tmp = Path(tempfile.mkdtemp())
    self.addCleanup(shutil.rmtree, self.tmp, True)
    self.out_dir = self.tmp / 'out'
    self.out_dir.mkdir()
    (self.out_dir / 'build.ninja').write_text(_BUILD_NINJA, encoding='utf-8')
    (self.out_dir / 'toolchain.ninja').write_text(
        _TOOLCHAIN_NINJA, encoding='utf-8')
    self.changed = self.tmp / 'changed.txt'

  def _run(self, extra_args=(), status='No dependency', payload_out=None):

    def fake_run(cmd, **_kwargs):
      if cmd[0] == 'gn':
        out = payload_out if payload_out is not None else {'status': status}
        Path(cmd[4]).write_text(json.dumps(out), encoding='utf-8')
        return subprocess.CompletedProcess(cmd, 0)
      return subprocess.CompletedProcess(cmd, 0, stdout='cobalt/a.cc\n')

    stdout = io.StringIO()
    with mock.patch('gn_analyze.subprocess.run', side_effect=fake_run), \
        contextlib.redirect_stdout(stdout):
      rc = gn_analyze.main([
          '--out-dir',
          str(self.out_dir),
          '--changed-files',
          str(self.changed),
          '--targets',
          '["cobalt:gn_all", "chromedriver"]',
          *extra_args,
      ])
    return rc, stdout.getvalue().strip()

  def test_resolve_targets_handles_continuations_and_order_only_deps(self):
    resolved = gn_analyze.resolve_targets(self.out_dir, [
        'cobalt:gn_all',
        'blink_web_tests',
        'system_webview_apk',
        'content_shell',
        'chromedriver',
        'dump_syms',
        'crash_sandbox_loaded_content',
    ])
    self.assertEqual(
        resolved, {
            'cobalt:gn_all':
                '//cobalt:gn_all',
            'blink_web_tests':
                '//:blink_web_tests',
            'system_webview_apk':
                '//android_webview:system_webview_apk',
            'content_shell':
                '//content/shell:content_shell',
            'chromedriver':
                '//chrome/test/chromedriver:chromedriver_server',
            'dump_syms':
                '//third_party/breakpad:dump_syms',
            'crash_sandbox_loaded_content':
                '//cobalt/updater:crash_sandbox_loaded_content',
        })

  def test_unknown_short_target_fails_fast(self):
    with self.assertRaises(ValueError):
      gn_analyze.resolve_targets(self.out_dir, ['missing_target'])

  def test_missing_inputs_fail_fast(self):
    with self.assertRaises(FileNotFoundError):
      self._run()
    self.changed.write_text('README.md\n', encoding='utf-8')
    (self.out_dir / 'build.ninja').unlink()
    with self.assertRaises(FileNotFoundError):
      self._run()

  def test_always_run_short_circuits_without_gn(self):
    self.changed.write_text('.github/workflows/main.yaml\n', encoding='utf-8')
    rc, out = self._run(extra_args=['--always-run', r'^\.github/'])
    self.assertEqual((rc, out), (0, 'true'))
    self.assertFalse((self.out_dir / 'analyze_in.json').exists())

  def test_empty_changed_files_returns_no_dependency(self):
    self.changed.write_text('', encoding='utf-8')
    rc, out = self._run(status='No dependency')
    self.assertEqual((rc, out), (0, 'false'))
    payload = json.loads(
        (self.out_dir / 'analyze_in.json').read_text(encoding='utf-8'))
    self.assertEqual(payload['files'], [])

  def test_header_expansion_and_test_targets_json(self):
    self.changed.write_text('cobalt/a.h\n', encoding='utf-8')
    tt_json = self.tmp / 'test_targets.json'
    tt_json.write_text(
        json.dumps([
            {
                'TODO': 'metadata'
            },
            {
                'target': 'base:base_unittests'
            },
            {
                'internal_target': '//internal:e2e'
            },
        ]),
        encoding='utf-8',
    )
    rc, out = self._run(
        extra_args=['--test-targets-json', str(tt_json)],
        status='Found dependency',
    )
    self.assertEqual((rc, out), (0, 'true'))
    payload = json.loads(
        (self.out_dir / 'analyze_in.json').read_text(encoding='utf-8'))
    self.assertEqual(
        payload, {
            'files': ['//cobalt/a.cc', '//cobalt/a.h'],
            'test_targets': ['//base:base_unittests'],
            'additional_compile_targets': [
                '//chrome/test/chromedriver:chromedriver_server',
                '//cobalt:gn_all',
            ],
        })

  def test_gn_analyze_error_and_invalid_targets_fail_fast(self):
    self.changed.write_text('cobalt/a.cc\n', encoding='utf-8')
    for bad_out in (
        {
            'error': 'Invalid targets',
            'invalid_targets': ['//bad:target']
        },
        {
            'status': 'Unknown'
        },
    ):
      with self.assertRaises(ValueError):
        self._run(payload_out=bad_out)


if __name__ == '__main__':
  unittest.main()
