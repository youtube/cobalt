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
"""Checks test results and reports shard mismatches and failing tests."""

from collections.abc import Mapping
import glob
import json
import os
import subprocess
import sys

_JUNIT_PARSER = 'cobalt/tools/junit_mini_parser.py'

BANNER = (
    '',
    r' _____ _____ ____ _____   ____ _____   _   _____ _   _  ____  ',
    r'|_   _| ____/ ___|_   _| / ___|_   _| / \ |_   _| | | |/ ___| ',
    r'  | | |  _| \___ \ | |   \___ \ | |  / _ \  | | | | | |\___ \ ',
    r'  | | | |___ ___) || |    ___) || | / ___ \ | | | |_| | ___) |',
    r'  |_| |_____|____/ |_|   |____/ |_|/_/   \_\|_|  \___/ |____/ ',
    '',
)


def expand_globs(patterns: str) -> list[str]:
  """Expands whitespace-separated globs while preserving unmatched literals."""
  expanded = []
  for pattern in patterns.split():
    if glob.escape(pattern) == pattern:
      expanded.append(pattern)
    else:
      expanded.extend(sorted(glob.glob(pattern, recursive=True)))
  return expanded


def print_failing_tests(result_xmls: list[str]) -> None:
  """Runs junit_mini_parser.py and prints failing test details."""
  proc = subprocess.run([sys.executable, _JUNIT_PARSER, *result_xmls],
                        stdout=subprocess.PIPE,
                        text=True,
                        check=False)
  if proc.returncode and proc.stdout.strip():
    data = json.loads(proc.stdout)
    for xml_path, tests in data['failing_tests'].items():
      print(xml_path)
      for test in tests:
        print('  [  FAILED  ]', test['name'])
        message = test['message']
        if message:
          for line in message.split('\n'):
            print('   ', line)
      print()


def main(env: Mapping[str, str]) -> int:
  result_xmls = expand_globs(env['RESULTS_GLOB'])
  result_logs = expand_globs(env['LOG_GLOB'])
  exit_code = 0
  expected_shards = int(env['GTEST_SHARDS'])
  if len(result_xmls) != expected_shards:
    if len(result_logs) > len(result_xmls):
      msg = 'Some targets likely crashed.'
    else:
      msg = 'Some targets may have failed to run.'
    print(f'::error::{msg} Found {len(result_xmls)} test results, '
          f'{len(result_logs)} logs, expected {expected_shards}.')
    exit_code = 1

  tests_failed = int(env['TESTS_FAILED'] or '0')
  if tests_failed > 0:
    print('\n'.join(BANNER))
    if result_xmls and os.path.isfile(result_xmls[0]):
      print_failing_tests(result_xmls)
    print(f"::error::{env['TARGET_NAME']} has {tests_failed} failed test(s).")
    exit_code = 1

  print('{TESTS_PASSED} of {TESTS_TOTAL} tests passed '
        '({TESTS_SKIPPED} skipped).'.format_map(env))
  return exit_code


if __name__ == '__main__':
  sys.exit(main(os.environ))
