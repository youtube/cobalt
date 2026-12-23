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
"""Parses a test_targets.json file and appends outputs to GITHUB_OUTPUT."""

import json
import os


def parse_test_targets(entries, test_type, runs_on):
  """Filters test target entries and builds GitHub Action output values."""
  targets = []
  configs = []
  executables = []
  for entry in entries:
    if test_type and entry.get('test_type') != test_type:
      continue
    if runs_on and entry.get('runs_on') != runs_on:
      continue
    target = entry.get('target')
    if target is None or target is False:
      target = entry.get('internal_target')
    if target is not None:
      targets.append(target)
      config = {**entry, 'target': target}
      config.pop('internal_target', None)
      configs.append(config)
    executable = entry.get('executable')
    if executable is not None:
      executables.append(executable)
  return {
      'test_targets_json': targets,
      'test_targets_count': len(targets),
      'test_target_configs_json': configs,
      'test_executables_json': executables,
  }


def main():
  """Reads test targets JSON from env vars and appends GITHUB_OUTPUT."""
  with open(os.environ['JSON_FILE'], 'r', encoding='utf-8') as json_file:
    entries = json.load(json_file)
  outputs = parse_test_targets(
      entries,
      os.environ.get('TEST_TYPE', ''),
      os.environ.get('RUNS_ON', ''),
  )
  with open(
      os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8',
      newline='') as out_file:
    for name, value in outputs.items():
      encoded = json.dumps(value, ensure_ascii=False, separators=(',', ':'))
      out_file.write(f'{name}={encoded}\n')


if __name__ == '__main__':
  main()
