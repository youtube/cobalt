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
"""Validates GitHub Actions configuration files for consistency."""

import glob
import json
import os
import unittest

_MAX_SHARDS = 10
_NON_SHARDABLE_TARGETS = frozenset({'player_filter_tests'})


class TestCIConfigConsistency(unittest.TestCase):
  """Checks consistency between test flags and targets in platform configs."""

  def setUp(self):
    self.config_dir = os.path.join(
        os.path.dirname(__file__), '..', '..', '.github', 'config')
    self.targets_dir = os.path.join(
        os.path.dirname(__file__), '..', 'build', 'testing', 'targets')

  def _simulate_ci_logic(self, config):
    """Simulates the 'if' conditions in main.yaml.

    Returns a dict mapping job names to their expected execution state.
    """
    test_browser = config.get('test_browser', False)
    # browser_test_targets_json check proxy:
    has_targets = len(config.get('browser_test_targets', [])) > 0

    # Centralized run_browser_tests output:
    run_browser_tests = test_browser and has_targets
    run_browser_tests_str = 'true' if run_browser_tests else 'false'

    # Simulated Job logic from main.yaml:
    # browser-test-on-host:
    # if: needs.initialize.outputs.run_browser_tests == 'true'
    browser_test_on_host_runs = run_browser_tests_str == 'true'

    # validate-test-result: (part related to browser tests)
    # if: ... || (needs.initialize.outputs.run_browser_tests == 'true' && ...)
    validate_browser_logic_runs = run_browser_tests_str == 'true'

    return {
        'run-browser-tests-output': run_browser_tests_str,
        'browser-test-on-host': browser_test_on_host_runs,
        'validate-browser-logic': validate_browser_logic_runs
    }

  def test_browser_test_skip_logic(self):
    """Verifies consistency between test flags and jobs."""
    for filename in os.listdir(self.config_dir):
      if not filename.endswith('.json') or 'infra' in filename:
        continue

      path = os.path.join(self.config_dir, filename)
      with open(path, 'r', encoding='utf-8') as f:
        try:
          config = json.load(f)
        except json.JSONDecodeError:
          continue

        test_browser = config.get('test_browser', False)
        ci_state = self._simulate_ci_logic(config)

        if not test_browser:
          self.assertFalse(
              ci_state['browser-test-on-host'],
              f'{filename}: browser-test-on-host should NOT run when '
              'test_browser is false')
        else:
          # Verify that if it IS true, the jobs are enabled if targets exist.
          has_targets = len(config.get('browser_test_targets', [])) > 0
          if has_targets:
            self.assertTrue(
                ci_state['browser-test-on-host'],
                f'{filename}: browser-test-on-host SHOULD run when '
                'test_browser is true and targets exist')

  def test_android_arm_explicitly(self):
    """Checks the specific problematic config that caused CI hangs."""
    path = os.path.join(self.config_dir, 'android-arm.json')
    if not os.path.exists(path):
      return
    with open(path, 'r', encoding='utf-8') as f:
      config = json.load(f)
      test_browser = config.get('test_browser', False)
      self.assertFalse(test_browser,
                       'android-arm must have test_browser: false')

  def _validate_test_target_shards(self, entries, source_label):
    """Validates optional per-target 'shards' fields in test_targets.json."""
    self.assertIsInstance(entries, list, f'{source_label}: root must be a list')
    for idx, entry in enumerate(entries):
      if not isinstance(entry, dict) or 'shards' not in entry:
        continue
      shards = entry['shards']
      target = entry.get('target', '')
      target_label = target or 'unnamed'
      label = f'{source_label}[{idx}] ({target_label})'
      self.assertTrue(
          isinstance(shards, int) and not isinstance(shards, bool) and
          1 <= shards <= _MAX_SHARDS,
          f'{label}: shards must be int in 1..{_MAX_SHARDS}, got {shards!r}',
      )
      self.assertEqual(
          (entry.get('runs_on'), entry.get('test_type')),
          ('device', 'gtest'),
          f'{label}: shards requires runs_on="device" and test_type="gtest"',
      )
      target_name = target.split(':')[-1] if isinstance(target, str) else ''
      if shards > 1:
        self.assertNotIn(
            target_name,
            _NON_SHARDABLE_TARGETS,
            f'{label}: dynamic test registration is unsafe to shard '
            '(see starboard/shared/starboard/player/filter/testing/'
            'test_util.cc:150-237)',
        )

  def test_test_targets_shards_consistency(self):
    """Verifies per-target shards config across all test_targets.json files."""
    paths = sorted(
        glob.glob(os.path.join(self.targets_dir, '*', 'test_targets.json')))
    for path in paths:
      with open(path, 'r', encoding='utf-8') as f:
        self._validate_test_target_shards(
            json.load(f), os.path.relpath(path, self.targets_dir))
    self.assertGreater(len(paths), 0, 'Expected test_targets.json files')

  def test_test_target_shards_validator_rejects_invalid_entries(self):
    """Verifies shard validator catches invalid types, bounds, and targets."""
    base = {
        'target': 'cobalt:cobalt_unittests',
        'runs_on': 'device',
        'test_type': 'gtest'
    }
    player_target = (
        'starboard/shared/starboard/player/filter/testing:player_filter_tests')
    player_base = {
        'target': player_target,
        'runs_on': 'device',
        'test_type': 'gtest'
    }
    self._validate_test_target_shards(
        [
            {
                'TODO': 'metadata entry without target'
            },
            {
                **base, 'shards': 1
            },
            {
                **base, 'shards': 10
            },
            {
                **player_base, 'shards': 1
            },
        ],
        'valid_sample',
    )
    invalid = [
        {
            **base, 'shards': True
        },
        {
            **base, 'shards': 1.5
        },
        {
            **base, 'shards': 2.0
        },
        {
            **base, 'shards': '4'
        },
        {
            **base, 'shards': 0
        },
        {
            **base, 'shards': 11
        },
        {
            **base, 'runs_on': 'host',
            'shards': 2
        },
        {
            **base, 'test_type': 'e2e_test',
            'shards': 2
        },
        {
            **base, 'test_type': 'browsertest',
            'shards': 2
        },
        {
            **player_base, 'shards': 2
        },
    ]
    for bad in invalid:
      with self.subTest(entry=bad), self.assertRaises(AssertionError):
        self._validate_test_target_shards([bad], 'invalid_sample')


if __name__ == '__main__':
  unittest.main()
