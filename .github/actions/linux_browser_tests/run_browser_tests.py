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
"""Extracts browser test deps, resolves gtest filter, and runs tests under Xvfb.

Implements the test execution portion of the `Run Browser Tests (Linux)` step
in `.github/actions/linux_browser_tests/action.yaml`.
"""

import json
import os
import pathlib
import subprocess
import sys


def get_test_filter(filter_json: pathlib.Path) -> str:
  """Returns the --gtest_filter value from `filter_json`, or '*' if empty."""
  if not filter_json.is_file():
    return '*'
  failing_tests = json.loads(
      filter_json.read_text(encoding='utf-8'))['failing_tests']
  if not isinstance(failing_tests, list):
    raise ValueError(f'failing_tests must be a list in {filter_json}')
  if not failing_tests:
    return '*'
  return '-' + ':'.join(failing_tests)


def run_and_tee(cmd: list[str], log_path: pathlib.Path,
                cwd: pathlib.Path) -> int:
  """Runs `cmd`, teeing output to stdout and `log_path`; returns exit code."""
  print('+ ' + ' '.join(cmd), flush=True)
  with log_path.open(
      'wb', buffering=0) as log_file, subprocess.Popen(
          cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
          cwd=cwd) as proc:
    while chunk := proc.stdout.read1():
      log_file.write(chunk)
      sys.stdout.buffer.write(chunk)
      sys.stdout.buffer.flush()
  return 128 - proc.returncode if proc.returncode < 0 else proc.returncode


def main(result_log: pathlib.Path, result_xml: pathlib.Path) -> int:
  """Reads step inputs from the environment and runs Linux browser tests."""
  workspace = pathlib.Path(os.environ['GITHUB_WORKSPACE'])
  platform = os.environ['PLATFORM']
  config = os.environ['CONFIG']
  xvfb_server_args = os.environ['XVFB_SERVER_ARGS']

  unit_test_dir = workspace / 'unit_test'
  unit_test_dir.mkdir(exist_ok=True)
  archive = workspace / 'artifacts' / 'cobalt_browsertests_deps.tar.zstd'
  subprocess.run(['tar', '-I', 'zstd -T0', '-xf', archive],
                 cwd=unit_test_dir,
                 check=True)

  os.environ['PATH'] = os.pathsep.join(
      (str(unit_test_dir / 'depot_tools'), os.environ['PATH']))

  test_filter = get_test_filter(workspace / 'cobalt' / 'testing' / 'filters' /
                                platform / 'cobalt_browsertests_filter.json')
  result_log.parent.mkdir(exist_ok=True)

  cmd = [
      'xvfb-run',
      '-a',
      f'--server-args={xvfb_server_args}',
      f'./src/out/{platform}_{config}/bin/run_cobalt_browsertests',
      '--no-xvfb',
      f'--gtest_filter={test_filter}',
      f'--gtest_output=xml:{result_xml}',
  ]
  return run_and_tee(cmd, result_log, cwd=unit_test_dir)


if __name__ == '__main__':
  sys.exit(main(*map(pathlib.Path, sys.argv[1:])))
