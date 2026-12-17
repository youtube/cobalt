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
"""Tests for cobalt.tools.on_device_tests_gateway_client."""

import argparse
import json
import os
import shutil
import sys
import tempfile
import types
from typing import Any, Mapping
import unittest
from unittest import mock

_REPO_ROOT = os.path.abspath(
    os.path.join(os.path.dirname(__file__), '..', '..'))
if _REPO_ROOT not in sys.path:
  sys.path.insert(0, _REPO_ROOT)

if 'grpc' not in sys.modules:
  fake_grpc = types.ModuleType('grpc')
  fake_grpc.RpcError = Exception
  fake_grpc.insecure_channel = mock.MagicMock()
  sys.modules['grpc'] = fake_grpc

if 'on_device_tests_gateway_pb2' not in sys.modules:
  fake_pb2 = types.ModuleType('on_device_tests_gateway_pb2')
  fake_pb2.OnDeviceTestsCommand = mock.MagicMock()
  fake_pb2.OnDeviceTestsWatchCommand = mock.MagicMock()
  sys.modules['on_device_tests_gateway_pb2'] = fake_pb2

if 'on_device_tests_gateway_pb2_grpc' not in sys.modules:
  fake_pb2_grpc = types.ModuleType('on_device_tests_gateway_pb2_grpc')
  fake_pb2_grpc.on_device_tests_gatewayStub = mock.MagicMock()
  sys.modules['on_device_tests_gateway_pb2_grpc'] = fake_pb2_grpc

# pylint: disable=wrong-import-position
from cobalt.tools import on_device_tests_gateway_client
from cobalt.tools.on_device_tests_gateway_client import process_test_requests
# pylint: enable=wrong-import-position


