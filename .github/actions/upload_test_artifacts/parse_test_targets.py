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
"""Parses test_targets.json into comma-separated GITHUB_OUTPUT target lists."""

import argparse
import json
import os


def parse_targets(entries: list[dict]) -> dict[str, str]:
  """Groups test targets into host, device gtest, and browser/web lists."""
  host_targets = []
  device_gtest_targets = []
  browser_web_targets = []

  for entry in entries:
    target = entry.get('target')
    if target is None:
      continue
    runs_on = entry.get('runs_on')
    test_type = entry.get('test_type')

    # Includes both gtest and junit since both are archived as on-host tests.
    if runs_on == 'host' and test_type in ('gtest', 'junit'):
      host_targets.append(target)
    if (runs_on == 'device' and test_type == 'gtest' and
        'browsertests' not in target):
      device_gtest_targets.append(target)
    if test_type in ('browsertest', 'webtest') or 'browsertests' in target:
      browser_web_targets.append(target)

  return {
      'host_targets': ','.join(host_targets),
      'device_gtest_targets': ','.join(device_gtest_targets),
      'browser_web_targets': ','.join(browser_web_targets),
  }


def main(argv=None) -> None:
  """Reads a test targets JSON file, logs outputs, and appends GITHUB_OUTPUT."""
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('json_file', help='Path to test_targets.json.')
  args = parser.parse_args(argv)

  with open(args.json_file, encoding='utf-8') as json_file:
    output_lines = ''.join(
        f'{key}={value}\n'
        for key, value in parse_targets(json.load(json_file)).items())
  print(output_lines, end='')
  with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as out_file:
    out_file.write(output_lines)


if __name__ == '__main__':
  main()
