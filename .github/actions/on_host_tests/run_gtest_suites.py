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
"""Runs on-host GTest suites for the on_host_tests GitHub Action."""

import argparse
import json
import os
import shlex
import subprocess
import sys
from typing import List, Optional, Sequence

TEST_FILTER_SCRIPT = 'cobalt/devinfra/github/test_filter.py'
CRASH_REPORT_SCRIPT = '.github/scripts/generate_crash_report.py'
XVFB_RUN = '/usr/bin/xvfb-run'
SKIP_ALL_FILTER = '-*'
RUN_ALL_FILTER = '*'
SKIPPED_LOG = 'Skipped due to test filter.\n'
EMPTY_RESULT_XML = ('<?xml version="1.0" encoding="UTF-8"?>\n'
                    '<testsuites tests="0" failures="0" errors="0" time="0">'
                    '</testsuites>\n')


def parse_executables(executables_json: str) -> List[str]:
  """Returns executable paths from a JSON array of paths or {target} objects."""
  return [
      item['target'] if isinstance(item, dict) else item
      for item in json.loads(executables_json)
  ]


def executable_name(executable_path: str) -> str:
  """Returns the basename cut at the first '.', without a 'label:' prefix."""
  return os.path.basename(executable_path).split('.', 1)[0].split(':', 1)[-1]


def get_test_filter(filter_dir: str, suite: str, shard_index: str) -> str:
  """Returns the gtest filter for suite as evaluated by test_filter.py."""
  return subprocess.run(
      [
          sys.executable, TEST_FILTER_SCRIPT, '--filter-dir', filter_dir,
          '--target', suite, '--shard', shard_index
      ],
      check=True,
      stdout=subprocess.PIPE,
      text=True,
  ).stdout.strip()


def resolve_entrypoint(executable_path: str, executable: str) -> str:
  """Returns the generated bin/run_<executable> wrapper if executable."""
  # TODO: Investigate test_runner.py
  wrapper = os.path.join(
      os.path.dirname(executable_path), 'bin', f'run_{executable}')
  return os.path.join(
      '.', wrapper if os.access(wrapper, os.X_OK) else executable_path)


def write_skipped_result(log_path: str, xml_path: str) -> None:
  """Writes placeholder log and empty JUnit XML for a skipped suite."""
  with open(log_path, 'w', encoding='utf-8') as log_file:
    log_file.write(SKIPPED_LOG)
  with open(xml_path, 'w', encoding='utf-8') as xml_file:
    xml_file.write(EMPTY_RESULT_XML)


def run_and_tee(command: Sequence[str], log_path: str) -> int:
  """Runs `command 2>&1 | tee log_path` and returns the command's exit code."""
  print('+ ' + shlex.join(command), flush=True)
  sys.stdout.flush()
  with open(log_path, 'wb') as log_file, subprocess.Popen(
      command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as process:
    while chunk := process.stdout.read1(4096):
      sys.stdout.buffer.write(chunk)
      sys.stdout.buffer.flush()
      log_file.write(chunk)
    return process.wait()


def run_suite(executable_path: str, args: argparse.Namespace) -> bool:
  """Runs one GTest suite; returns False if it failed."""
  executable = executable_name(executable_path)
  suite = executable.removeprefix('run_')
  print(f'Running tests for suite: {suite}')
  test_filter = get_test_filter(args.filter_dir, suite, args.shard_index)
  print(f'Test filter evaluated to: {test_filter}')
  xml_path = os.path.join(args.test_output, f'{executable}_result.xml')
  log_path = os.path.join(args.test_output, f'{executable}_log.txt')
  if test_filter == SKIP_ALL_FILTER:
    write_skipped_result(log_path, xml_path)
    return True
  shard_index, total_shards = args.shard_index, args.total_shards
  if test_filter != RUN_ALL_FILTER and not test_filter.startswith('-'):
    print('Retrying specific failed tests for this shard. Disabling sharding.')
    shard_index, total_shards = '0', '1'
  command = [
      XVFB_RUN,
      '-a',
      f'--server-args={args.xvfb_server_args}',
      'stdbuf',
      '-i0',
      '-o0',
      '-e0',
      resolve_entrypoint(executable_path, executable),
      '--single-process-tests',
      f'--gtest_shard_index={shard_index}',
      f'--gtest_total_shards={total_shards}',
      f'--gtest_output=xml:{xml_path}',
      f'--gtest_filter={test_filter}',
  ]
  if run_and_tee(command, log_path) == 0:
    return True
  subprocess.run([sys.executable, CRASH_REPORT_SCRIPT, log_path, xml_path],
                 check=True)
  return False


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
  """Parses CLI arguments."""
  parser = argparse.ArgumentParser(description='Runs on-host GTest suites.')
  parser.add_argument(
      '--test-executables-json',
      required=True,
      help='JSON array of test executables or {target} objects.')
  parser.add_argument(
      '--filter-dir',
      required=True,
      help='Directory containing test filter JSON files.')
  parser.add_argument(
      '--shard-index', required=True, help='Shard index for this run.')
  parser.add_argument(
      '--total-shards', required=True, help='Total number of shards.')
  parser.add_argument(
      '--test-output', required=True, help='Directory for test outputs.')
  parser.add_argument(
      '--xvfb-server-args', required=True, help='Arguments passed to xvfb-run.')
  return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
  """Runs all configured GTest suites and returns 1 if any failed."""
  args = parse_args(argv)
  failed_suites = []
  for executable_path in parse_executables(args.test_executables_json):
    if not run_suite(executable_path, args):
      failed_suites.append(executable_name(executable_path))
  print('Finished running GTest tests...')
  if failed_suites:
    print('Test suites failed:' + ''.join(f' {s}' for s in failed_suites))
    return 1  # Fail the job so it's easy to retrigger.
  return 0


if __name__ == '__main__':
  sys.exit(main())
