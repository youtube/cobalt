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
"""Runs every rule case in `testdata/errors` and `testdata/ok`."""

import collections
import os
import re
import shlex
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

_TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
_TOOLS_DIR = os.path.dirname(os.path.dirname(_TESTS_DIR))
for _p in (_TOOLS_DIR, _TESTS_DIR):
  if _p not in sys.path:
    sys.path.insert(0, _p)

# Reason: sys.path must be configured before importing local test helper.
# pylint: disable=wrong-import-position
import testing_util
# pylint: enable=wrong-import-position

_EXPECT_RE = re.compile(
    r'^\s*//\s*expect:\s*(-|\d+)\s*:\s*(error|warning)\s*:\s*'
    r'\[(-|[RG]\d+\.\d+)\]\s*$')
# A comment that starts as an expectation: it has to be a whole one.
_EXPECT_START_RE = re.compile(r'^\s*//\s*expect\b')
_ARGS_RE = re.compile(r'^\s*//\s*args:\s*(.+?)\s*$')
_CLI_FILES_RE = re.compile(r'^\s*//\s*cli-files:\s*(.+?)\s*$')
_NO_RUNTIME_RE = re.compile(r'^\s*//\s*no-runtime\s*$')
_DECLARES_RUNTIME_RE = re.compile(r'^\s*interface\s+runtime\b')

_DIAG_POS_RE = re.compile(r'^(.+?):(\d+):(\d+):\s*(error|warning):\s*'
                          r'(?:\[([RG]\d+\.\d+)\]\s*)?(.*)$')
_DIAG_GLOBAL_RE = re.compile(
    r'^widl_gen:\s*(error|warning):\s*(?:\[([RG]\d+\.\d+)\]\s*)?(.*)$')

# Cases whose raw bytes (bare CR, invalid UTF-8) would be rejected or rewritten
# by pre-commit hooks if checked into `testdata/errors/`.
_SYNTHETIC_ERROR_CASES = {
    'r4_1_control_char_in_comment.widl':
        (b'// expect: 3: error: [R4.1]\n'
         b'interface r4_1_control_char_in_comment {\n'
         b'// comment with bare CR\rinjected();\n'
         b'}\n'),
    'r4_1_non_utf8.widl': (b'// expect: 0: error: [R4.1]\n'
                           b'// invalid byte: \xff\n'
                           b'interface r4_1_non_utf8 {}\n'),
}


def _parse_case_bytes(raw_bytes, base_name, multi_file):
  """Extracts expectations and runner directives from one case input file."""
  raw = raw_bytes.decode('latin-1')
  expects = collections.Counter()
  malformed = []
  extra_args = []
  cli_files = None
  no_runtime = False
  declares_runtime = False

  for line in raw.split('\n'):
    m_exp = _EXPECT_RE.match(line)
    if m_exp:
      line_tok, sev, rule = m_exp.groups()
      line_no = 0 if line_tok == '-' else int(line_tok)
      file_key = '' if line_no == 0 else (base_name if multi_file else '')
      expects[(file_key, line_no, sev, rule)] += 1
      continue
    if _EXPECT_START_RE.match(line):
      malformed.append(line.strip())
      continue
    m_args = _ARGS_RE.match(line)
    if m_args:
      extra_args.extend(shlex.split(m_args.group(1)))
      continue
    m_cf = _CLI_FILES_RE.match(line)
    if m_cf:
      cli_files = shlex.split(m_cf.group(1))
      continue
    if _NO_RUNTIME_RE.match(line):
      no_runtime = True
      continue
    stripped = line.split('//', 1)[0]
    if _DECLARES_RUNTIME_RE.match(stripped):
      declares_runtime = True

  return {
      'expects': expects,
      'malformed': malformed,
      'extra_args': extra_args,
      'cli_files': cli_files,
      'no_runtime': no_runtime,
      'declares_runtime': declares_runtime,
  }


def _parse_stderr_diagnostics(stderr_text, case_file_base, multi_file):
  """Counts the `(file_key, line, severity, rule)` of `widl_gen`'s stderr."""
  diags = collections.Counter()
  has_traceback = 'Traceback (most recent call last):' in stderr_text
  for line in stderr_text.splitlines():
    m_pos = _DIAG_POS_RE.match(line)
    if m_pos:
      fpath, line_s, _, sev, rule, _ = m_pos.groups()
      base = os.path.basename(fpath)
      line_no = int(line_s)
      if multi_file:
        file_key = base
      else:
        file_key = '' if base == case_file_base else base
      diags[(file_key, line_no, sev, rule or '-')] += 1
      continue
    m_glob = _DIAG_GLOBAL_RE.match(line)
    if m_glob:
      sev, rule, _ = m_glob.groups()
      diags[('', 0, sev, rule or '-')] += 1
  return diags, has_traceback