class ProcessTestRequestsTest(unittest.TestCase):
  """Tests for process_test_requests and sharding behavior."""

  def setUp(self):
    self.filter_dir = tempfile.mkdtemp()

  def tearDown(self):
    shutil.rmtree(self.filter_dir)

  def _write_filter(self, filename: str, data: Mapping[str, Any]) -> None:
    filepath = os.path.join(self.filter_dir, filename)
    with open(filepath, 'w', encoding='utf-8', newline='') as f:
      json.dump(data, f)

  def _make_args(self, targets: Any, **overrides: Any) -> argparse.Namespace:
    defaults = {
        'test_type':
            'unit_test',
        'device_family':
            'android',
        'targets':
            json.dumps(targets),
        'filter_json_dir':
            self.filter_dir,
        'gtest_filter':
            None,
        'gcs_archive_path':
            '/bigstore/test-artifacts/android-arm',
        'gcs_result_path':
            'gs://cobalt-unittest-storage/results/arm/123/1',
        'dimensions':
            json.dumps({
                'device_type': 'arm_devices',
                'device_pool': 'shared',
            }),
        'job_timeout_sec':
            '2700',
        'test_timeout_sec':
            '1800',
        'start_timeout_sec':
            '900',
        'retry_level':
            None,
        'test_attempts':
            '1',
        'artifact_name':
            'Cobalt.apk',
        'cobalt_path':
            'cobalt-artifacts/main/1/android-arm',
    }
    defaults.update(overrides)
    return argparse.Namespace(**defaults)

  def test_unsharded_targets_keep_root_result_path_and_clean_test_args(self):
    args = self._make_args([
        'base:base_unittests',
        {
            'target': 'url:url_unittests',
            'shards': 1,
        },
        {
            'target': 'net:net_unittests',
            'test_attempts': '2',
        },
    ])

    requests = process_test_requests(args)

    self.assertEqual(len(requests), 3)
    self.assertEqual(requests[0]['test_target'], 'base:base_unittests')
    self.assertEqual(requests[0]['test_type'], 'unit_test')
    self.assertEqual(requests[0]['test_args'].count('test_attempts=1'), 1)
    self.assertIn(
        'gcs_result_path=gs://cobalt-unittest-storage/results/arm/123/1',
        requests[0]['params'],
    )
    self.assertNotIn('gcs_delete_before_upload=true', requests[0]['params'])
    self.assertEqual(
        requests[0]['test_cmd_args'],
        [('command_line_args='
          '--gtest_output=xml:/sdcard/Download/base_unittests_testoutput.xml '
          '--gtest_filter=* --single-process-tests --num-retries=0')],
    )
    self.assertEqual(requests[1]['test_target'], 'url:url_unittests')
    self.assertIn(
        'gcs_result_path=gs://cobalt-unittest-storage/results/arm/123/1',
        requests[1]['params'],
    )
    self.assertEqual(requests[2]['test_target'], 'net:net_unittests')
    self.assertNotIn('test_attempts=1', requests[2]['test_args'])
    self.assertEqual(requests[2]['test_args'].count('test_attempts=2'), 1)
    self.assertIn('gcs_delete_before_upload=true', requests[2]['params'])

  def test_sharded_android_and_rdk_unit_tests(self):
    self._write_filter('cobalt_unittests_filter.json',
                       {'failing_tests': ['Suite.KnownBad']})
    android_args = self._make_args([{
        'target': 'cobalt:cobalt_unittests',
        'shards': 2,
    }])
    android_reqs = process_test_requests(android_args)
    self.assertEqual(len(android_reqs), 2)
    for idx, req in enumerate(android_reqs):
      self.assertEqual(req['test_type'], 'unit_test')
      self.assertEqual(req['test_target'],
                       f'cobalt:cobalt_unittests (shard {idx} of 2)')
      self.assertIn(
          'gcs_result_path=gs://cobalt-unittest-storage/results/arm/123/1/'
          f'shard_{idx}',
          req['params'],
      )
      cmd_line = req['test_cmd_args'][0]
      self.assertIn('--gtest_filter=-Suite.KnownBad', cmd_line)
      self.assertIn('--gtest_total_shards=2', cmd_line)
      self.assertIn(f'--gtest_shard_index={idx}', cmd_line)

    rdk_args = self._make_args(
        [{
            'target': 'starboard/nplb:nplb_loader',
            'shards': 2,
        }],
        device_family='rdk',
    )
    rdk_reqs = process_test_requests(rdk_args)
    self.assertEqual(len(rdk_reqs), 2)
    for idx, req in enumerate(rdk_reqs):
      self.assertEqual(req['test_type'], 'unit_test')
      self.assertEqual(req['test_target'],
                       f'starboard/nplb:nplb_loader (shard {idx} of 2)')
      self.assertIn(
          'gcs_result_path=gs://cobalt-unittest-storage/results/arm/123/1/'
          f'shard_{idx}',
          req['params'],
      )
      cmd_line = req['test_cmd_args'][0]
      self.assertIn('--gtest_total_shards=2', cmd_line)
      self.assertIn(f'--gtest_shard_index={idx}', cmd_line)

  def test_sharded_browser_tests_and_max_shards(self):
    self._write_filter(
        'cobalt_browsertests_filter.json',
        {'failing_tests': ['DisabledSuite.TestA', 'DisabledSuite.TestB']},
    )
    args = self._make_args([{
        'target': 'cobalt/testing/browser_tests:cobalt_browsertests',
        'shards': 4,
    }])
    requests = process_test_requests(args)
    self.assertEqual(len(requests), 4)
    for idx, req in enumerate(requests):
      self.assertEqual(req['test_type'], 'browser_test')
      self.assertEqual(
          req['test_target'],
          'cobalt/testing/browser_tests:cobalt_browsertests '
          f'(shard {idx} of 4)',
      )
      self.assertEqual(
          req['test_target'].split('/')[-1],
          f'browser_tests:cobalt_browsertests (shard {idx} of 4)',
      )
      self.assertIn(
          'host_deps=/bigstore/test-artifacts/android-arm/'
          'cobalt_browsertests_host_deps.tar.gz',
          req['files'],
      )
      self.assertIn(
          'gcs_result_path=gs://cobalt-unittest-storage/results/arm/123/1/'
          f'shard_{idx}',
          req['params'],
      )
      cmd_line = req['test_cmd_args'][0]
      self.assertIn('--gtest_filter=-DisabledSuite.TestA:DisabledSuite.TestB',
                    cmd_line)
      self.assertIn('--gtest_total_shards=4', cmd_line)
      self.assertIn(f'--gtest_shard_index={idx}', cmd_line)
      self.assertNotIn('--test-launcher-shard-index', cmd_line)

    max_args = self._make_args([{
        'target': 'cobalt/testing/browser_tests:cobalt_browsertests',
        'shards': 10,
    }])
    max_reqs = process_test_requests(max_args)
    self.assertEqual(len(max_reqs), 10)
    self.assertIn('--gtest_total_shards=10', max_reqs[9]['test_cmd_args'][0])
    self.assertIn('--gtest_shard_index=9', max_reqs[9]['test_cmd_args'][0])

  def test_sharded_target_skipped_when_global_filter_skips_all(self):
    self._write_filter('cobalt_browsertests_filter.json',
                       {'failing_tests': ['*']})
    args = self._make_args([{
        'target': 'cobalt/testing/browser_tests:cobalt_browsertests',
        'shards': 4,
    }])
    self.assertEqual(process_test_requests(args), [])

  def test_sharded_retry_skips_passed_and_disables_resharding(self):
    self._write_filter('cobalt_browsertests_filter.json',
                       {'failing_tests': ['KnownBad.Test']})
    for passed_idx in (0, 1):
      self._write_filter(f'cobalt_browsertests_{passed_idx}_filter.json', {
          'failing_tests': ['*'],
          'tests_to_run': []
      })
    self._write_filter(
        'cobalt_browsertests_2_filter.json',
        {
            'failing_tests': [],
            'tests_to_run': ['Suite.FlakyOne', 'Suite.FlakyTwo'],
        },
    )
    args = self._make_args(
        [{
            'target': 'cobalt/testing/browser_tests:cobalt_browsertests',
            'shards': 4,
        }],
        gcs_result_path='gs://cobalt-unittest-storage/results/arm/123/2/',
    )
    requests = process_test_requests(args)
    self.assertEqual(len(requests), 2)

    shard2_cmd = requests[0]['test_cmd_args'][0]
    self.assertIn('--gtest_filter=Suite.FlakyOne:Suite.FlakyTwo', shard2_cmd)
    self.assertNotIn('--gtest_total_shards', shard2_cmd)
    self.assertNotIn('--gtest_shard_index', shard2_cmd)
    self.assertIn(
        'gcs_result_path=gs://cobalt-unittest-storage/results/arm/123/2/'
        'shard_2',
        requests[0]['params'],
    )

    shard3_cmd = requests[1]['test_cmd_args'][0]
    self.assertIn('--gtest_filter=-KnownBad.Test', shard3_cmd)
    self.assertIn('--gtest_total_shards=4', shard3_cmd)
    self.assertIn('--gtest_shard_index=3', shard3_cmd)
    self.assertIn(
        'gcs_result_path=gs://cobalt-unittest-storage/results/arm/123/2/'
        'shard_3',
        requests[1]['params'],
    )

  def test_explicit_filters_stay_sharded_and_handle_none_gcs_result_path(self):
    self._write_filter('cobalt_unittests_0_filter.json', {
        'failing_tests': [],
        'tests_to_run': ['Suite.OnlyOne'],
    })
    for overrides, expected_filter in (
        ({
            'gtest_filter': 'Suite.ExplicitCli',
            'gcs_result_path': None
        }, 'Suite.ExplicitCli'),
        ({
            'gcs_result_path': None
        }, 'Suite.ExplicitTarget'),
    ):
      target = {'target': 'cobalt:cobalt_unittests', 'shards': 2}
      if expected_filter == 'Suite.ExplicitTarget':
        target['gtest_filter'] = expected_filter
      with self.subTest(expected_filter=expected_filter):
        requests = process_test_requests(self._make_args([target], **overrides))
        self.assertEqual(len(requests), 2)
        for idx, req in enumerate(requests):
          cmd_line = req['test_cmd_args'][0]
          self.assertIn(f'--gtest_filter={expected_filter}', cmd_line)
          self.assertIn('--gtest_total_shards=2', cmd_line)
          self.assertIn(f'--gtest_shard_index={idx}', cmd_line)
          self.assertFalse(
              any(p.startswith('gcs_result_path=') for p in req['params']))

  def test_invalid_shards_and_unsupported_types_raise_value_error(self):
    for bad_shards in (0, -1, 11, True, False, 1.5, '4'):
      with self.subTest(shards=bad_shards):
        args = self._make_args([{
            'target': 'cobalt:cobalt_unittests',
            'shards': bad_shards,
        }])
        with self.assertRaises(ValueError):
          process_test_requests(args)

    for test_type in ('e2e_test', 'yts_test'):
      with self.subTest(test_type=test_type):
        args = self._make_args(
            [{
                'target': f'{test_type}_suite',
                'shards': 2,
            }],
            test_type=test_type,
        )
        with self.assertRaisesRegex(ValueError, 'unit_test and browser_test'):
          process_test_requests(args)

  def test_main_triggers_gateway_client_with_sharded_requests(self):
    targets_json = json.dumps([{
        'target': 'cobalt/testing/browser_tests:cobalt_browsertests',
        'shards': 4,
    }])
    argv = [
        'on_device_tests_gateway_client.py',
        '--token',
        'fake-token',
        'trigger',
        '--test_type',
        'unit_test',
        '--device_family',
        'android',
        '--targets',
        targets_json,
        '--filter_json_dir',
        self.filter_dir,
        '--label',
        'chrobalt_on_device_test',
        '--dimensions',
        json.dumps({
            'device_type': 'arm_devices',
            'device_pool': 'shared',
        }),
        '--gcs_archive_path',
        '/bigstore/artifacts/android-arm',
        '--gcs_result_path',
        'gs://cobalt-unittest-storage/results/arm/999/1',
    ]
    with mock.patch.object(sys, 'argv', argv), mock.patch.object(
        on_device_tests_gateway_client,
        'OnDeviceTestsGatewayClient') as mock_client_cls:
      exit_code = on_device_tests_gateway_client.main()

    self.assertEqual(exit_code, 0)
    mock_client = mock_client_cls.return_value
    mock_client.run_trigger_command.assert_called_once()
    token, labels, test_requests = mock_client.run_trigger_command.call_args[0]
    self.assertEqual(token, 'fake-token')
    self.assertEqual(labels, ['chrobalt_on_device_test'])
    self.assertEqual(len(test_requests), 4)

  def test_yts_test_uses_build_apk(self):
    args = self._make_args(
        targets=['testing/maneki/cobalt/kimono_tests:yts_dom_test'],
        test_type='yts_test',
    )
    requests = process_test_requests(args)
    self.assertEqual(len(requests), 1)
    req = requests[0]
    self.assertEqual(req['test_type'], 'yts_test')
    self.assertIn(
        'build_apk=/bigstore/cobalt-artifacts/main/1/android-arm/Cobalt.apk',
        req['files'])
    self.assertFalse(
        any(f.startswith('client_plugin_jar=') for f in req['files']))
    self.assertIn('app=dev.cobalt.coat', req['params'])
    self.assertIn('gcs_log_filename=yts_dom_test_log.txt', req['params'])

  def test_e2e_test_uses_cobalt_path(self):
    args = self._make_args(
        targets=['testing/container/wpt:yts_wpt_test_ci_android_arm_devices'],
        test_type='e2e_test',
    )
    requests = process_test_requests(args)
    self.assertEqual(len(requests), 1)
    req = requests[0]
    self.assertEqual(req['test_type'], 'e2e_test')
    self.assertIn(
        'cobalt_path=/bigstore/cobalt-artifacts/main/1/android-arm/Cobalt.apk',
        req['files'])
    self.assertFalse(any(f.startswith('build_apk=') for f in req['files']))
    self.assertFalse(
        any(f.startswith('client_plugin_jar=') for f in req['files']))
    self.assertIn(
        'gcs_result_filename='
        'yts_wpt_test_ci_android_arm_devices_testoutput.xml', req['params'])
    self.assertIn(
        'gcs_log_filename=yts_wpt_test_ci_android_arm_devices_log.txt',
        req['params'])

  def test_internal_test_skips_when_filtered_out_and_passes_attempts(self):
    self._write_filter('infra_smoke_test_custom_coat_sabrina_filter.json',
                       {'failing_tests': ['*']})
    args = self._make_args(
        targets=[
            {
                'target': ('web/living_room/kabuki/testing/end2end/browse:'
                           'infra_smoke_test_custom_coat_sabrina'),
                'test_attempts': 6,
            },
            {
                'target': ('web/living_room/kabuki/testing/end2end/browse:'
                           'infra_smoke_test_custom_coat_kirkwood'),
                'test_attempts': 6,
            },
        ],
        test_type='e2e_test',
    )
    requests = process_test_requests(args)
    self.assertEqual(len(requests), 1)
    self.assertEqual(
        requests[0]['test_target'],
        'web/living_room/kabuki/testing/end2end/browse:'
        'infra_smoke_test_custom_coat_kirkwood',
    )
    self.assertIn('test_attempts=6', requests[0]['test_args'])
    self.assertIn(
        'gcs_log_filename=infra_smoke_test_custom_coat_kirkwood_log.txt',
        requests[0]['params'],
    )


if __name__ == '__main__':
  unittest.main()
