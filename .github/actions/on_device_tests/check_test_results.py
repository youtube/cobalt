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
"""Validates and synthesizes on-device test results downloaded from GCS."""

import argparse
import glob
import json
import os
import pathlib
import re
import shlex
import subprocess
import sys
from typing import Any, List, Mapping, Optional, Sequence

_REPO_ROOT = os.path.abspath(
    os.path.join(os.path.dirname(__file__), '..', '..', '..'))
_SCRIPTS_DIR = os.path.join(_REPO_ROOT, '.github', 'scripts')
_TEST_FILTER_SCRIPT = os.path.join(_REPO_ROOT, 'cobalt', 'devinfra', 'github',
                                   'test_filter.py')
_CRASH_REPORT_SCRIPT = os.path.join(_SCRIPTS_DIR, 'generate_crash_report.py')
_JSON_TO_XML_SCRIPT = os.path.join(_SCRIPTS_DIR, 'convert_json_to_junit_xml.py')
_MAX_SHARDS = 10
_JSON_REPORT_TEST_TYPES = ('e2e_test', 'yts_test')
_FAILURE = rb'<failure|<error'
_TEST_CASE = rb'<testcase'
_CRASH_LOG_SUFFIXES = (
    '_symbolized_crash.txt',
    '_log.txt',
    '_cobalt.log',
    '_yts.log',
    '_device_logcat.txt',
)
_EMPTY_XML = (
    '<?xml version="1.0" encoding="UTF-8"?>\n'
    '<testsuites tests="0" failures="0" errors="0" time="0"></testsuites>\n')


def _run_script(
    script: str,
    *args: str,
    check: bool = True,
    stdout: Optional[int] = None,
) -> subprocess.CompletedProcess:
  """Traces and runs a Python script."""
  command = [sys.executable, script, *args]
  print(f'+ {shlex.join(command)}', file=sys.stderr, flush=True)
  return subprocess.run(command, check=check, stdout=stdout, text=True)


def _is_skipped(
    filter_dir: str,
    target: str,
    shard: Optional[int] = None,
) -> bool:
  """Returns True if the test filter excludes every test of a target/shard."""
  args = ['--filter-dir', filter_dir, '--target', target]
  if shard is not None:
    args += ['--shard', str(shard)]
  result = _run_script(_TEST_FILTER_SCRIPT, *args, stdout=subprocess.PIPE)
  return result.stdout.rstrip('\n') == '-*'


def _find(
    directory: str,
    target: str,
    suffix: str = '.xml',
    subdirs: str = '**',
) -> List[str]:
  """Finds sorted `<target>*<suffix>` files in `subdirs` of `directory`."""
  pattern = os.path.join(
      glob.escape(directory), subdirs, f'{glob.escape(target)}*{suffix}')
  return sorted(glob.glob(pattern, recursive=True))


def _grep(paths: Sequence[str], pattern: bytes) -> bool:
  """Returns True if any file in `paths` matches `pattern`."""
  return any(
      re.search(pattern,
                pathlib.Path(path).read_bytes()) for path in paths)


def _remove(paths: Sequence[str]) -> None:
  """Removes all files in `paths`."""
  for path in paths:
    os.remove(path)


def _generate_crash_xml(results_dir: str, target: str, xml_path: str) -> None:
  """Generates a crash XML from the highest-priority log found for target."""
  for suffix in _CRASH_LOG_SUFFIXES:
    logs = _find(results_dir, target, suffix)
    if logs:
      _run_script(_CRASH_REPORT_SCRIPT, logs[0], xml_path)
      return


def _check_shard(
    results_dir: str,
    filter_dir: str,
    target: str,
    shard: int,
    run_attempt: int,
) -> bool:
  """Validates a single shard's results; returns True if the shard passed."""
  shard_dir = os.path.join(results_dir, f'shard_{shard}')
  log_path = os.path.join(shard_dir, f'{target}_log.txt')
  xml_out = os.path.join(shard_dir, f'{target}_testoutput.xml')

  if _is_skipped(filter_dir, target, shard):
    # On the initial attempt, emit a zero-test XML so result processing sees
    # the expected shard count. On retry attempts, leave skipped shards
    # untouched so download_test_results preserves the passing XML from the
    # earlier attempt.
    if run_attempt == 1:
      os.makedirs(shard_dir, exist_ok=True)
      pathlib.Path(log_path).write_text(
          'Skipped due to test filter.\n', encoding='utf-8')
      pathlib.Path(xml_out).write_text(_EMPTY_XML, encoding='utf-8')
    return True

  xml_files = _find(shard_dir, target, subdirs='')
  if not xml_files:
    print(f'Test result xml is missing for {target} shard {shard}.')
    if os.path.isfile(log_path):
      _run_script(_CRASH_REPORT_SCRIPT, log_path, xml_out)
    return False

  if _grep(xml_files, _FAILURE):
    # Double-check the result XML for failures. ODT service has been known to
    # report incorrect status.
    print(f'::error::Found failures in the test xml for {target} shard '
          f'{shard}.')
    return False

  if not _grep(xml_files, _TEST_CASE):
    # A non-skipped shard that ran zero test cases (for example when device
    # setup or test listing failed before execution) must not archive an empty
    # XML that marks the shard as passed on retry.
    print(f'::error::Test result xml has no test cases for {target} shard '
          f'{shard}.')
    _remove(xml_files)
    if os.path.isfile(log_path):
      _run_script(_CRASH_REPORT_SCRIPT, log_path, xml_out)
    return False

  return True


