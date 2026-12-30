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
"""Generates expected test targets and internal test matrix for main.yaml."""

import json
import os
import sys
from typing import Any, Dict, List, Mapping

_SUITES = (
    ('e2e', 'e2e_test', 'e2e_test', 'TEST_E2E'),
    ('yts', 'yts_test', 'yts_test', 'TEST_YTS'),
    ('yts_playback', 'yts_playback_test', 'yts_test', 'TEST_YTS_PLAYBACK'),
    ('yts_wpt', 'yts_wpt_test', 'e2e_test', 'TEST_YTS_WPT'),
    ('yts_finch', 'yts_finch_test', 'yts_test', 'TEST_YTS_FINCH'),
)


def _is_true(env: Mapping[str, str], key: str) -> bool:
  return env.get(key) == 'true'


def _load_json(path: str) -> Any:
  with open(path, encoding='utf-8') as json_file:
    return json.load(json_file)


def _dump_json(value: Any) -> str:
  return json.dumps(value, separators=(',', ':'), ensure_ascii=False)


def _target_name(entry: Mapping[str, Any]) -> Any:
  target = entry.get('target')
  if target is None or target is False:
    return entry.get('internal_target')
  return target


def device_test_types_to_run(env: Mapping[str, str]) -> Dict[str, bool]:
  """Returns whether each device test_type is enabled for this run."""
  labels = json.loads((env.get('LABELS') or '').strip() or '[]')
  non_draft_pr = _is_true(env, 'IS_NON_DRAFT_PULL_REQUEST')
  odt = (
      non_draft_pr or _is_true(env, 'RUN_ODT_ON_NIGHTLY') or
      _is_true(env, 'RUN_ODT_ON_PUSH') or 'runtest' in labels)
  return {
      'gtest': _is_true(env, 'TEST_ON_DEVICE') and odt,
      'e2e_test': _is_true(env, 'TEST_E2E') and odt,
      'yts_test': _is_true(env, 'TEST_YTS') and odt,
      'yts_playback_test': (_is_true(env, 'TEST_YTS_PLAYBACK') and
                            'yts_playback_test' in labels),
      'yts_wpt_test':
          (_is_true(env, 'TEST_YTS_WPT') and
           (non_draft_pr or _is_true(env, 'IS_NIGHTLY_OR_SCHEDULE') or
            _is_true(env, 'IS_PUSH'))),
      'yts_finch_test': _is_true(env, 'TEST_YTS_FINCH') and odt,
  }


def internal_test_matrix(
    targets: List[Dict[str, Any]],
    run: Mapping[str, bool],
    platform: str,
    name: str,
) -> List[Dict[str, Any]]:
  """Builds the internal_test_matrix entries in fixed suite order."""
  rows = []
  for suite, target_type, gateway_type, _ in _SUITES:
    if not run[target_type]:
      continue
    matched = [
        entry for entry in targets
        if _target_name(entry) is not None and entry.get('runs_on') == 'device'
        and entry.get('test_type') == target_type
    ]
    if matched:
      continue_on_error = all(
          entry.get('required') is False for entry in matched)
      rows.append({
          'platform': platform,
          'name': name,
          'config': 'devel',
          'suite': suite,
          'target_test_type': target_type,
          'gateway_test_type': gateway_type,
          'continue_on_error': continue_on_error,
      })
  return rows


def expected_tests(
    targets: List[Dict[str, Any]],
    run: Mapping[str, bool],
    run_on_host: bool,
) -> List[Dict[str, Any]]:
  """Filters and normalizes test targets for active runner jobs."""
  result = []
  for entry in targets:
    name = _target_name(entry)
    if name is None:
      continue
    runs_on = entry.get('runs_on')
    test_type = entry.get('test_type')
    is_device = runs_on == 'device' and run.get(test_type, False)
    is_host = (
        runs_on == 'host' and run_on_host and test_type in ('gtest', 'junit'))
    if is_device or is_host:
      out = {k: v for k, v in entry.items() if k != 'internal_target'}
      out['target'] = name
      out['required'] = entry.get('required') is not False
      result.append(out)
  return result


def main(env: Mapping[str, str]) -> int:
  """Computes step outputs, echoes them, and appends to GITHUB_OUTPUT."""
  workspace = env['GITHUB_WORKSPACE']
  config_path = os.path.join(workspace, '.github', 'config',
                             env['PLATFORM'] + '.json')
  config = _load_json(config_path)
  first_platform = config['platforms'][0]
  run = device_test_types_to_run(env)

  targets_file = (
      f'cobalt/build/testing/targets/{first_platform}/test_targets.json')
  targets_path = os.path.join(workspace, targets_file)
  if os.path.isfile(targets_path):
    include_name = config['includes'][0].get('name')
    if include_name is None or include_name is False:
      print(f'::error::Missing includes[0].name in {config_path}.')
      return 1
    targets = _load_json(targets_path)
    matrix = internal_test_matrix(targets, run, first_platform, include_name)
    expected = expected_tests(targets, run, _is_true(env, 'TEST_ON_HOST'))
  elif any(_is_true(env, env_key) for _, _, _, env_key in _SUITES):
    print(f'::error::Missing {targets_file} while internal test suites are '
          f'enabled for {first_platform}.')
    return 1
  else:
    matrix = []
    expected = []

  run_on_device = str(run['gtest']).lower()
  lines = (f'run_on_device_test={run_on_device}\n'
           f'internal_test_matrix={_dump_json(matrix)}\n'
           f'expected_tests_json={_dump_json(expected)}\n')
  print(lines, end='')
  with open(env['GITHUB_OUTPUT'], 'a', encoding='utf-8') as output_file:
    output_file.write(lines)
  return 0


if __name__ == '__main__':
  sys.exit(main(os.environ))
