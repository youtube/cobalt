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
from cobalt.tools.on_device_tests_gateway_client import process_test_requests
# pylint: enable=wrong-import-position


class ProcessTestRequestsTest(unittest.TestCase):
  """Tests for process_test_requests behavior."""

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

  def test_unit_tests_keep_root_result_path_and_clean_test_args(self):
    args = self._make_args([
        'base:base_unittests',
        {
            'target': 'url:url_unittests',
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
    self.assertEqual(
        requests[0]['test_args'].count('test_attempts=1'),
        1,
    )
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
    self.assertEqual(
        requests[1]['test_args'].count('test_attempts=1'),
        1,
    )
    self.assertIn(
        'gcs_result_path=gs://cobalt-unittest-storage/results/arm/123/1',
        requests[1]['params'],
    )

    self.assertEqual(requests[2]['test_target'], 'net:net_unittests')
    self.assertNotIn('test_attempts=1', requests[2]['test_args'])
    self.assertEqual(
        requests[2]['test_args'].count('test_attempts=2'),
        1,
    )
    self.assertIn('gcs_delete_before_upload=true', requests[2]['params'])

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