def _check_unsharded(
    results_dir: str,
    target: str,
    test_type: str,
    required: bool,
) -> bool:
  """Validates an unsharded target's results; returns True if it passed."""
  xml_out = os.path.join(results_dir, f'{target}_testoutput.xml')
  xml_files = _find(results_dir, target)

  # Convert per-target JSON report(s) to JUnit XML for e2e/yts runs when XML
  # is absent.
  if not xml_files and test_type in _JSON_REPORT_TEST_TYPES:
    json_reports = _find(results_dir, target, '_report.json')
    if json_reports:
      rc = _run_script(
          _JSON_TO_XML_SCRIPT,
          *json_reports,
          xml_out,
          check=False,
      ).returncode
      if rc != 0:
        print(f'::error::Failed to convert JSON reports for {target}.')
      xml_files = _find(results_dir, target)

  # If test results are still missing, attempt to generate crash report from
  # logs.
  if not xml_files:
    print(f'Test results are missing for {target}.')
    _generate_crash_xml(results_dir, target, xml_out)
    xml_files = _find(results_dir, target)

  if not xml_files or _grep(xml_files, _FAILURE):
    if not required:
      print(f'Test results are missing or contain failures for non-required '
            f'target {target}; ignoring.')
    else:
      print(f'::error::Test results are missing or contain failures for '
            f'{target}.')
    return False

  if not _grep(xml_files, _TEST_CASE):
    print(f'::error::Test result xml has no test cases for {target}.')
    _remove(xml_files)
    _generate_crash_xml(results_dir, target, xml_out)
    return False

  return True


def check_test_results(
    targets: Sequence[Mapping[str, Any]],
    results_dir: str,
    filter_dir: str,
    test_type: str,
    run_attempt: int,
) -> int:
  """Validates all test targets and returns 1 if any required target failed."""
  target_failed = 0
  for entry in targets:
    target_with_path = entry['target']
    target = target_with_path.split(':', 1)[-1]
    shards = entry.get('shards', 1)
    required = entry.get('required') is not False

    if (isinstance(shards, bool) or not isinstance(shards, int) or
        not 1 <= shards <= _MAX_SHARDS):
      print(f'::error::Invalid shards value ({shards}) for '
            f'{target_with_path}; expected integer in 1..{_MAX_SHARDS}.')
      passed = False
    elif _is_skipped(filter_dir, target):
      passed = True
    elif shards > 1:
      shard_results = [
          _check_shard(results_dir, filter_dir, target, shard, run_attempt)
          for shard in range(shards)
      ]
      passed = all(shard_results)
    else:
      passed = _check_unsharded(results_dir, target, test_type, required)

    if required and not passed:
      target_failed = 1

  return target_failed


def main(argv: Optional[Sequence[str]] = None) -> int:
  """CLI entrypoint."""
  parser = argparse.ArgumentParser(
      description='Validate and synthesize on-device test results.')
  parser.add_argument(
      '--results-dir',
      required=True,
      help='Directory containing downloaded platform test results.')
  parser.add_argument(
      '--targets-json',
      required=True,
      help='JSON array of test target entries.')
  parser.add_argument(
      '--test-type',
      required=True,
      help='Test type (unit_test, browser_test, e2e_test, yts_test).')
  parser.add_argument(
      '--filter-dir',
      required=True,
      help='Directory containing test filter JSON files.')
  parser.add_argument(
      '--run-attempt',
      required=True,
      type=int,
      help='GitHub Actions run attempt number.')
  args = parser.parse_args(argv)
  return check_test_results(
      json.loads(args.targets_json),
      args.results_dir,
      args.filter_dir,
      args.test_type,
      args.run_attempt,
  )


if __name__ == '__main__':
  sys.exit(main())