def _execute_rule_case(test_case, entry_path, expect_clean_ok=False):
  """Runs one stored file or directory rule case and asserts diagnostics."""
  is_dir = os.path.isdir(entry_path)
  if is_dir:
    all_files = sorted(
        os.path.join(entry_path, fn)
        for fn in os.listdir(entry_path)
        if not fn.startswith('.'))
    multi_file = True
    include_root = entry_path
    case_base = ''
  else:
    all_files = [entry_path]
    multi_file = False
    include_root = testing_util.TESTDATA_DIR
    case_base = os.path.basename(entry_path)

  expects = collections.Counter()
  extra_args = []
  cli_files_override = None
  no_runtime = False
  declares_runtime = False

  for fpath in all_files:
    with open(fpath, 'rb') as f:
      raw_bytes = f.read()
    info = _parse_case_bytes(raw_bytes, os.path.basename(fpath), multi_file)
    expects += info['expects']
    test_case.assertEqual(info['malformed'], [],
                          f'{fpath}: not a whole // expect: line')
    extra_args.extend(info['extra_args'])
    if info['cli_files'] is not None:
      cli_files_override = info['cli_files']
    if info['no_runtime']:
      no_runtime = True
    if info['declares_runtime']:
      declares_runtime = True

  if expect_clean_ok:
    test_case.assertFalse(expects,
                          f'Passing test {entry_path} must have no // expect:')
  else:
    test_case.assertTrue(
        expects, f'Error case {entry_path} must have at least one // expect:')

  if is_dir:
    if cli_files_override is not None:
      cli_paths = [os.path.join(entry_path, fn) for fn in cli_files_override]
    else:
      cli_paths = [p for p in all_files if p.endswith('.widl')]
  else:
    cli_paths = [entry_path]

  if not no_runtime and not declares_runtime:
    cli_paths = [testing_util.DEFAULT_RUNTIME_PATH] + cli_paths

  werror = '--werror' in extra_args
  has_err = any(sev == 'error' for (_, _, sev, _) in expects)
  has_warn = any(sev == 'warning' for (_, _, sev, _) in expects)
  expected_rc = 1 if (has_err or (werror and has_warn)) else 0

  argv = ['--include-root=' + include_root] + extra_args + cli_paths
  rc, _, stderr_text = testing_util.run_widl_gen_inproc(argv)
  actual_diags, has_traceback = _parse_stderr_diagnostics(
      stderr_text, case_base, multi_file=multi_file)

  # Counted: a diagnostic that is given twice is not the one that is expected.
  if has_traceback or rc != expected_rc or actual_diags != expects:
    test_case.fail(f'Case failed: {entry_path}\n'
                   f'  argv: {argv}\n'
                   f'  expected rc={expected_rc}, actual rc={rc}, '
                   f'traceback={has_traceback}\n'
                   f'  expected diags: {sorted(expects.elements())}\n'
                   f'  actual diags:   {sorted(actual_diags.elements())}\n'
                   f'  stderr:\n{stderr_text.rstrip()}')


def _execute_synthetic_case(test_case, filename, raw_bytes):
  """Materializes a hook-unsafe case in a temporary directory and runs it."""
  with tempfile.TemporaryDirectory() as tmp:
    case_path = os.path.join(tmp, filename)
    with open(case_path, 'wb') as f:
      f.write(raw_bytes)
    _execute_rule_case(test_case, case_path, expect_clean_ok=False)


def _method_suffix(entry_name):
  stem = entry_name[:-5] if entry_name.endswith('.widl') else entry_name
  return re.sub(r'[^A-Za-z0-9_]', '_', stem)


class ErrorRuleCasesTest(unittest.TestCase):
  """All error/warning rule cases (stored + 2 runtime-synthesized)."""


class OkRuleCasesTest(unittest.TestCase):
  """All valid boundary rule cases."""


def _register_cases():
  """Attaches one `test_<case>` method per error case and per ok case."""
  err_entries = sorted(
      fn for fn in os.listdir(testing_util.ERRORS_DIR)
      if not fn.startswith('.'))
  for entry in err_entries:
    path = os.path.join(testing_util.ERRORS_DIR, entry)
    method_name = f'test_error_{_method_suffix(entry)}'

    def _make_err(case_path):
      return lambda self: _execute_rule_case(
          self, case_path, expect_clean_ok=False)

    setattr(ErrorRuleCasesTest, method_name, _make_err(path))

  for filename, payload in sorted(_SYNTHETIC_ERROR_CASES.items()):
    method_name = f'test_error_{_method_suffix(filename)}'

    def _make_synth(fn, data):
      return lambda self: _execute_synthetic_case(self, fn, data)

    setattr(ErrorRuleCasesTest, method_name, _make_synth(filename, payload))

  ok_entries = sorted(
      fn for fn in os.listdir(testing_util.OK_DIR) if not fn.startswith('.'))
  for entry in ok_entries:
    path = os.path.join(testing_util.OK_DIR, entry)
    method_name = f'test_ok_{_method_suffix(entry)}'

    def _make_ok(case_path):
      return lambda self: _execute_rule_case(
          self, case_path, expect_clean_ok=True)

    setattr(OkRuleCasesTest, method_name, _make_ok(path))


_register_cases()


class RuleCasesAreThereTest(unittest.TestCase):
  """The cases are found: an empty directory would pass every test."""

  def test_number_of_cases(self):

    def count(cls, prefix):
      return len([name for name in dir(cls) if name.startswith(prefix)])

    self.assertGreaterEqual(count(ErrorRuleCasesTest, 'test_error_'), 277)
    self.assertGreaterEqual(count(OkRuleCasesTest, 'test_ok_'), 23)


if __name__ == '__main__':
  unittest.main()
