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
"""Tests for summarize_endurance.py on bundles made up in a temp directory."""

import fractions
import json
import math
import os
import re
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

# pylint: disable=wrong-import-position
import endurance_audio_facts
import summarize_endurance as summarize

_CSV_HEADER = ('iteration,start_epoch_ms,create_to_presenting_ms,'
               'seeks_completed,seek_median_ms,destroy_ms,status,rss_kb,'
               'end_epoch_ms\n')
_SYS_HEADER = ('host_epoch_ms,device_epoch_s,device_uptime_s,cpu_total_ticks,'
               'cpu_idle_ticks,mem_total_kb,mem_free_kb,mem_available_kb,'
               'cached_kb,swap_free_kb\n')
_PROC_HEADER = ('host_epoch_ms,device_epoch_s,device_uptime_s,pid,role,name,'
                'utime_ticks,stime_ticks,cpu_ms,rss_kb,start_uptime_s\n')
# Device wall clock minus device uptime in the made-up samples.
_OFFSET = 1000000.0


def _sys_row(uptime, epoch=None):
  epoch = uptime + _OFFSET if epoch is None else epoch
  return (f'0,{epoch},{uptime},{int(uptime * 400)},{int(uptime * 300)},'
          f'9,9,900,9,9\n')


def _proc_row(uptime, pid, cpu_ms, start_uptime='', role='codec'):
  return (f'0,{uptime + _OFFSET},{uptime},{pid},{role},proc{pid},1,1,{cpu_ms},'
          f'10,{start_uptime}\n')


def _csv_row(iteration, start_s, end_s, status='ok', rss_kb=1000):
  end_ms = '' if end_s is None else int((end_s + _OFFSET) * 1000)
  return (f'{iteration},{int((start_s + _OFFSET) * 1000)},200,0,,100,{status},'
          f'{rss_kb},{end_ms}\n')


class SummarizeTestCase(unittest.TestCase):
  """Base class with helpers that write bundles into a temp directory."""

  def setUp(self):
    # pylint: disable=consider-using-with
    self.temp = tempfile.TemporaryDirectory()
    self.addCleanup(self.temp.cleanup)

  # pylint: disable=too-many-positional-arguments
  def make_bundle(self,
                  name,
                  csv_rows,
                  sys_rows='',
                  proc_rows='',
                  manifest=None,
                  logcat=''):
    bundle = os.path.join(self.temp.name, name)
    os.makedirs(bundle)
    row_count = len(csv_rows)
    full_manifest = {
        'setup_error': None,
        'runner_timed_out': False,
        'runner_exit_code': 0,
        'host_exit_code': 0,
        'wall_duration_sec': 10.0,
        'args': {
            'iterations': row_count
        },
        'csv': {
            'csv_present': True,
            'row_count': row_count
        },
    }
    full_manifest.update(manifest or {})
    files = {
        'results.csv': _CSV_HEADER + ''.join(csv_rows),
        'manifest.json': json.dumps(full_manifest),
        'logcat.txt': logcat,
    }
    if sys_rows:
      files['sys_samples.csv'] = _SYS_HEADER + sys_rows
      files['proc_samples.csv'] = _PROC_HEADER + proc_rows
    for filename, content in files.items():
      with open(os.path.join(bundle, filename), 'w', encoding='utf-8') as f:
        f.write(content)
    return bundle

  def out_of_process(self, bundle):
    rows = summarize.load_authoritative_csv_rows(
        os.path.join(bundle, 'results.csv'))[1]
    return summarize.summarize_out_of_process(bundle, {}, rows)

  def write_matrix(self, cells):
    path = os.path.join(self.temp.name, 'matrix.json')
    with open(path, 'w', encoding='utf-8') as f:
      json.dump(cells, f)
    return path


class OutOfProcessWindowTest(SummarizeTestCase):

  def test_clock_offset_from_whole_second_timestamps(self):
    # `date +%s` rounds down, so each difference is short by up to 1 s; the
    # largest one is the closest to the real offset of 1000000.
    rows = [{
        'device_epoch_s': float(int(uptime + _OFFSET)),
        'device_uptime_s': uptime
    } for uptime in (50.9, 55.05, 60.5)]
    self.assertAlmostEqual(summarize.sample_clock_offset(rows), _OFFSET - 0.05)

  def test_clock_offset_from_subsecond_timestamps(self):
    rows = [{
        'device_epoch_s': uptime + _OFFSET + error,
        'device_uptime_s': uptime
    } for uptime, error in ((50.9, 0.0), (55.05, 0.004), (60.5, -0.004))]
    self.assertAlmostEqual(summarize.sample_clock_offset(rows), _OFFSET)

  def test_the_sample_taken_at_the_last_row_is_used(self):
    # The test runs from 100.0 to 113.7. Samples every 5 s from 98.3, and the
    # one requested by the last row at 114.4; the one at stop, 119.0, is not
    # part of the test.
    uptimes = (98.3, 103.3, 108.3, 113.3, 114.4, 119.0)
    bundle = self.make_bundle(
        'b', [_csv_row(0, 100.0, 106.0),
              _csv_row(1, 106.0, 113.7)], ''.join(_sys_row(u) for u in uptimes),
        ''.join(_proc_row(u, 600, u * 250) for u in uptimes))
    result = self.out_of_process(bundle)
    self.assertEqual(result['window_sample_count'], 4)
    self.assertAlmostEqual(result['window_sec'], 11.1)
    self.assertAlmostEqual(result['test_duration_sec'], 13.7)
    self.assertAlmostEqual(result['codec_cpu_load'], 0.25)

  def test_whole_second_timestamps_do_not_lose_the_end_sample(self):
    uptimes = (103.3, 108.3, 113.3, 114.95)
    bundle = self.make_bundle(
        'b', [_csv_row(0, 100.0, 113.7)],
        ''.join(_sys_row(u, epoch=int(u + _OFFSET)) for u in uptimes))
    self.assertEqual(self.out_of_process(bundle)['window_sample_count'], 4)

  def test_rows_without_an_end_time_fall_back_to_an_estimate(self):
    uptimes = (100.2, 100.4, 105.0)
    bundle = self.make_bundle('b', [_csv_row(0, 100.0, None)],
                              ''.join(_sys_row(u) for u in uptimes))
    result = self.out_of_process(bundle)
    # 200 ms to presenting plus 100 ms of destroy.
    self.assertAlmostEqual(result['test_duration_sec'], 0.3)
    self.assertEqual(result['window_sample_count'], 2)


class PerProcessCpuTest(SummarizeTestCase):

  def _bundle(self, proc_rows):
    uptimes = (100.0, 105.0, 110.0, 115.0, 120.0)
    return self.make_bundle('b', [_csv_row(0, 100.0, 120.0)],
                            ''.join(_sys_row(u) for u in uptimes), proc_rows)

  def test_process_started_in_the_window_counts_from_its_start(self):
    # Started at 108 and first sampled at 110 with 400 ms already consumed.
    result = self.out_of_process(
        self._bundle(
            _proc_row(110.0, 700, 400.0, start_uptime=108.0) +
            _proc_row(115.0, 700, 1400.0, start_uptime=108.0) +
            _proc_row(120.0, 700, 2400.0, start_uptime=108.0)))
    process = result['processes'][0]
    self.assertTrue(process['started_in_window'])
    self.assertAlmostEqual(process['cpu_ms'], 2400.0)
    self.assertAlmostEqual(process['observed_sec'], 12.0)
    # Over the 12 s it existed, not the 20 s window.
    self.assertAlmostEqual(process['cpu_load'], 0.2)
    # All codec processes together, over the window.
    self.assertAlmostEqual(result['codec_cpu_load'], 0.12)

  def test_process_started_in_the_window_and_sampled_once(self):
    result = self.out_of_process(
        self._bundle(_proc_row(120.0, 700, 900.0, start_uptime=117.0)))
    self.assertAlmostEqual(result['processes'][0]['cpu_ms'], 900.0)
    self.assertAlmostEqual(result['processes'][0]['cpu_load'], 0.3)
    self.assertAlmostEqual(result['codec_cpu_load'], 0.045)

  def test_process_started_between_window_start_and_first_sample(self):
    # The test starts at 100.0 and the first sample is only at 103.0; the
    # process started at 101.0 and had used 500 ms by its first sample.
    uptimes = (103.0, 108.0, 113.0)
    bundle = self.make_bundle(
        'late', [_csv_row(0, 100.0, 113.0)],
        ''.join(_sys_row(u) for u in uptimes),
        _proc_row(103.0, 700, 500.0, start_uptime=101.0) +
        _proc_row(113.0, 700, 3000.0, start_uptime=101.0))
    process = self.out_of_process(bundle)['processes'][0]
    self.assertTrue(process['started_in_window'])
    self.assertAlmostEqual(process['cpu_ms'], 3000.0)
    self.assertAlmostEqual(process['observed_sec'], 12.0)
    self.assertAlmostEqual(process['cpu_load'], 0.25)

  def test_process_started_just_before_the_test_is_not_new(self):
    uptimes = (103.0, 108.0, 113.0)
    bundle = self.make_bundle(
        'early', [_csv_row(0, 100.0, 113.0)],
        ''.join(_sys_row(u) for u in uptimes),
        _proc_row(103.0, 700, 500.0, start_uptime=98.0) +
        _proc_row(113.0, 700, 3000.0, start_uptime=98.0))
    process = self.out_of_process(bundle)['processes'][0]
    self.assertFalse(process['started_in_window'])
    self.assertAlmostEqual(process['cpu_ms'], 2500.0)

  def test_process_that_predates_the_window_uses_the_difference(self):
    result = self.out_of_process(
        self._bundle(
            _proc_row(100.0, 600, 5000.0, start_uptime=20.0) +
            _proc_row(110.0, 600, 6000.0, start_uptime=20.0)))
    process = result['processes'][0]
    self.assertFalse(process['started_in_window'])
    self.assertAlmostEqual(process['cpu_ms'], 1000.0)
    # Observed for 10 s of the 20 s window.
    self.assertAlmostEqual(process['cpu_load'], 0.1)
    self.assertAlmostEqual(result['codec_cpu_load'], 0.05)

  def test_old_process_sampled_once_has_no_load(self):
    result = self.out_of_process(
        self._bundle(_proc_row(110.0, 600, 5000.0, start_uptime=20.0)))
    self.assertIsNone(result['processes'][0]['cpu_load'])
    self.assertIsNone(result['codec_cpu_load'])
    self.assertTrue(result['unavailable_reason'])


class DeviceNotAwakeTest(SummarizeTestCase):

  def _cells(self):
    self.make_bundle('off',
                     [_csv_row(0, 100.0, 101.0),
                      _csv_row(1, 101.0, 102.0)])
    self.make_bundle(
        'on', [
            _csv_row(0, 100.0, 101.0, status='create_failed'),
            _csv_row(1, 101.0, 102.0)
        ],
        manifest={
            'wakefulness': {
                'device_not_awake': True,
                'at_end': 'Dreaming'
            }
        })
    return [{
        'name': 'off',
        'pair': 'p',
        'arm': 'off',
        'iterations': 2
    }, {
        'name': 'on',
        'pair': 'p',
        'arm': 'on',
        'iterations': 2
    }]

  def test_bundle_with_failures_from_a_sleeping_device_is_incomplete(self):
    summary = summarize.build_summary(
        self.write_matrix(self._cells()), self.temp.name)
    on_bundle = summary['cells'][1]['bundle']
    self.assertEqual(on_bundle['status'], 'incomplete')
    self.assertEqual(on_bundle['incomplete_reason'],
                     'device_not_awake_during_run')
    self.assertEqual(summary['cells'][0]['bundle']['status'], 'complete')

  def test_pair_with_an_incomplete_arm_has_no_deltas(self):
    summary = summarize.build_summary(
        self.write_matrix(self._cells()), self.temp.name)
    pair = summary['pairs'][0]
    self.assertFalse(pair['comparable'])
    self.assertIsNone(pair['ctp_median_delta_ms'])
    self.assertIsNone(pair['destroy_median_delta_ms'])
    self.assertTrue(pair['headline'])
    for row in pair['headline']:
      self.assertIsNone(row['delta'], row['key'])
      self.assertIsNone(row['delta_pct'], row['key'])
    self.assertIn('No deltas', summarize.render_markdown(summary))

  def test_incomplete_run_is_left_out_of_the_noise_floor(self):
    for index in (1, 2, 3):
      manifest = ({
          'wakefulness': {
              'device_not_awake': True
          }
      } if index == 3 else None)
      status = 'create_failed' if index == 3 else 'ok'
      self.make_bundle(
          f'base/run_{index}', [
              _csv_row(0, 100.0, 101.0, status=status),
              _csv_row(1, 101.0, 102.0, rss_kb=1000 + index)
          ],
          manifest=manifest)
    summary = summarize.build_summary(
        self.write_matrix([{
            'name': 'base',
            'repeat': 3,
            'iterations': 2
        }]), self.temp.name)
    self.assertEqual(summary['noise_floor'][0]['complete_run_count'], 2)


class PercentTest(SummarizeTestCase):

  def _pair_summary(self, off_growth, on_growth):
    for name, growth in (('off', off_growth), ('on', on_growth)):
      self.make_bundle(name, [
          _csv_row(0, 100.0, 101.0, rss_kb=5000),
          _csv_row(1, 101.0, 102.0, rss_kb=5000 + growth)
      ])
    return summarize.build_summary(
        self.write_matrix([{
            'name': 'off',
            'pair': 'p',
            'arm': 'off',
            'iterations': 2
        }, {
            'name': 'on',
            'pair': 'p',
            'arm': 'on',
            'iterations': 2
        }]), self.temp.name)

  def test_no_percentage_for_a_metric_that_is_a_difference(self):
    summary = self._pair_summary(off_growth=-100, on_growth=300)
    rows = {row['key']: row for row in summary['pairs'][0]['headline']}
    self.assertEqual(rows['rss_growth_kb']['delta'], 400)
    self.assertIsNone(rows['rss_growth_kb']['delta_pct'])
    # A plain metric keeps its percentage.
    self.assertEqual(rows['rss_end_kb']['delta'], 400)
    self.assertAlmostEqual(
        rows['rss_end_kb']['delta_pct'], 100.0 * 400 / 4900, places=2)

  def test_noise_floor_has_no_percentage_of_a_near_zero_median(self):
    for index, growth in ((1, -50), (2, 10), (3, 400)):
      self.make_bundle(f'base/run_{index}', [
          _csv_row(0, 100.0, 101.0, rss_kb=5000),
          _csv_row(1, 101.0, 102.0, rss_kb=5000 + growth)
      ])
    summary = summarize.build_summary(
        self.write_matrix([{
            'name': 'base',
            'repeat': 3,
            'iterations': 2
        }]), self.temp.name)
    metrics = {m['key']: m for m in summary['noise_floor'][0]['metrics']}
    self.assertEqual(metrics['rss_growth_kb']['range'], 450)
    self.assertIsNone(metrics['rss_growth_kb']['range_pct_of_median'])
    self.assertIsNotNone(metrics['rss_end_kb']['range_pct_of_median'])


class LogPatternTest(unittest.TestCase):

  def test_hardware_decoder_pattern_follows_the_software_name_rule(self):
    regex = re.compile(
        next(p.regex
             for p in summarize.LOG_PATTERNS
             if p.key == 'hw_decoder_create_java'))
    for name in ('c2.android.aac.decoder', 'C2.Android.av1.decoder',
                 'c2.google.av1.decoder', 'OMX.google.h264.decoder',
                 'omx.google.vp9.decoder'):
      self.assertIsNone(regex.search(f'Creating "{name}" decoder.'), name)
    for name in ('OMX.MTK.VIDEO.DECODER.VP9', 'c2.vendor.av1.decoder',
                 'c2.googlex.decoder'):
      self.assertIsNotNone(regex.search(f'Creating "{name}" decoder.'), name)

  def test_forced_codec_teardown_is_counted_from_any_process(self):
    regex = re.compile(
        next(p for p in summarize.LOG_PATTERNS
             if p.key == 'codec_release_timeout').regex)
    self.assertIsNotNone(
        regex.search('ACodec  : [OMX.vendor.avc] forcing the release of codec'))
    self.assertIsNotNone(
        regex.search('OMXNodeInstance: !!! failed to enter Loaded state'))
    self.assertIsNone(regex.search('ACodec  : releasing the codec'))


class CreationsByPhaseTest(SummarizeTestCase):

  def test_creations_are_split_by_the_playback_phase_of_the_rows(self):
    header = ('iteration,start_time,start_epoch_ms,create_to_presenting_ms,'
              'seeks_completed,destroy_ms,status,startup_wall_ms,'
              'playback_wall_ms,playback_loops,end_epoch_ms\n')
    # Local time is 8 h behind UTC. Each row: 1 s of startup, 10 s of
    # playback with 2 restarts, 0.5 s of destroy.
    csv_rows = (
        '0,2026-03-01 10:00:00.000,1772388000000,900,0,500,ok,1000,10000,2,'
        '1772388011500\n'
        '1,2026-03-01 10:00:12.000,1772388012000,900,0,500,ok,1000,10000,2,'
        '1772388023500\n')
    create = '   900   950 I starboard: [x] CreateVideoMediaCodec: av1\n'
    logcat = (
        '03-01 09:59:50.000  3209  3367 I ActivityManager: Start proc '
        '900:org.chromium.native_test:test_process/u0a1 for x\n' +
        ''.join(f'03-01 {stamp}{create}'
                for stamp in ('10:00:00.300', '10:00:04.000', '10:00:08.000',
                              '10:00:12.300', '10:00:16.000', '10:00:20.000')))
    bundle = os.path.join(self.temp.name, 'b')
    os.makedirs(bundle)
    for name, text in (('results.csv', header + csv_rows), ('logcat.txt',
                                                            logcat)):
      with open(os.path.join(bundle, name), 'w', encoding='utf-8') as f:
        f.write(text)
    rows = summarize.load_authoritative_csv_rows(
        os.path.join(bundle, 'results.csv'))[1]
    events = summarize.count_log_events(
        os.path.join(bundle, 'logcat.txt'), len(rows), rows)
    self.assertEqual(events['counts']['video_codec_create_cpp'], 6)
    phases = events['codec_creations_by_phase']
    self.assertTrue(phases['available'])
    self.assertEqual(phases['playback_loops'], 4)
    self.assertEqual(
        phases['patterns']['video_codec_create_cpp'], {
            'in_playback': 4,
            'outside_playback': 2,
            'outside_playback_per_row': 1.0,
            'in_playback_per_loop': 1.0,
        })

  def _split(self, csv_rows, stamps):
    header = ('iteration,start_time,start_epoch_ms,create_to_presenting_ms,'
              'seeks_completed,destroy_ms,status,startup_wall_ms,'
              'playback_wall_ms,playback_loops,end_epoch_ms\n')
    path = os.path.join(self.temp.name, 'results.csv')
    with open(path, 'w', encoding='utf-8') as f:
      f.write(header + csv_rows)
    rows = summarize.load_authoritative_csv_rows(path)[1]
    return summarize.split_creations_by_phase(
        {'video_codec_create_cpp': stamps},
        rows)['patterns']['video_codec_create_cpp']

  def test_run_across_new_year(self):
    # 2026-12-31 23:59:50 UTC is 1798761590; local time is UTC. Row 0 plays
    # from 23:59:51 to 00:00:01 of the next year, row 1 from 00:00:03 to
    # 00:00:13.
    csv_rows = (
        '0,2026-12-31 23:59:50.000,1798761590000,900,0,500,ok,1000,10000,1,'
        '1798761601500\n'
        '1,2027-01-01 00:00:02.000,1798761602000,900,0,500,ok,1000,10000,1,'
        '1798761613500\n')
    split = self._split(csv_rows, [
        '12-31 23:59:50.300', '12-31 23:59:58.000', '01-01 00:00:00.500',
        '01-01 00:00:02.300', '01-01 00:00:08.000'
    ])
    self.assertEqual(split['in_playback'], 3)
    self.assertEqual(split['outside_playback'], 2)

  def test_each_row_uses_its_own_clock_offset(self):
    # The device's time zone changes from UTC-8 to UTC between the rows:
    # the same epoch second is 10:00 local in row 0 and 18:00 local in row 1.
    csv_rows = (
        '0,2026-03-01 10:00:00.000,1772388000000,900,0,500,ok,1000,10000,1,'
        '1772388011500\n'
        '1,2026-03-01 18:00:12.000,1772388012000,900,0,500,ok,1000,10000,1,'
        '1772388023500\n')
    split = self._split(csv_rows, [
        '03-01 10:00:05.000', '03-01 18:00:18.000', '03-01 18:00:20.000',
        '03-01 10:00:18.000'
    ])
    self.assertEqual(split['in_playback'], 3)
    self.assertEqual(split['outside_playback'], 1)

  def test_bundles_without_a_playback_phase_have_no_split(self):
    bundle = self.make_bundle('b', [_csv_row(0, 100.0, 101.0)])
    rows = summarize.load_authoritative_csv_rows(
        os.path.join(bundle, 'results.csv'))[1]
    events = summarize.count_log_events(
        os.path.join(bundle, 'logcat.txt'), len(rows), rows)
    self.assertFalse(events['codec_creations_by_phase']['available'])


class WithoutMatrixTest(SummarizeTestCase):

  def test_single_bundle_directory(self):
    bundle = self.make_bundle(
        'single', [_csv_row(0, 100.0, 101.0),
                   _csv_row(1, 101.0, 102.0)])
    summary = summarize.build_summary(None, bundle)
    self.assertIsNone(summary['matrix_path'])
    self.assertEqual([c['name'] for c in summary['cells']], ['single'])
    self.assertEqual(summary['cells'][0]['bundle']['status'], 'complete')
    self.assertEqual(summary['cells'][0]['bundle']['row_count'], 2)
    self.assertIn('**Matrix:** none', summarize.render_markdown(summary))

  def test_directory_of_bundles_and_repeat_runs(self):
    self.make_bundle('a', [_csv_row(0, 100.0, 101.0)])
    self.make_bundle('rep/run_1', [_csv_row(0, 100.0, 101.0)])
    self.make_bundle('rep/run_2', [_csv_row(0, 100.0, 101.0)])
    os.makedirs(os.path.join(self.temp.name, '_incomplete', 'old'))
    summary = summarize.build_summary(None, self.temp.name)
    self.assertEqual([(c['name'], c['repeat']) for c in summary['cells']],
                     [('a', None), ('rep', 2)])
    self.assertEqual(len(summary['cells'][1]['runs']), 2)

  def test_directory_without_bundles_is_an_error(self):
    with self.assertRaises(ValueError):
      summarize.build_summary(None, self.temp.name)

  def test_main_accepts_a_missing_matrix_argument(self):
    bundle = self.make_bundle('single', [_csv_row(0, 100.0, 101.0)])
    out_md = os.path.join(self.temp.name, 'out.md')
    return_code = summarize.main([
        '--bundles-dir', bundle, '--out-json',
        os.path.join(self.temp.name, 'out.json'), '--out-md', out_md
    ])
    self.assertEqual(return_code, 0)
    self.assertTrue(os.path.isfile(out_md))


class SectionNumberTest(SummarizeTestCase):

  def test_noise_floor_follows_findings_when_there_are_no_pairs(self):
    for index in (1, 2):
      self.make_bundle(f'base/run_{index}', [
          _csv_row(0, 100.0, 101.0),
          _csv_row(1, 101.0, 102.0, rss_kb=1000 + index)
      ])
    markdown = summarize.render_markdown(
        summarize.build_summary(
            self.write_matrix([{
                'name': 'base',
                'repeat': 2,
                'iterations': 2
            }]), self.temp.name))
    self.assertEqual(
        re.findall(r'^## (\d+)\.', markdown, flags=re.MULTILINE),
        ['1', '2', '3'])
    self.assertIn('## 3. Noise Floor', markdown)

  def test_noise_floor_follows_pairs_when_there_are_pairs(self):
    cells = [{'name': 'base', 'repeat': 2, 'iterations': 2}]
    for index in (1, 2):
      self.make_bundle(f'base/run_{index}', [
          _csv_row(0, 100.0, 101.0),
          _csv_row(1, 101.0, 102.0, rss_kb=1000 + index)
      ])
    for arm in ('off', 'on'):
      self.make_bundle(arm,
                       [_csv_row(0, 100.0, 101.0),
                        _csv_row(1, 101.0, 102.0)])
      cells.append({'name': arm, 'pair': 'p', 'arm': arm, 'iterations': 2})
    markdown = summarize.render_markdown(
        summarize.build_summary(self.write_matrix(cells), self.temp.name))
    self.assertIn('## 3. Paired', markdown)
    self.assertIn('## 4. Noise Floor', markdown)


def _threadtime(stamp, pid, tid, message):
  return f'03-01 {stamp} {pid:5d} {tid:5d} I {message}\n'


_START_PROC = _threadtime(
    '09:59:50.000', 3209, 3367,
    'ActivityManager: Start proc 900:org.chromium.native_test:test_process/'
    'u0a1 for x')


class GenericCsvTestCase(SummarizeTestCase):
  """Helpers for bundles whose CSV has columns chosen by the test."""

  def write_bundle(self, name, columns, rows, logcat=''):
    bundle = os.path.join(self.temp.name, name)
    os.makedirs(bundle)
    text = ','.join(columns) + '\n' + ''.join(
        ','.join(str(row.get(column, ''))
                 for column in columns) + '\n'
        for row in rows)
    manifest = {
        'setup_error': None,
        'runner_timed_out': False,
        'runner_exit_code': 0,
        'host_exit_code': 0,
        'args': {
            'iterations': len(rows)
        },
        'csv': {
            'csv_present': True,
            'row_count': len(rows)
        },
    }
    for filename, content in (('results.csv', text), ('manifest.json',
                                                      json.dumps(manifest)),
                              ('logcat.txt', logcat)):
      with open(os.path.join(bundle, filename), 'w', encoding='utf-8') as f:
        f.write(content)
    return bundle

  def load_rows(self, bundle):
    return summarize.load_authoritative_csv_rows(
        os.path.join(bundle, 'results.csv'))[1]

  def latency_rows(self, create_ms, destroy_ms=None, seek_ms=None):
    """Returns `ok` rows with the given per-row latencies."""
    destroy_ms = destroy_ms or [10] * len(create_ms)
    seek_ms = seek_ms or [''] * len(create_ms)
    return [{
        'iteration': index,
        'status': 'ok',
        'create_to_presenting_ms': create,
        'destroy_ms': destroy,
        'seek_max_ms': seek,
    } for index, (create, destroy,
                  seek) in enumerate(zip(create_ms, destroy_ms, seek_ms))]

  latency_columns = ('iteration', 'status', 'create_to_presenting_ms',
                     'destroy_ms', 'seek_max_ms')


class FrameCountTest(GenericCsvTestCase):

  columns = ('iteration', 'status', 'playback_wall_ms',
             'playback_total_video_frames', 'playback_dropped_video_frames',
             'playback_written_video_frames')

  def test_dropped_rate_is_over_the_frames_due(self):
    # A phase shorter than the clip on a player that took the whole clip
    # during preroll: nothing is written during the phase.
    bundle = self.write_bundle('b', self.columns, [{
        'iteration': index,
        'status': 'ok',
        'playback_wall_ms': 2000,
        'playback_total_video_frames': 50,
        'playback_dropped_video_frames': 5,
        'playback_written_video_frames': 0,
    } for index in range(2)])
    metrics = summarize.compute_resource_metrics(self.load_rows(bundle))
    self.assertEqual(metrics['video_frames_total'], 100)
    self.assertEqual(metrics['written_video_frames_total'], 0)
    self.assertEqual(metrics['video_frames_basis'], 'due')
    self.assertAlmostEqual(metrics['dropped_frame_rate_pct'], 10.0)

  def test_bundle_from_before_the_written_column_is_marked(self):
    bundle = self.write_bundle('b', self.columns[:-1], [{
        'iteration': 0,
        'status': 'ok',
        'playback_wall_ms': 2000,
        'playback_total_video_frames': 240,
        'playback_dropped_video_frames': 0,
    }])
    metrics = summarize.compute_resource_metrics(self.load_rows(bundle))
    self.assertEqual(metrics['video_frames_basis'], 'written')
    self.assertIsNone(metrics['written_video_frames_total'])


class SmallNTest(GenericCsvTestCase):

  def test_few_values_are_listed_instead_of_percentiles(self):
    few = summarize.summarize_values([120.0, 2215.0, 118.0])
    self.assertEqual(few['values'], [118.0, 120.0, 2215.0])
    many = summarize.summarize_values([float(v) for v in range(5)])
    self.assertIsNone(many['values'])
    # pylint: disable=protected-access
    self.assertEqual(summarize._fmt_quad(few), 'n=3: 118.00, 120.00, 2215.00')
    self.assertEqual(
        summarize._fmt_quad(many), '2.00 / 4.00 / 4.00 / 4.00 (n=5)')

  def test_report_lists_the_rows_of_a_three_iteration_cell(self):
    self.write_bundle('soak', self.latency_columns,
                      self.latency_rows([300, 120, 2215, 118]))
    summary = summarize.build_summary(None, self.temp.name)
    markdown = summarize.render_markdown(summary)
    self.assertIn('n=3: 118.00, 120.00, 2215.00', markdown)
    self.assertNotIn('2215.00 / 2215.00', markdown)

  def test_noise_floor_flags_runs_with_few_rows(self):
    for index, creates in ((1, [300, 100, 104]), (2, [300, 100, 2000])):
      self.write_bundle(f'base/run_{index}', self.latency_columns,
                        self.latency_rows(creates))
    summary = summarize.build_summary(None, self.temp.name)
    noise = summary['noise_floor'][0]
    self.assertTrue(noise['small_n'])
    self.assertEqual(noise['min_steady_ok_rows'], 2)
    metrics = {m['key']: m for m in noise['metrics']}
    self.assertIsNone(metrics['ctp_median_ms']['range_pct_of_median'])
    self.assertIn('steady `ok` row(s)', summarize.render_markdown(summary))

  def test_noise_floor_keeps_percentages_with_enough_rows(self):
    for index, base in ((1, 100), (2, 110)):
      self.write_bundle(f'base/run_{index}', self.latency_columns,
                        self.latency_rows([300] + [base] * 6))
    noise = summarize.build_summary(None, self.temp.name)['noise_floor'][0]
    self.assertFalse(noise['small_n'])
    metrics = {m['key']: m for m in noise['metrics']}
    self.assertIsNotNone(metrics['ctp_median_ms']['range_pct_of_median'])


class SlowRowsTest(GenericCsvTestCase):

  def test_slow_rows_are_split_by_kind_and_by_all_or_steady(self):
    bundle = self.write_bundle(
        'b', self.latency_columns,
        self.latency_rows(
            create_ms=[1600, 100, 1700, 100, 100],
            destroy_ms=[2000, 10, 10, 3000, 10],
            seek_ms=[10, 10, 10, 10, 1500]) + [{
                'iteration': 5,
                'status': 'create_failed',
                'create_to_presenting_ms': 9999,
            }])
    slow = summarize.compute_slow_rows(self.load_rows(bundle), 1500.0)
    self.assertEqual(slow['ok_row_count'], 5)
    self.assertEqual(slow['steady_ok_row_count'], 4)
    self.assertEqual(slow['create'], {
        'all_rows': 2,
        'steady_rows': 1,
        'iterations': [0, 2]
    })
    self.assertEqual(slow['destroy'], {
        'all_rows': 2,
        'steady_rows': 1,
        'iterations': [0, 3]
    })
    self.assertEqual(slow['seek']['iterations'], [4])
    self.assertEqual(slow['any'], {
        'all_rows': 4,
        'steady_rows': 3,
        'iterations': [0, 2, 3, 4]
    })
    summary = summarize.build_summary(None, bundle)
    self.assertEqual(summary['cells'][0]['bundle']['slow_rows'], slow)
    self.assertIn('| 2 / 1 (rows 0, 2) | 1 / 1 (rows 4) | 2 / 1 (rows 0, 3) |',
                  summarize.render_markdown(summary))


class RateStatisticsTest(GenericCsvTestCase):

  def test_wilson_interval(self):
    low, high = summarize.wilson_interval(1, 100)
    self.assertAlmostEqual(low, 0.001767, places=5)
    self.assertAlmostEqual(high, 0.054486, places=5)
    low, high = summarize.wilson_interval(0, 20)
    self.assertEqual(low, 0.0)
    self.assertAlmostEqual(high, 0.161125, places=5)
    self.assertEqual(summarize.wilson_interval(0, 0), (None, None))

  def test_fisher_exact(self):

    def reference(a_hits, a_total, b_hits, b_total):
      """The same test from exact binomial coefficients."""
      hits = a_hits + b_hits
      denominator = math.comb(a_total + b_total, hits)
      probabilities = [
          fractions.Fraction(
              math.comb(a_total, a) * math.comb(b_total, hits - a), denominator)
          for a in range(max(0, hits - b_total),
                         min(hits, a_total) + 1)
      ]
      observed = fractions.Fraction(
          math.comb(a_total, a_hits) * math.comb(b_total, b_hits), denominator)
      return float(sum(p for p in probabilities if p <= observed))

    # 0 of 50 against 5 of 50: twice the chance that all 5 fall on one side.
    self.assertAlmostEqual(
        summarize.fisher_exact_p(0, 50, 5, 50),
        2 * math.comb(50, 5) / math.comb(100, 5),
        places=9)
    for table in ((1, 100, 9, 100), (3, 10, 3, 10), (6, 20, 0, 20),
                  (2, 199, 11, 150), (0, 7, 0, 9), (40, 1000, 61, 1000)):
      self.assertAlmostEqual(
          summarize.fisher_exact_p(*table),
          reference(*table),
          places=9,
          msg=table)
    self.assertIsNone(summarize.fisher_exact_p(0, 0, 1, 5))

  def _pair(self, off_creates, on_creates):
    self.write_bundle('off', self.latency_columns,
                      self.latency_rows(off_creates))
    self.write_bundle('on', self.latency_columns, self.latency_rows(on_creates))
    cells = [{
        'name': arm,
        'pair': 'p',
        'arm': arm,
        'iterations': len(off_creates)
    } for arm in ('off', 'on')]
    return summarize.build_summary(self.write_matrix(cells), self.temp.name)

  def test_pair_reports_slow_row_rates_with_intervals_and_p(self):
    # Row 0 is slow in both arms and does not count; of the 20 steady rows,
    # 6 are slow with the flag off and none with it on.
    summary = self._pair([2000] + [1600] * 6 + [100] * 14, [2000] + [100] * 20)
    rates = {rate['kind']: rate for rate in summary['pairs'][0]['rates']}
    self.assertEqual(rates['create']['off']['count'], 6)
    self.assertEqual(rates['create']['off']['total'], 20)
    self.assertEqual(rates['create']['on']['count'], 0)
    self.assertAlmostEqual(rates['create']['off']['wilson_low'], 0.145, 2)
    self.assertAlmostEqual(rates['create']['on']['wilson_high'], 0.161, 2)
    self.assertAlmostEqual(rates['create']['fisher_p'], 0.0202, places=3)
    self.assertEqual(rates['destroy']['off']['count'], 0)
    self.assertEqual(rates['failed']['off']['total'], 21)
    markdown = summarize.render_markdown(summary)
    self.assertIn('6/20 (30.0%, 14.5-51.9%)', markdown)
    self.assertIn('0.0202', markdown)

  def test_repeat_cell_pools_slow_rows_over_its_runs(self):
    for index, creates in ((1, [300] + [100] * 9 + [1600]),
                           (2, [300] + [100] * 10)):
      self.write_bundle(f'base/run_{index}', self.latency_columns,
                        self.latency_rows(creates))
    noise = summarize.build_summary(None, self.temp.name)['noise_floor'][0]
    rates = {rate['kind']: rate for rate in noise['rates']}
    self.assertEqual(rates['create']['count'], 1)
    self.assertEqual(rates['create']['total'], 20)
    self.assertEqual(rates['create']['per_run'], [1, 0])
    self.assertAlmostEqual(rates['create']['wilson_high'], 0.236, places=2)


class RoundingTest(GenericCsvTestCase):

  def test_spread_is_computed_before_rounding(self):
    # Playback CPU loads of 0.31234 and 0.31238: the spread of 0.00004 would
    # vanish if the loads were rounded to 4 decimals first.
    columns = ('iteration', 'status', 'playback_wall_ms', 'playback_cpu_ms')
    for index, cpu_ms in ((1, 3123.4), (2, 3123.8)):
      self.write_bundle(f'base/run_{index}', columns, [{
          'iteration': 0,
          'status': 'ok',
          'playback_wall_ms': 10000,
          'playback_cpu_ms': cpu_ms,
      }])
    noise = summarize.build_summary(None, self.temp.name)['noise_floor'][0]
    metrics = {m['key']: m for m in noise['metrics']}
    self.assertAlmostEqual(
        metrics['playback_cpu_load']['range'], 0.00004, places=6)

  def test_process_loads_keep_six_decimals(self):
    bundle = self.make_bundle(
        'b', [_csv_row(0, 100.0, 103.0)],
        ''.join(_sys_row(u) for u in (100.0, 103.0)),
        _proc_row(100.0, 600, 0.0) + _proc_row(103.0, 600, 1.0))
    result = self.out_of_process(bundle)
    self.assertAlmostEqual(result['codec_cpu_load'], 0.000333, places=6)
    self.assertNotEqual(result['codec_cpu_load'], 0.0003)


class LogTimingTest(GenericCsvTestCase):

  columns = ('iteration', 'start_time', 'start_epoch_ms', 'status')

  def _events(self, logcat, row_count=3):
    rows = [{
        'iteration': index,
        'start_time': f'2026-03-01 10:00:{index * 10:02d}.000',
        'start_epoch_ms': 1772388000000 + index * 10000,
        'status': 'ok',
    } for index in range(row_count)]
    bundle = self.write_bundle('b', self.columns, rows, _START_PROC + logcat)
    loaded = self.load_rows(bundle)
    return summarize.count_log_events(
        os.path.join(bundle, 'logcat.txt'), len(loaded), loaded)

  def test_forced_teardown_lines_are_grouped_into_episodes(self):
    events = self._events(
        _threadtime('10:00:01.000', 900, 950,
                    'ACodec  : [x] forcing the release of codec') +
        _threadtime('10:00:01.200', 400, 401,
                    'OMXNodeInstance: !!! failed to enter Loaded state') +
        _threadtime('10:00:12.000', 900, 950,
                    'ACodec  : [x] forcing the release of codec') +
        _threadtime('10:00:25.000', 900, 950,
                    'ACodec  : [x] forcing the release of codec') +
        _threadtime('10:00:29.500', 400, 401,
                    'OMXNodeInstance: !!! failed to enter Loaded state'))
    self.assertEqual(events['counts']['codec_release_timeout'], 5)
    self.assertEqual(events['episodes']['codec_release_timeout'], 3)

  def test_reclaim_is_timed_to_the_next_line_of_its_thread(self):
    reclaim = 'MediaCodec: MediaCodec::reclaim(0xf1f85870) OMX.x.decoder'
    events = self._events(
        # Returns at once.
        _threadtime('10:00:01.000', 900, 950, reclaim) +
        _threadtime('10:00:01.002', 900, 950,
                    'MediaCodec: MediaCodec looper is gone, skip reclaim') +
        # 600 ms, in iteration 1; other threads log meanwhile.
        _threadtime('10:00:11.000', 900, 951, reclaim) +
        _threadtime('10:00:11.100', 900, 950, 'starboard: something else') +
        _threadtime('10:00:11.300', 333, 951, 'other: same tid, other pid') +
        _threadtime('10:00:11.600', 900, 951, 'CCodec: released') +
        # 2 s, in iteration 2.
        _threadtime('10:00:21.000', 900, 952, reclaim) +
        _threadtime('10:00:23.000', 900, 952, 'CCodec: released') +
        # Another process's reclaim does not count.
        _threadtime('10:00:24.000', 777, 778, reclaim) +
        _threadtime('10:00:29.000', 777, 778, 'x: y') +
        # The thread never logs again.
        _threadtime('10:00:29.500', 900, 953, reclaim))
    self.assertEqual(events['counts']['mediacodec_reclaim'], 4)
    # pylint: disable=unsubscriptable-object
    timing = events['blocking_reclaims']
    self.assertEqual(timing['measured'], 3)
    self.assertEqual(timing['unfinished'], 1)
    self.assertEqual(timing['ge_50_ms'], 2)
    self.assertEqual(timing['ge_400_ms'], 2)
    self.assertEqual(timing['ge_1500_ms'], 1)
    self.assertAlmostEqual(timing['median_ms'], 600.0)
    self.assertAlmostEqual(timing['max_ms'], 2000.0)
    self.assertEqual(timing['iterations_ge_400_ms'], [1, 2])
    self.assertEqual(timing['iterations_ge_1500_ms'], [2])

  def test_tagged_lines_are_counted_by_tag_and_reason(self):

    def line(stamp, message, pid=900):
      return _threadtime(stamp, pid, 950, f'starboard_media: {message}')

    events = self._events(
        line('10:00:01.000', 'ReuseVideoCodec: parked codec=x') +
        line('10:00:02.000', 'ReuseVideoCodec: reused codec=x') +
        line('10:00:03.000', 'ReuseVideoCodec: reused codec=x') +
        line('10:00:04.000',
             'ReuseVideoCodec: not_reused reason=nothing_parked request=y') +
        line('10:00:05.000',
             'ReuseVideoCodec: not_reused reason=mime_mismatch request=y') +
        line('10:00:05.500',
             'ReuseVideoCodec: not_reused reason=mime_mismatch request=z') +
        line('10:00:06.000', 'ReuseVideoCodec: reused codec=x', pid=777) +
        line('10:00:07.000',
             '[x] Skipped MediaCodec flush in destructor: type=video') +
        line('10:00:07.100',
             '[x] Skipped MediaCodec flush in destructor: type=audio') +
        line('10:00:07.200',
             '[x] Skipped MediaCodec flush in destructor: type=video') +
        line('10:00:08.000',
             'PushBlankBuffersOnStop: set=1 stop_called=1 codec=x') + line(
                 '10:00:09.000',
                 'PushBlankBuffersOnStop: released codec=x stop_ms=40 '
                 'release_ms=12') + line(
                     '10:00:09.500',
                     'PushBlankBuffersOnStop: released codec=x stop_ms=-1 '
                     'release_ms=30') + line(
                         '10:00:09.900',
                         'PushBlankBuffersOnStop: released codec=x stop_ms=60 '
                         'release_ms=18'))
    tagged = events['tagged']
    reuse = tagged['reuse_video_codec']
    self.assertEqual(reuse['total'], 6)
    self.assertEqual(
        {
            tag: entry['count'] for tag, entry in reuse['tags'].items()
        }, {
            'not_reused': 3,
            'parked': 1,
            'reused': 2
        })
    self.assertEqual(reuse['tags']['not_reused']['by_reason'], {
        'mime_mismatch': 2,
        'nothing_parked': 1
    })
    self.assertEqual(
        {
            tag: entry['count']
            for tag, entry in tagged['skipped_codec_flush']['tags'].items()
        }, {
            'audio': 1,
            'video': 2
        })
    blank = tagged['push_blank_buffers_on_stop']
    self.assertEqual(blank['tags']['set']['count'], 1)
    self.assertEqual(blank['tags']['released']['count'], 3)
    # A stop_ms of -1 means that stop was not called.
    self.assertEqual(blank['numeric']['stop_ms'], {
        'n': 2,
        'median': 50.0,
        'p95': 60.0,
        'max': 60.0
    })
    self.assertEqual(blank['numeric']['release_ms']['n'], 3)
    self.assertEqual(blank['numeric']['release_ms']['median'], 18.0)

  def test_pair_lists_tagged_lines_side_by_side(self):
    columns = self.latency_columns
    self.write_bundle('off', columns, self.latency_rows([100, 100]),
                      _START_PROC)
    self.write_bundle(
        'on', columns, self.latency_rows([100, 100]), _START_PROC + _threadtime(
            '10:00:01.000', 900, 950, 'm: ReuseVideoCodec: reused codec=x'))
    cells = [{
        'name': arm,
        'pair': 'p',
        'arm': arm,
        'iterations': 2
    } for arm in ('off', 'on')]
    summary = summarize.build_summary(self.write_matrix(cells), self.temp.name)
    self.assertEqual(summary['pairs'][0]['tagged'], [{
        'line': 'reuse_video_codec',
        'tag': 'reused',
        'off': 0,
        'on': 1
    }])
    self.assertIn('| `reuse_video_codec` | `reused` | 0 | 1 |',
                  summarize.render_markdown(summary))


class DisplayTest(GenericCsvTestCase):

  def test_single_bundle_reports_the_bundle_as_bundles_dir(self):
    bundle = self.write_bundle('single', self.latency_columns,
                               self.latency_rows([100, 100]))
    summary = summarize.build_summary(None, bundle)
    self.assertEqual(summary['bundles_dir'], bundle)
    self.assertIn(f'**Bundles directory:** `{bundle}`',
                  summarize.render_markdown(summary))


class SteadyRateTest(GenericCsvTestCase):

  columns = ('iteration', 'status', 'playback_wall_ms', 'playback_media_ms',
             'playback_steady_media_ms', 'playback_steady_wall_ms',
             'playback_steady_spans')

  def _row(self, iteration, steady_media, steady_wall, spans=2):
    return {
        'iteration': iteration,
        'status': 'ok',
        'playback_wall_ms': 20000,
        'playback_media_ms': 19300,
        'playback_steady_media_ms': steady_media,
        'playback_steady_wall_ms': steady_wall,
        'playback_steady_spans': spans,
    }

  def test_rate_is_taken_over_the_steady_spans(self):
    rows = [self._row(i, 15360.0, 16000.0) for i in range(5)]
    # A row in which no span was long enough has no rate, and is counted.
    rows.append(self._row(5, 0.0, 0.0, spans=0))
    bundle = self.write_bundle('play', self.columns, rows)
    metrics = summarize.compute_resource_metrics(self.load_rows(bundle))
    self.assertEqual(metrics['playback_steady_rate']['n'], 5)
    self.assertAlmostEqual(metrics['playback_steady_rate']['median'], 0.96)
    self.assertAlmostEqual(metrics['playback_steady_rate_overall'], 0.96)
    self.assertEqual(metrics['playback_steady_wall_ms_total'], 80000.0)
    self.assertEqual(metrics['playback_steady_spans_total'], 10)
    self.assertEqual(metrics['playback_rows_without_steady_span'], 1)
    # The whole-phase quotient is still there, and still not a rate.
    self.assertAlmostEqual(metrics['playback_media_rate']['median'], 0.965)
    summary = summarize.build_summary(None, bundle)
    values = summarize.headline_values(summary['cells'][0]['bundle'])
    self.assertAlmostEqual(values['playback_steady_rate'], 0.96)
    markdown = summarize.render_markdown(summary)
    self.assertIn('### Playback Clock Rate (steady spans)', markdown)
    self.assertIn(
        '| `play` | 0.9600 (5) | 0.9600 .. 0.9600 | ends | N/A | 0.9600 | 10 |'
        ' 80.0 | 1 | 0.965 |', markdown)

  def test_fitted_rate_and_distance_from_the_line(self):
    columns = self.columns + ('playback_steady_rate',
                              'playback_steady_max_residual_ms')
    rows = []
    for iteration, (rate, residual) in enumerate(
        ((0.9990, 4.0), (1.0000, 5.0), (1.0010, 6.0), (0.9620, 110.0), (1.0005,
                                                                        3.0))):
      # The span ends say 0.96 in every row; the fit is what counts.
      row = self._row(iteration, 15360.0, 16000.0)
      row['playback_steady_rate'] = rate
      row['playback_steady_max_residual_ms'] = residual
      rows.append(row)
    bundle = self.write_bundle('fit', columns, rows)
    metrics = summarize.compute_resource_metrics(self.load_rows(bundle))
    self.assertEqual(metrics['playback_steady_rate_basis'], 'fit')
    self.assertAlmostEqual(metrics['playback_steady_rate']['median'], 1.0)
    self.assertAlmostEqual(metrics['playback_steady_rate']['min'], 0.962)
    self.assertEqual(metrics['playback_steady_max_residual_ms']['max'], 110.0)
    self.assertEqual(metrics['playback_steady_max_residual_ms']['median'], 5.0)
    # One slow row far off its line is a stall, not a slow clock, and the
    # table shows both numbers.
    self.assertIn(
        '| `fit` | 1.0000 (5) | 0.9620 .. 1.0010 | fit | 5.0 / 110.0 |',
        summarize.render_markdown(summarize.build_summary(None, bundle)))

  def test_bundle_from_before_the_columns_has_no_rate(self):
    old_columns = self.columns[:4]
    bundle = self.write_bundle('old', old_columns,
                               [self._row(i, 1, 1) for i in range(6)])
    metrics = summarize.compute_resource_metrics(self.load_rows(bundle))
    self.assertEqual(metrics['playback_steady_rate']['n'], 0)
    self.assertIsNone(metrics['playback_steady_rate_overall'])
    self.assertIsNone(metrics['playback_steady_spans_total'])
    self.assertIsNone(metrics['playback_rows_without_steady_span'])
    self.assertNotIn(
        'Playback Clock Rate',
        summarize.render_markdown(summarize.build_summary(None, bundle)))


class CaptureTablesTest(GenericCsvTestCase):

  def _logcat(self):
    star = '900   901 I starboard: [{}/901:0301/1.0(UTC):INFO:{}] {}\n'
    lines = [
        '03-01 10:00:00.000   ' +
        star.format('Thread-2', 'player_endurance_test.cc(871)',
                    'Endurance iteration 0 (clip.dmp): ok')
    ]
    for xrun in (0, 3):
      lines.append('03-01 10:00:01.000   ' + star.format(
          'aaudio_worker', 'aaudio_audio_sink.cc(631)',
          'AaudioAudioSink (Pull Mode) created: channels=2, rate=44100, '
          'burst=882, open_ms=30, start_ms=1'))
      lines.append('03-01 10:00:01.000   900   901 D AudioStreamTrack: '
                   'open(), request notificationFrames = -8, frameCount = 0\n')
      lines.append(
          '03-01 10:00:02.000   ' +
          star.format('aaudio_worker', 'aaudio_audio_sink.cc(663)',
                      f'AAudio stream closed in 20 ms, xrun_count={xrun}'))
    return ''.join(lines)

  def test_audio_sink_is_read_from_the_logcat_of_any_bundle(self):
    # No manifest key: a bundle from before the runner recorded the facts.
    bundle = self.write_bundle(
        'ndk',
        self.latency_columns,
        self.latency_rows([100, 100]),
        logcat=self._logcat())
    summary = summarize.build_summary(None, bundle)
    facts = summary['cells'][0]['bundle']['audio_sink']
    self.assertEqual(facts['sink'], 'aaudio_pull')
    self.assertEqual(facts['aaudio']['streams_with_xruns'], 1)
    self.assertEqual(facts['mmap']['path'], 'legacy')
    markdown = summarize.render_markdown(summary)
    self.assertIn('### Audio Sink (from `logcat.txt`)', markdown)
    self.assertIn(
        '| `ndk` | aaudio_pull | 0 | 2 / 0 | 882 x2 | - | 2 / 1 |'
        ' 1.5 / 3 / 3 | 0 | 0 | legacy | 0 | - | 2 | 0 |', markdown)
    self.assertNotIn('### Logcat Capture and Device State', markdown)

  def test_audiotrack_bundle_shows_no_xrun_numbers(self):
    logcat = ('03-01 10:00:00.000   900   901 I starboard: [player_worker/'
              '901:0301/1.0(UTC):INFO:audio_track_audio_sink_type.cc(231)] '
              'Creating audio sink starts at 0, options={}\n')
    bundle = self.write_bundle(
        'at',
        self.latency_columns,
        self.latency_rows([100, 100]),
        logcat=logcat)
    markdown = summarize.render_markdown(summarize.build_summary(None, bundle))
    self.assertIn(
        '| `at` | audiotrack | 1 | 0 / 0 | - | - | - | - | 0 | 0 |'
        ' no_aaudio_stream |', markdown)

  def test_logcat_capture_and_device_state_come_from_the_manifest(self):
    bundle = self.write_bundle('cell', self.latency_columns,
                               self.latency_rows([100, 100]))
    manifest_path = os.path.join(bundle, 'manifest.json')
    with open(manifest_path, encoding='utf-8') as f:
      manifest = json.load(f)
    manifest['logcat'] = {
        'mode': 'dump',
        'buffers_at_start': {
            'main': {
                'size_bytes': 16777216,
                'consumed_bytes': 0
            }
        },
        'lines': 1234,
        'head_lost': True,
        'tail_lost': False,
        'complete': False,
    }
    manifest['device_state'] = {
        'boot_id':
            '72fb93f1-f1cd-4c84-964c-793e7c1ae0b0',
        'wakefulness':
            'Awake',
        'resumed_activity':
            'ActivityRecord{12a u0 com.example.tv/.MainActivity t17}',
        'hdmi_sink': {
            'readable': True,
            'display': 'HDMI',
            'line': 'null',
            'name': None,
            'state': 'ON'
        },
    }
    with open(manifest_path, 'w', encoding='utf-8') as f:
      json.dump(manifest, f)
    summary = summarize.build_summary(None, bundle)
    self.assertEqual(summary['cells'][0]['bundle']['logcat_capture']['mode'],
                     'dump')
    self.assertIn(
        '| `cell` | dump | 16.0 | **no** (head lost) | 1234 | 72fb93f1 |'
        ' Awake | `com.example.tv/.MainActivity` | null (ON) |',
        summarize.render_markdown(summary))


class ScreeningTest(GenericCsvTestCase):

  def _cells(self, arms, **workload):
    return [{
        'name': f'churn.{arm}',
        'iterations': workload.get('iterations', 41),
        'experimental_features': features,
        'screen_group': 'churn',
        'screen_arm': arm,
        'screen_baseline': index == 0,
    } for index, (arm, features) in enumerate(arms)]

  def _bundle(self, name, create_ms):
    return self.write_bundle(name, self.latency_columns,
                             self.latency_rows(create_ms))

  def _summary(self, arms, values):
    cells = self._cells(arms, iterations=len(values[0]))
    for cell, create_ms in zip(cells, values):
      self._bundle(cell['name'], create_ms)
    return summarize.build_summary(self.write_matrix(cells), self.temp.name)

  def _comparison(self, summary, arm, key='create_to_presenting_ms'):
    group = summary['screens'][0]
    metric = next(m for m in group['metrics'] if m['key'] == key)
    return metric, next(c for c in metric['arms'] if c['arm'] == arm)

  def test_spread_stats(self):
    stats = summarize.spread_stats([10, 20, 30, 40, 50, 60, 70, 80])
    self.assertEqual(stats['n'], 8)
    self.assertEqual(stats['median'], 45)
    self.assertEqual(stats['p25'], 27.5)
    self.assertEqual(stats['p75'], 62.5)
    self.assertEqual(stats['iqr'], 35)
    # Second half 50..80 against first half 10..40.
    self.assertEqual(stats['half_split_diff'], 40)
    self.assertAlmostEqual(
        stats['median_se'], 1.2533 / 1.349 * 35 / math.sqrt(8), places=5)
    one = summarize.spread_stats([7])
    self.assertEqual((one['median'], one['iqr'], one['median_se']),
                     (7, None, None))
    self.assertIsNone(summarize.spread_stats([])['median'])
    self.assertIsNone(summarize.spread_stats([1, 2, 3])['half_split_diff'])

  def test_clear_difference_is_a_candidate_and_small_one_is_noise(self):
    # Row 0 is cold and left out; 20 steady rows alternate +-2 around the
    # level, so the IQR is 4 and the half-split difference 0.
    def level(value):
      return [999] + [value - 2, value + 2] * 10

    summary = self._summary(
        [('base', ''), ('fast', 'Media.A=1'), ('same', 'Media.B=1')],
        [level(200), level(180), level(201)])
    metric, fast = self._comparison(summary, 'fast')
    self.assertEqual(metric['baseline']['n'], 20)
    self.assertEqual(metric['baseline']['median'], 200)
    self.assertEqual(metric['baseline']['iqr'], 4)
    self.assertEqual(metric['baseline']['half_split_diff'], 0)
    self.assertEqual(fast['delta'], -20)
    self.assertEqual(fast['verdict'], 'candidate')
    # 2 * sqrt(2) * (1.2533 / 1.349) * 4 / sqrt(20)
    self.assertAlmostEqual(fast['threshold'], 2.350, places=3)
    _, same = self._comparison(summary, 'same')
    self.assertEqual(same['delta'], 1)
    self.assertEqual(same['verdict'], 'within_noise')
    markdown = summarize.render_markdown(summary)
    self.assertIn('Screening: Arms Against the Baseline, One Pass', markdown)
    self.assertIn(
        '| `create_to_presenting_ms` | 200.0 ms (n=20; 4.0; +0.0) |'
        ' -20.0 [2.4] **candidate** | +1.0 [2.4] within noise |', markdown)
    self.assertIn('| `fast` | `churn.fast` | Media.A=1 | complete | 20 | 0 |',
                  markdown)
    self.assertIn('No control arm in this group', markdown)

  def test_too_few_rows_are_not_called(self):
    # Five rows of which four are steady: one short of SMALL_N.
    summary = self._summary(
        [('base', ''), ('x', 'Media.A=1')],
        [[999, 200, 200, 200, 200], [999, 100, 100, 100, 100]])
    _, comparison = self._comparison(summary, 'x')
    self.assertEqual(comparison['verdict'], 'too_few_rows')
    self.assertIsNone(comparison['threshold'])
    markdown = summarize.render_markdown(summary)
    self.assertIn('| not called (n=4 vs 4, need 5) |', markdown)
    self.assertNotIn('-100.0', markdown)

  def test_cells_without_scatter_are_not_called(self):
    # A quantized metric: every row of a cell repeats one value, so the
    # threshold would be 0 and any difference a candidate.
    summary = self._summary(
        [('base', ''), ('x', 'Media.A=1'), ('same', 'Media.B=1')],
        [[9] + [3.0] * 19, [9] + [3.1] * 19, [9] + [3.0] * 19])
    _, comparison = self._comparison(summary, 'x')
    self.assertEqual(comparison['threshold'], 0)
    self.assertEqual(comparison['verdict'], 'no_spread')
    _, same = self._comparison(summary, 'same')
    self.assertEqual(same['verdict'], 'within_noise')
    markdown = summarize.render_markdown(summary)
    self.assertIn('| not called (no scatter in either cell) |', markdown)
    # No row calls a candidate; the word is in the section's explanation.
    self.assertNotIn('] **candidate**', markdown)

  def test_drift_inside_the_baseline_widens_the_threshold(self):
    # The baseline steps from 200 to 230 half-way: a 20 ms faster arm is
    # inside what the baseline does by itself.
    summary = self._summary(
        [('base', ''), ('x', 'Media.A=1')],
        [[999] + [200] * 10 + [230] * 10, [999] + [195] * 20])
    metric, comparison = self._comparison(summary, 'x')
    self.assertEqual(metric['baseline']['half_split_diff'], 30)
    self.assertEqual(comparison['delta'], -20)
    self.assertGreaterEqual(comparison['threshold'], 60)
    self.assertEqual(comparison['verdict'], 'within_noise')

  def test_control_arm_sets_the_noise_for_the_others(self):

    def level(value):
      return [999] + [value - 1, value + 1] * 10

    arms = [('base', ''), ('base2', ''), ('x', 'Media.A=1')]
    # The control differs from the baseline by 15 with nothing changed, so a
    # 20 ms difference of another arm (below 2 x 15) is not called.
    summary = self._summary(arms, [level(200), level(215), level(180)])
    group = summary['screens'][0]
    self.assertEqual([arm['control'] for arm in group['arms']],
                     [False, True, False])
    metric, comparison = self._comparison(summary, 'x')
    self.assertEqual(metric['control_delta'], 15)
    self.assertEqual(comparison['threshold'], 30)
    self.assertEqual(comparison['verdict'], 'within_noise')
    # The control itself is judged without its own delta.
    _, control = self._comparison(summary, 'base2')
    self.assertEqual(control['verdict'], 'candidate')
    markdown = summarize.render_markdown(summary)
    self.assertIn('| `base2` (control) |', markdown)
    self.assertNotIn('No control arm in this group', markdown)

  def test_incomplete_arm_and_missing_baseline(self):
    cells = self._cells([('base', ''), ('x', 'Media.A=1')], iterations=21)
    self._bundle('churn.base', [999] + [200] * 20)
    # No bundle for the arm.
    summary = summarize.build_summary(self.write_matrix(cells), self.temp.name)
    _, comparison = self._comparison(summary, 'x')
    self.assertEqual(comparison['verdict'], 'no_data')
    self.assertIn('| no data |', summarize.render_markdown(summary))

  def test_metrics_without_values_are_left_out(self):
    summary = self._summary([('base', ''), ('x', 'Media.A=1')],
                            [[999] + [200] * 20, [999] + [200] * 20])
    keys = [m['key'] for m in summary['screens'][0]['metrics']]
    self.assertEqual(keys, ['create_to_presenting_ms', 'destroy_ms'])

  def test_matrix_validation_of_screen_groups(self):
    cells = self._cells([('base', ''), ('x', 'Media.A=1')])
    summarize.validate_matrix(cells)
    no_baseline = [dict(cell, screen_baseline=False) for cell in cells]
    with self.assertRaisesRegex(ValueError, 'exactly one'):
      summarize.validate_matrix(no_baseline)
    alone = [dict(cells[0])]
    with self.assertRaisesRegex(ValueError, 'at least two'):
      summarize.validate_matrix(alone)
    half = [dict(cells[0]), {'name': 'b', 'screen_group': 'churn'}]
    with self.assertRaisesRegex(ValueError, 'together'):
      summarize.validate_matrix(half)
    with self.assertRaisesRegex(ValueError, 'logcat_mode'):
      summarize.validate_matrix([{'name': 'a', 'logcat_mode': 'tee'}])
    summarize.validate_matrix([{'name': 'a', 'logcat_mode': 'dump'}])

  def test_arm_that_is_a_harness_option_is_shown_and_is_no_control(self):
    cells = self._cells([('base', ''), ('capped', '')], iterations=21)
    cells[1]['max_video_resolution'] = '1920x1920'
    for cell, val in zip(cells,
                         ([999] + [198, 202] * 10, [999] + [158, 162] * 10)):
      self._bundle(cell['name'], val)
    summary = summarize.build_summary(self.write_matrix(cells), self.temp.name)
    arm = summary['screens'][0]['arms'][1]
    # Same features as the baseline, but max_video_resolution is arm C's
    # treatment (not a workload mismatch), so a verdict IS called.
    self.assertFalse(arm['control'])
    self.assertFalse(arm['workload_differs'])
    self.assertEqual(arm['options'], 'max_video_resolution=1920x1920')
    _, comp = self._comparison(summary, 'capped')
    self.assertEqual(comp['verdict'], 'candidate')
    self.assertIn(
        '| `capped` | `churn.capped` | none; max_video_resolution=1920x1920 |',
        summarize.render_markdown(summary))

  def test_arm_with_different_workload_gets_workload_differs_verdict(self):
    cells = self._cells([('base', ''), ('ndk_gap300', 'Media.NdkAudioMode=1'),
                         ('slow_feed', 'Media.AsyncAudioCodecCreation=1')],
                        iterations=21)
    cells[1]['gap_ms'] = 300
    cells[2]['feed_first_write_delay_ms'] = 150
    for cell, val in zip(cells,
                         ([999] + [198, 202] * 10, [999] + [148, 152] * 10,
                          [999] + [348, 352] * 10)):
      self._bundle(cell['name'], val)
    summary = summarize.build_summary(self.write_matrix(cells), self.temp.name)
    group = summary['screens'][0]
    self.assertTrue(group['arms'][1]['workload_differs'])
    self.assertEqual(group['arms'][1]['workload_options'], 'gap_ms=300')
    self.assertTrue(group['arms'][2]['workload_differs'])
    self.assertEqual(group['arms'][2]['workload_options'],
                     'feed_first_write_delay_ms=150')
    _, comp_gap = self._comparison(summary, 'ndk_gap300')
    self.assertEqual(comp_gap['verdict'], 'workload_differs')
    self.assertEqual(comp_gap['delta'], -50)
    _, comp_feed = self._comparison(summary, 'slow_feed')
    self.assertEqual(comp_feed['verdict'], 'workload_differs')
    markdown = summarize.render_markdown(summary)
    self.assertIn('| `ndk_gap300` (workload differs) |', markdown)
    self.assertIn(
        'Workload differs from baseline (no verdict called): '
        '`ndk_gap300` (gap_ms=300), '
        '`slow_feed` (feed_first_write_delay_ms=150).', markdown)
    self.assertIn('-50.0 not called (workload differs)', markdown)
    self.assertNotIn('] **candidate**', markdown)

  def test_matrix_without_screen_groups_has_no_section(self):
    bundle = self._bundle('plain', [100] * 8)
    summary = summarize.build_summary(None, bundle)
    self.assertEqual(summary['screens'], [])
    self.assertNotIn('Screening', summarize.render_markdown(summary))


class StartupPhaseSummaryTest(GenericCsvTestCase):

  def _logcat(self, create_ms):
    """Players whose video codec creation takes 79 ms, starting at 54 ms."""
    lines = []
    for iteration, _ in enumerate(create_ms):
      base = iteration * 2000

      def line(offset, tag, message, base=base):
        total = 10 * 3600 * 1000 + base + offset
        seconds, millis = divmod(total, 1000)
        return (f'03-01 {seconds // 3600:02d}:{seconds % 3600 // 60:02d}:'
                f'{seconds % 60:02d}.{millis:03d}   900   901 I {tag}: '
                f'{message}\n')

      def star(offset, message, line=line):
        return line(
            offset, 'starboard',
            f'[player_worker/901:0301/1.0(UTC):INFO:x.cc(1)] {message}')

      timeout = iteration % 2 == 1
      lines += [
          star(0, 'SbPlayerCreate() called with x'),
          line(54, 'starboard_media', 'Creating "c2.mtk.av1.decoder" decoder.'),
          star(133, 'CreateVideoMediaCodec: x'),
          star(150, 'Audio prerolled.'),
          star(
              200, 'Video preroll timeout: elapsed_since_seek(msec)=250, '
              'elapsed_since_first_input(msec)=100, input_buffers_sent=240, '
              'decoded_frames=1'
              if timeout else 'Video preroll complete: elapsed(msec)=100, '
              'elapsed_since_seek(msec)=190, input_buffers_sent=240, '
              'decoded_frames=8'),
          star(201, 'Video prerolled.'),
          star(
              400, 'Video codec teardown: inputs_written=240, '
              f'decoded_frames_since_flush={1 if timeout else 30}'),
          line(
              500, 'starboard', '[Thread-2/901:0301/1.0(UTC):INFO:'
              f'player_endurance_test.cc(871)] Endurance iteration {iteration} '
              '(clip.dmp): ok'),
      ]
    return ''.join(lines)

  def test_phases_are_summarized_and_join_the_rows(self):
    create_ms = [300] + [200] * 6
    bundle = self.write_bundle(
        'cell',
        self.latency_columns,
        self.latency_rows(create_ms),
        logcat=self._logcat(create_ms))
    summary = summarize.build_summary(None, bundle)
    cell = summary['cells'][0]['bundle']
    phases = cell['startup_phases']
    self.assertEqual(phases['players_used'], 6)
    self.assertEqual(phases['durations']['video_codec_create_ms']['median'],
                     79.0)
    self.assertEqual(phases['preroll']['timeout'], 3)
    self.assertEqual(phases['preroll']['decoded_frames']['exactly_1'], 3)
    self.assertEqual(phases['preroll']['last'], {
        'audio': 0,
        'video': 6,
        'slack_ms_median': 51.0
    })
    self.assertEqual(phases['teardown']['decoded_frames_le_1'], 3)
    # The phases of each row's player are screen metrics like the columns.
    stats = cell['screen_stats']
    self.assertEqual(stats['video_codec_create_ms']['n'], 6)
    self.assertEqual(stats['video_codec_create_ms']['median'], 79)
    self.assertEqual(stats['create_to_video_codec_start_ms']['median'], 54)
    self.assertEqual(stats['audio_codec_create_ms']['n'], 0)
    markdown = summarize.render_markdown(summary)
    self.assertIn('### Startup Phases (from `logcat.txt`)', markdown)
    self.assertIn(
        '| `cell` | 6 | 54 | 79 | 68 | 150 | 201 | 3 / 6 | 1 x3 |'
        ' 201 / 201 | 4.5 (3 / 6) | 0 / 6 (51) | 3 / 6 |', markdown)

  def test_failed_rows_are_left_out_of_the_phases(self):
    create_ms = [300] + [200] * 6
    rows = self.latency_rows(create_ms)
    rows[2]['status'] = 'presenting_failed'
    bundle = self.write_bundle(
        'cell', self.latency_columns, rows, logcat=self._logcat(create_ms))
    cell = summarize.build_summary(None, bundle)['cells'][0]['bundle']
    self.assertEqual(cell['startup_phases']['players_used'], 5)
    self.assertEqual(cell['screen_stats']['video_codec_create_ms']['n'], 5)

  def test_bundle_without_player_lines_has_no_phase_table(self):
    bundle = self.write_bundle('cell', self.latency_columns,
                               self.latency_rows([100] * 6))
    summary = summarize.build_summary(None, bundle)
    self.assertIsNone(summary['cells'][0]['bundle']['startup_phases'])
    self.assertNotIn('Startup Phases', summarize.render_markdown(summary))

  def test_startup_phases_exception_is_caught_and_recorded_in_summary(self):
    bundle = self.write_bundle(
        'bad_log',
        self.latency_columns,
        self.latency_rows([300] + [200] * 6),
        logcat='03-01 10:00:00.000   900   901 I starboard: x\n')
    with mock.patch.object(
        summarize.endurance_startup_phases,
        'extract_from_file',
        side_effect=RuntimeError('unexpected log format')):
      summary = summarize.build_summary(None, bundle)
    phases = summary['cells'][0]['bundle']['startup_phases']
    self.assertFalse(phases['available'])
    self.assertEqual(phases['error'], 'RuntimeError: unexpected log format')
    markdown = summarize.render_markdown(summary)
    self.assertIn(
        '> Startup phase extraction failed for `bad_log`: '
        'RuntimeError: unexpected log format', markdown)

  def test_preroll_timeout_path_counts_are_shown_in_summary(self):
    create_ms = [300] + [200] * 6
    raw_log = self._logcat(create_ms).replace(
        'decoded_frames=1', 'decoded_frames=2, path=event',
        2).replace('decoded_frames=1', 'decoded_frames=1, path=timer', 1)
    bundle = self.write_bundle(
        'pick_p',
        self.latency_columns,
        self.latency_rows(create_ms),
        logcat=raw_log)
    summary = summarize.build_summary(None, bundle)
    preroll = summary['cells'][0]['bundle']['startup_phases']['preroll']
    self.assertEqual(preroll['paths'], {'event': 2, 'timer': 1})
    markdown = summarize.render_markdown(summary)
    self.assertIn('3 / 6 (event=2, timer=1)', markdown)

  def test_early_dropped_frames(self):
    columns = ('iteration', 'status', 'playback_wall_ms',
               'playback_early_dropped_video_frames')
    rows = [{
        'iteration': index,
        'status': 'ok',
        'playback_wall_ms': 2000,
        'playback_early_dropped_video_frames': dropped
    } for index, dropped in enumerate((0, 3, 0, 1))]
    bundle = self.write_bundle('start', columns, rows)
    metrics = summarize.compute_resource_metrics(self.load_rows(bundle))
    self.assertEqual(metrics['early_dropped_video_frames_total'], 4)
    self.assertEqual(metrics['rows_with_early_drops'], 2)
    self.assertEqual(metrics['early_drop_row_count'], 4)
    old = self.write_bundle('old', columns[:3], rows)
    self.assertIsNone(
        summarize.compute_resource_metrics(
            self.load_rows(old))['early_dropped_video_frames_total'])

  def test_audio_backpressure_table_rendered_when_present(self):
    create_ms = [300] + [200] * 5
    logcat = self._logcat(create_ms).replace(
        'Audio prerolled.', 'CreateAudioMediaCodec: aac\n'
        '03-01 10:00:00.160   476   999 W SimpleC2Component: '
        'unknown frame index: 1440\n'
        '03-01 10:00:00.170   900   901 I starboard: '
        '[player_worker/901:0301/1.0(UTC):INFO:x.cc(1)] '
        'Audio decoder summary: reason=destroy, decode_calls=6, '
        'inputs_written=1536, outputs_read=96, peak_pending_work=1440, '
        'consumed_deferred=5\n'
        '03-01 10:00:00.171   900   901 I starboard: '
        '[player_worker/901:0301/1.0(UTC):INFO:x.cc(1)] '
        'Audio renderer summary: reason=destroy, write_calls=6, '
        'samples_written=1536, pre_first_output_samples=1280, '
        'frames_decoded=98304\n'
        '03-01 10:00:00.180   900   901 I starboard: '
        '[player_worker/901:0301/1.0(UTC):INFO:x.cc(1)] Audio prerolled.')
    bundle = self.write_bundle(
        'flood',
        self.latency_columns,
        self.latency_rows(create_ms),
        logcat=logcat)
    summary = summarize.build_summary(None, bundle)
    bp = summary['cells'][0]['bundle']['startup_phases']['audio_backpressure']
    self.assertEqual(bp['decoder_summary_players'], 5)
    self.assertEqual(bp['audio_inputs_written_median'], 1536.0)
    self.assertEqual(bp['audio_peak_pending_work_max'], 1440)
    self.assertEqual(bp['audio_pre_first_output_samples_max'], 1280)
    self.assertEqual(bp['audio_decoder_creates_per_player_median'], 1.0)
    self.assertEqual(bp['c2_unknown_frame_index_max'], 1440)
    self.assertEqual(bp['c2_unknown_frame_index_count'], 5)
    self.assertEqual(bp['cell_c2_unknown_frame_index_count'], 6)
    markdown = summarize.render_markdown(summary)
    self.assertIn('### Audio Queue and Backpressure (from `logcat.txt`)',
                  markdown)
    self.assertIn('1536.0 / 1536', markdown)
    self.assertIn('5 / 6 (max 1440)', markdown)


class SeekPhaseCpuTest(GenericCsvTestCase):
  """Tests H3 seek_wall_ms, seek_cpu_ms, and seek_cpu_load handling."""

  columns = (
      'iteration',
      'status',
      'create_ms',
      'create_to_presenting_ms',
      'seeks_completed',
      'seek_median_ms',
      'seek_max_ms',
      'destroy_ms',
      'seek_wall_ms',
      'seek_cpu_ms',
  )

  def test_seek_cpu_and_wall_summarized_over_steady_ok_rows(self):
    rows = [
        # Cold row 0: high seek CPU (0.90 cores), must NOT enter steady stats.
        {
            'iteration': 0,
            'status': 'ok',
            'create_ms': 10,
            'create_to_presenting_ms': 250,
            'seeks_completed': 5,
            'seek_median_ms': 90,
            'seek_max_ms': 120,
            'destroy_ms': 80,
            'seek_wall_ms': 500.0,
            'seek_cpu_ms': 450.0,
        },
        # Failed row 1: must NOT enter steady stats.
        {
            'iteration': 1,
            'status': 'seek_failed',
            'create_ms': 10,
            'create_to_presenting_ms': 200,
            'seeks_completed': 2,
            'seek_median_ms': 90,
            'seek_max_ms': 95,
            'destroy_ms': 80,
            'seek_wall_ms': 200.0,
            'seek_cpu_ms': 190.0,
        },
    ]
    for idx in range(2, 7):
      rows.append({
          'iteration': idx,
          'status': 'ok',
          'create_ms': 10,
          'create_to_presenting_ms': 200,
          'seeks_completed': 5,
          'seek_median_ms': 80,
          'seek_max_ms': 100,
          'destroy_ms': 70,
          'seek_wall_ms': 400.0,
          'seek_cpu_ms': 100.0,
      })
    bundle = self.write_bundle('seek5', self.columns, rows)
    summary = summarize.build_summary(None, bundle)
    cell = summary['cells'][0]['bundle']
    res = cell['resource_metrics']
    self.assertEqual(res['steady_seek_row_count'], 5)
    self.assertEqual(res['seek_wall_ms']['median'], 400.0)
    self.assertEqual(res['seek_cpu_ms']['median'], 100.0)
    self.assertAlmostEqual(res['seek_cpu_load']['median'], 0.25, places=6)
    self.assertAlmostEqual(
        cell['steady_only']['seek_cpu_load']['median'], 0.25, places=6)
    self.assertAlmostEqual(
        summarize.headline_values(cell)['seek_cpu_load'], 0.25, places=6)
    markdown = summarize.render_markdown(summary)
    self.assertIn('### Seek Metrics (`seeks > 0`)', markdown)
    self.assertIn('0.250 / 0.250 / 0.250 (n=5)', markdown)

  def test_zero_seek_wall_and_legacy_csv_without_seek_cpu_columns(self):
    # New binary with seeks=0 writes 0.000,0.000 -> seek_cpu_load has n=0.
    zero_rows = [{
        'iteration': idx,
        'status': 'ok',
        'create_ms': 10,
        'create_to_presenting_ms': 180,
        'seeks_completed': 0,
        'seek_median_ms': '',
        'seek_max_ms': '',
        'destroy_ms': 60,
        'seek_wall_ms': '0.000',
        'seek_cpu_ms': '0.000',
    } for idx in range(4)]
    zero_bundle = self.write_bundle('no_seeks', self.columns, zero_rows)
    zero_res = summarize.compute_resource_metrics(self.load_rows(zero_bundle))
    self.assertEqual(zero_res['seek_cpu_load']['n'], 0)
    self.assertIsNone(zero_res['seek_cpu_load']['median'])

    # Older CSV without seek_wall_ms / seek_cpu_ms columns still summarizes
    # seeks > 0 cleanly with N/A for the new columns.
    legacy_cols = self.columns[:-2]
    legacy_rows = [{
        'iteration': idx,
        'status': 'ok',
        'create_ms': 10,
        'create_to_presenting_ms': 180,
        'seeks_completed': 5,
        'seek_median_ms': 85,
        'seek_max_ms': 110,
        'destroy_ms': 60,
    } for idx in range(6)]
    legacy_bundle = self.write_bundle('legacy_seek', legacy_cols, legacy_rows)
    summary = summarize.build_summary(None, legacy_bundle)
    cell = summary['cells'][0]['bundle']
    self.assertEqual(cell['resource_metrics']['seek_cpu_load']['n'], 0)
    markdown = summarize.render_markdown(summary)
    self.assertIn('### Seek Metrics (`seeks > 0`)', markdown)
    self.assertIn('| N/A | N/A | N/A |', markdown)


class SteadyOnlyAndActiveSpanTest(SummarizeTestCase):
  """Tests H5 steady-only (`iter >= 1` & `ok`) metrics, p90, and swcodec."""

  def test_p90_nearest_vs_interp(self):
    # 10 values: sorted [10, 20, ..., 90, 200].
    # Nearest-rank p90: ceil(0.9 * 10) - 1 = index 8 -> 90.0.
    # Linear-interp p90: pos = 0.9 * 9 = 8.1 -> 90 + 0.1 * (200 - 90) = 101.0.
    vals = [10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0, 80.0, 90.0, 200.0]
    stats = summarize.summarize_values(vals, digits=3)
    self.assertEqual(stats['p90_nearest'], 90.0)
    self.assertEqual(stats['p90_interp'], 101.0)

  def test_steady_only_excludes_cold_row0_and_failed_rows_and_brackets_daemons(
      self):
    header = (
        'iteration,start_epoch_ms,create_ms,create_to_presenting_ms,'
        'seeks_completed,destroy_ms,status,startup_wall_ms,startup_cpu_ms,'
        'playback_wall_ms,playback_cpu_ms,rss_kb,rss_peak_kb,end_epoch_ms,'
        'seek_wall_ms,seek_cpu_ms\n')

    # Device epoch = uptime + _OFFSET (1_000_000.0).
    # Iter 0: [100.0s, 103.0s], cold huge CPU (1.50 cores) & RSS peak (250000).
    # Iter 1..5: steady ok rows from 103.0s to 118.0s (playback CPU = 0.30,
    #            startup CPU = 0.50, RSS = 140000, RSS peak = 150000..154000).
    # Iter 6: failed row [118.0s, 120.0s], huge RSS peak (300000), excluded!
    def e_ms(uptime_s):
      return int((uptime_s + _OFFSET) * 1000)

    csv_lines = [
        f'0,{e_ms(100.0)},20,400,0,120,ok,400,360,2000,3000,190000,250000,'
        f'{e_ms(103.0)},0.000,0.000\n'
    ]
    for idx in range(1, 6):
      t0 = 103.0 + (idx - 1) * 3.0
      t1 = t0 + 3.0
      csv_lines.append(
          f'{idx},{e_ms(t0)},10,{200 + idx * 10},0,80,ok,200,100,2000,600,'
          f'140000,{150000 + idx * 1000},{e_ms(t1)},0.000,0.000\n')
    csv_lines.append(
        f'6,{e_ms(118.0)},10,999,0,80,playback_error,200,180,2000,1900,'
        f'220000,300000,{e_ms(120.0)},0.000,0.000\n')

    # Out-of-process samples:
    # u=97.0s (before iter 0 start 100.0s): swcodec=1000ms, media.codec=500ms
    # u=103.0s (at iter 1 steady start):    swcodec=2500ms, media.codec=800ms
    # u=110.0s (mid steady):                swcodec=6000ms, media.codec=1500ms
    # u=120.0s (at last_end_epoch_ms):      swcodec=11000ms, media.codec=2500ms
    # u=125.0s (idle post-run stop sample): swcodec=11000ms, media.codec=2500ms
    uptimes = (97.0, 103.0, 110.0, 120.0, 125.0)
    sys_rows = ''.join(_sys_row(u) for u in uptimes)
    proc_rows = ''
    for u, sw_cpu, mc_cpu in ((97.0, 1000.0, 500.0), (103.0, 2500.0, 800.0),
                              (110.0, 6000.0, 1500.0), (120.0, 11000.0, 2500.0),
                              (125.0, 11000.0, 2500.0)):
      proc_rows += (
          f'0,{u + _OFFSET},{u},601,codec,media.swcodec,1,1,{sw_cpu},45000,'
          '10.0\n')
      proc_rows += (
          f'0,{u + _OFFSET},{u},602,codec,media.codec,1,1,{mc_cpu},60000,'
          '10.0\n')

    bundle = os.path.join(self.temp.name, 'h5_cell')
    os.makedirs(bundle)
    with open(os.path.join(bundle, 'results.csv'), 'w', encoding='utf-8') as f:
      f.write(header + ''.join(csv_lines))
    with open(
        os.path.join(bundle, 'sys_samples.csv'), 'w', encoding='utf-8') as f:
      f.write(_SYS_HEADER + sys_rows)
    with open(
        os.path.join(bundle, 'proc_samples.csv'), 'w', encoding='utf-8') as f:
      f.write(_PROC_HEADER + proc_rows)
    with open(
        os.path.join(bundle, 'manifest.json'), 'w', encoding='utf-8') as f:
      json.dump(
          {
              'setup_error': None,
              'runner_timed_out': False,
              'runner_exit_code': 1,
              'host_exit_code': 1,
              'args': {
                  'iterations': 7
              },
              'csv': {
                  'csv_present': True,
                  'row_count': 7
              },
          }, f)

    summary = summarize.build_summary(None, bundle)
    cell = summary['cells'][0]['bundle']
    st = cell['steady_only']
    self.assertEqual(st['steady_ok_count'], 5)
    self.assertEqual(st['failed_count'], 1)
    self.assertEqual(st['steady_failed_count'], 1)
    # Steady playback CPU load is strictly 0.30 (cold row 0's 1.50 excluded!).
    self.assertAlmostEqual(st['playback_cpu_load']['median'], 0.3, places=6)
    self.assertAlmostEqual(st['startup_cpu_load']['median'], 0.5, places=6)
    # Steady RSS & RSS peak exclude row 0 (250000) and failed row 6 (300000).
    self.assertEqual(st['rss_kb']['median'], 140000.0)
    self.assertEqual(st['rss_peak_median_kb'], 153000.0)
    self.assertEqual(st['rss_peak_max_kb'], 155000)

    # Active-span media.swcodec:
    # p0 at u=97s (1000ms) -> p1 at u=120s (11000ms): delta = 10000ms.
    # test_wall = 120s - 100s = 20000ms -> cores_test_wall = 0.50.
    # bracket_wall = 120s - 97s = 23000ms -> cores_bracket = 10000 / 23000.
    # steady bracket: p0_s at u=103s (2500ms) -> p1 at u=120s (11000ms):
    # steady_delta = 8500ms over 17000ms -> cores_steady_bracket = 0.50!
    sw = st['media_swcodec']
    self.assertEqual(sw['cpu_delta_ms'], 10000.0)
    self.assertEqual(sw['steady_cpu_delta_ms'], 8500.0)
    self.assertAlmostEqual(sw['cores_test_wall'], 0.5, places=6)
    self.assertAlmostEqual(sw['cores_bracket'], 10000.0 / 23000.0, places=6)
    self.assertAlmostEqual(sw['cores_steady_bracket'], 0.5, places=6)
    self.assertAlmostEqual(sw['cores_steady_wall'], 0.5, places=6)

    mc = st['media_codec']
    self.assertEqual(mc['cpu_delta_ms'], 2000.0)
    self.assertAlmostEqual(mc['cores_test_wall'], 0.1, places=6)
    self.assertAlmostEqual(mc['cores_steady_bracket'], 0.1, places=6)

    markdown = summarize.render_markdown(summary)
    self.assertIn(
        '### Steady-Only Summary (`iteration >= 1`, `status == "ok"`)',
        markdown)
    self.assertIn('153000 / 155000', markdown)


class Loop3AudioSinkInstrumentationTest(GenericCsvTestCase):
  """Tests for Loop 3 AAudio & AudioTrack instrumentation parsing & tables."""

  def _test_marker(self, pid=900):
    return (f'03-01 10:00:00.000   {pid}   {pid + 1} I starboard: '
            f'[Thread-2/{pid + 1}:0301/100000.000000(UTC):INFO:'
            'player_endurance_test.cc(871)] Endurance iteration 0 '
            '(clip.dmp): ok\n')

  def test_plan_literal_aaudio_open_immediate_and_close_split_lines(self):
    lines = [
        self._test_marker(),
        '03-01 10:00:01.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/100001.000000(UTC):INFO:'
        'aaudio_audio_sink.cc(631)] '
        'AaudioAudioSink (Pull Mode) created: channels=2, rate=44100, '
        'burst=882, perf_mode=10, sharing_mode=0, capacity=10584, '
        'buf_size=5292, deferred_start=0, open_ms=30, start_ms=2\n',
        '03-01 10:00:02.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/100002.000000(UTC):INFO:'
        'aaudio_audio_sink.cc(663)] '
        'AAudio stream closed in 20 ms, xrun_count=3, startup_xruns=1, '
        'steady_xruns=2\n',
        '03-01 10:00:03.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/100003.000000(UTC):INFO:'
        'aaudio_audio_sink.cc(631)] '
        'AaudioAudioSink (Pull Mode) created: channels=2, rate=44100, '
        'burst=882, perf_mode=10, sharing_mode=0, capacity=10584, '
        'buf_size=5292, deferred_start=0, open_ms=26, start_ms=1\n',
        '03-01 10:00:04.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/100004.000000(UTC):INFO:'
        'aaudio_audio_sink.cc(663)] '
        'AAudio stream closed in 18 ms, xrun_count=0, startup_xruns=0, '
        'steady_xruns=0\n',
    ]
    facts = endurance_audio_facts.extract_audio_sink_facts(lines)
    self.assertEqual(facts['version'], 3)
    self.assertEqual(facts['sink'], 'aaudio_pull')
    aaudio = facts['aaudio']
    self.assertEqual(aaudio['pull_sinks_created'], 2)
    self.assertEqual(aaudio['channels'], {'2': 2})
    self.assertEqual(aaudio['sample_rates'], {'44100': 2})
    self.assertEqual(aaudio['burst_frames'], {'882': 2})
    self.assertEqual(aaudio['perf_modes'], {'10': 2})
    self.assertEqual(aaudio['sharing_modes'], {'0': 2})
    self.assertEqual(aaudio['capacity_frames'], {'10584': 2})
    self.assertEqual(aaudio['buffer_size_frames'], {'5292': 2})
    self.assertEqual(aaudio['deferred_starts'], 0)
    self.assertIsNone(aaudio['deferred_start_ms'])
    self.assertEqual(aaudio['open_ms']['median'], 28.0)
    self.assertEqual(aaudio['start_ms']['median'], 1.5)
    self.assertEqual(aaudio['effective_start_ms']['median'], 1.5)
    self.assertEqual(aaudio['close_ms']['median'], 19.0)
    self.assertTrue(aaudio['xruns_logged'])
    self.assertTrue(aaudio['startup_xruns_logged'])
    self.assertTrue(aaudio['steady_xruns_logged'])
    self.assertEqual(aaudio['streams_with_xruns'], 1)
    self.assertEqual(aaudio['streams_with_startup_xruns'], 1)
    self.assertEqual(aaudio['streams_with_steady_xruns'], 1)
    self.assertEqual(aaudio['xruns_per_stream'], {
        'count': 2,
        'median': 1.5,
        'max': 3.0,
        'sum': 3.0,
    })
    self.assertEqual(aaudio['startup_xruns_per_stream'], {
        'count': 2,
        'median': 0.5,
        'max': 1.0,
        'sum': 1.0,
    })
    self.assertEqual(aaudio['steady_xruns_per_stream'], {
        'count': 2,
        'median': 1.0,
        'max': 2.0,
        'sum': 2.0,
    })
    self.assertEqual(
        facts['comparable_xruns'], {
            'sink': 'aaudio_pull',
            'logged': True,
            'reason': None,
            'streams_closed': 2,
            'streams_with_xruns': 1,
            'xruns_per_stream': {
                'count': 2,
                'median': 1.5,
                'max': 3.0,
                'sum': 3.0,
            },
        })

  def test_plan_literal_aaudio_deferred_start_and_unreadable_xruns(self):
    lines = [
        self._test_marker(),
        '03-01 10:00:01.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/100001.000000(UTC):INFO:'
        'aaudio_audio_sink.cc(631)] '
        'AaudioAudioSink (Pull Mode) created: channels=2, rate=48000, '
        'burst=192, perf_mode=12, sharing_mode=0, capacity=3840, '
        'buf_size=2304, deferred_start=1, open_ms=28, start_ms=0\n',
        '03-01 10:00:01.040   900   902 I starboard: '
        '[aaudio_worker/902:0301/100001.040000(UTC):INFO:'
        'aaudio_audio_sink.cc(645)] '
        'AAudio stream deferred start: start_ms=4\n',
        '03-01 10:00:02.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/100002.000000(UTC):INFO:'
        'aaudio_audio_sink.cc(663)] '
        'AAudio stream closed in 6 ms, xrun_count=0, startup_xruns=0, '
        'steady_xruns=0\n',
        '03-01 10:00:03.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/100003.000000(UTC):INFO:'
        'aaudio_audio_sink.cc(631)] '
        'AaudioAudioSink (Pull Mode) created: channels=2, rate=48000, '
        'burst=192, perf_mode=12, sharing_mode=0, capacity=3840, '
        'buf_size=2304, deferred_start=1, open_ms=30, start_ms=0\n',
        '03-01 10:00:03.050   900   902 I starboard: '
        '[aaudio_worker/902:0301/100003.050000(UTC):INFO:'
        'aaudio_audio_sink.cc(645)] '
        'AAudio stream deferred start: start_ms=6\n',
        '03-01 10:00:04.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/100004.000000(UTC):INFO:'
        'aaudio_audio_sink.cc(663)] '
        'AAudio stream closed in 7 ms, xrun_count=-1, startup_xruns=-1, '
        'steady_xruns=-1\n',
    ]
    facts = endurance_audio_facts.extract_audio_sink_facts(lines)
    aaudio = facts['aaudio']
    self.assertEqual(aaudio['pull_sinks_created'], 2)
    self.assertEqual(aaudio['deferred_starts'], 2)
    # Placeholder start_ms=0 on deferred streams is excluded from start_ms.
    self.assertIsNone(aaudio['start_ms'])
    self.assertEqual(aaudio['deferred_start_ms'], {
        'count': 2,
        'median': 5.0,
        'max': 6.0,
        'sum': 10.0,
    })
    self.assertEqual(aaudio['effective_start_ms'], aaudio['deferred_start_ms'])
    self.assertEqual(aaudio['xrun_count_unreadable'], 1)
    self.assertEqual(aaudio['startup_xrun_count_unreadable'], 1)
    self.assertEqual(aaudio['steady_xrun_count_unreadable'], 1)
    self.assertEqual(aaudio['xruns_per_stream']['count'], 1)
    self.assertEqual(aaudio['steady_xruns_per_stream']['count'], 1)
    self.assertEqual(aaudio['streams_with_steady_xruns'], 0)

  def test_audiotrack_underrun_filters_player_worker_and_prefix_variants(self):
    lines = [
        self._test_marker(pid=900),
        # Standard threadtime + full Starboard UTC prefix on player_worker.
        '03-01 10:00:01.000   900   901 I starboard: '
        '[player_worker/901:0301/100001.000000(UTC):INFO:'
        'audio_track_audio_sink_type.cc(231)] '
        'Creating audio sink starts at 0, options={}\n',
        '03-01 10:00:02.000   900   901 I starboard: '
        '[player_worker/901:0301/100002.000000(UTC):INFO:'
        'audio_track_audio_sink_type.cc(250)] '
        'AudioTrack stream closed: underrun_count=0\n',
        # 4-digit year + microseconds + abbreviated Starboard bracket.
        '  2026-03-01 10:00:03.123456   900   901 I starboard: '
        '[player_worker/901:INFO:audio_track_audio_sink_type.cc(231)] '
        'Creating audio sink starts at 0, options={}\n',
        '  2026-03-01 10:00:04.123456   900   901 I starboard: '
        '[player_worker:INFO:audio_track_audio_sink_type.cc:250] '
        'AudioTrack stream closed: underrun_count=4\n',
        # Non-player tester threads must never pollute player underrun stats.
        '03-01 10:00:00.500   900   910 I starboard: '
        '[AudioSinkMinReq/910:0301/100000.500000(UTC):INFO:'
        'audio_track_audio_sink_type.cc(231)] '
        'Creating audio sink starts at 0, options={}\n',
        '03-01 10:00:00.600   900   910 I starboard: '
        '[AudioSinkMinReq/910:0301/100000.600000(UTC):INFO:'
        'audio_track_audio_sink_type.cc(250)] '
        'AudioTrack stream closed: underrun_count=99\n',
        '03-01 10:00:00.700   900   911 I starboard: '
        '[min_frames_test/911:INFO:audio_track_audio_sink_type.cc(250)] '
        'AudioTrack stream closed: underrun_count=55\n',
        # Unrelated process pid=777 must also be ignored.
        '03-01 10:00:05.000   777   778 I starboard: '
        '[player_worker/778:INFO:audio_track_audio_sink_type.cc(250)] '
        'AudioTrack stream closed: underrun_count=88\n',
    ]
    facts = endurance_audio_facts.extract_audio_sink_facts(lines)
    self.assertEqual(facts['sink'], 'audiotrack')
    at = facts['audiotrack']
    self.assertEqual(at['player_sinks_created'], 2)
    self.assertEqual(at['other_sinks_created_by_thread'],
                     {'AudioSinkMinReq': 1})
    self.assertEqual(at['streams_closed'], 2)
    self.assertEqual(at['other_streams_closed_by_thread'], {
        'AudioSinkMinReq': 1,
        'min_frames_test': 1,
    })
    self.assertTrue(at['xruns_logged'])
    self.assertEqual(at['xrun_count_unreadable'], 0)
    self.assertEqual(at['streams_with_xruns'], 1)
    self.assertEqual(at['xruns_per_stream'], {
        'count': 2,
        'median': 2.0,
        'max': 4.0,
        'sum': 4.0,
    })
    self.assertEqual(facts['comparable_xruns']['xruns_per_stream']['median'],
                     2.0)

  def test_old_format_logs_keep_missing_fields_unlogged_never_zero(self):
    # Old AudioTrack bundle: sink created, but no close line logged.
    at_logcat = (
        self._test_marker() + '03-01 10:00:01.000   900   901 I starboard: '
        '[player_worker/901:0301/1.0(UTC):INFO:'
        'audio_track_audio_sink_type.cc(231)] '
        'Creating audio sink starts at 0, options={}\n' +
        # Even if AudioSinkMinReq closed on a thread, player xruns stay unlogged
        '03-01 10:00:01.100   900   910 I starboard: '
        '[AudioSinkMinReq/910:0301/1.1(UTC):INFO:'
        'audio_track_audio_sink_type.cc(250)] '
        'AudioTrack stream closed: underrun_count=0\n')
    at_bundle = self.write_bundle(
        'old_at',
        self.latency_columns,
        self.latency_rows([100, 100]),
        logcat=at_logcat)
    at_summary = summarize.build_summary(None, at_bundle)
    at_cell = at_summary['cells'][0]['bundle']
    at_facts = at_cell['audio_sink']
    self.assertFalse(at_facts['audiotrack']['xruns_logged'])
    self.assertEqual(at_facts['audiotrack']['streams_closed'], 0)
    self.assertIsNone(at_facts['audiotrack']['streams_with_xruns'])
    self.assertIsNone(at_facts['audiotrack']['xruns_per_stream'])
    self.assertFalse(at_facts['comparable_xruns']['logged'])
    self.assertIsNone(at_facts['comparable_xruns']['xruns_per_stream'])
    self.assertIsNone(
        summarize.headline_values(at_cell)['audio_xruns_per_stream_median'])
    at_md = summarize.render_markdown(at_summary)
    self.assertIn(
        '| `old_at` | audiotrack | not logged | not logged |'
        ' - | - | - | - | - | - | - | - |', at_md)
    self.assertNotIn('0.0 / 0 / 0', at_md)

    # Old Loop 1 AAudio bundle: no negotiated fields, no startup/steady split.
    ndk_logcat = (
        self._test_marker() + '03-01 10:00:01.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/1.0(UTC):INFO:aaudio_audio_sink.cc(631)] '
        'AaudioAudioSink (Pull Mode) created: channels=2, rate=48000, '
        'burst=192, open_ms=14, start_ms=1\n' +
        '03-01 10:00:02.000   900   902 I starboard: '
        '[aaudio_worker/902:0301/2.0(UTC):INFO:aaudio_audio_sink.cc(663)] '
        'AAudio stream closed in 4 ms, xrun_count=0\n')
    ndk_bundle = self.write_bundle(
        'old_ndk',
        self.latency_columns,
        self.latency_rows([100, 100]),
        logcat=ndk_logcat)
    ndk_summary = summarize.build_summary(None, ndk_bundle)
    ndk_cell = ndk_summary['cells'][0]['bundle']
    aaudio = ndk_cell['audio_sink']['aaudio']
    self.assertEqual(aaudio['perf_modes'], {})
    self.assertEqual(aaudio['sharing_modes'], {})
    self.assertEqual(aaudio['capacity_frames'], {})
    self.assertEqual(aaudio['buffer_size_frames'], {})
    self.assertIsNone(aaudio['deferred_starts'])
    self.assertIsNone(aaudio['deferred_start_ms'])
    self.assertEqual(aaudio['effective_start_ms']['median'], 1.0)
    self.assertTrue(aaudio['xruns_logged'])
    self.assertEqual(aaudio['xruns_per_stream']['median'], 0.0)
    self.assertFalse(aaudio['startup_xruns_logged'])
    self.assertIsNone(aaudio['startup_xruns_per_stream'])
    self.assertFalse(aaudio['steady_xruns_logged'])
    self.assertIsNone(aaudio['steady_xruns_per_stream'])
    self.assertIsNone(aaudio['streams_with_steady_xruns'])
    self.assertEqual(
        summarize.headline_values(ndk_cell)['audio_xruns_per_stream_median'],
        0.0)
    self.assertIsNone(
        summarize.headline_values(ndk_cell)
        ['aaudio_steady_xruns_per_stream_median'])
    ndk_md = summarize.render_markdown(ndk_summary)
    self.assertIn(
        '| `old_ndk` | aaudio_pull | 0.0 / 0 / 0 (0/1) | - | not logged |'
        ' not logged | not logged | not logged | not logged | not logged |'
        ' not logged | 1.0 ms |', ndk_md)

  def test_unknown_and_reordered_fields_do_not_crash_and_field_drift_not_parsed(
      self):
    # Part 1: Unknown string/numeric fields and reordered keys parse cleanly.
    reordered = [
        self._test_marker(),
        '03-01 10:00:01.000   900   902 I starboard: '
        '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(631)] '
        'AaudioAudioSink (Pull Mode) created: mode=FAST, start_ms=2.5, '
        'buf_size=5292, deferred_start=0, extra_num=42, capacity=10584, '
        'sharing_mode=0, perf_mode=10, burst=882, rate=44100, channels=2, '
        'open_ms=30.5\n',
        '03-01 10:00:02.000   900   902 I starboard: '
        '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(663)] '
        'AAudio stream closed in 19.5 ms, tag=done, steady_xruns=2, '
        'xrun_count=3, startup_xruns=1, extra=99\n',
    ]
    facts = endurance_audio_facts.extract_audio_sink_facts(reordered)
    aaudio = facts['aaudio']
    self.assertEqual(aaudio['perf_modes'], {'10': 1})
    self.assertEqual(aaudio['sharing_modes'], {'0': 1})
    self.assertEqual(aaudio['capacity_frames'], {'10584': 1})
    self.assertEqual(aaudio['buffer_size_frames'], {'5292': 1})
    self.assertEqual(aaudio['deferred_starts'], 0)
    self.assertEqual(aaudio['open_ms']['median'], 30.5)
    self.assertEqual(aaudio['start_ms']['median'], 2.5)
    self.assertEqual(aaudio['xruns_per_stream']['median'], 3.0)
    self.assertEqual(aaudio['startup_xruns_per_stream']['median'], 1.0)
    self.assertEqual(aaudio['steady_xruns_per_stream']['median'], 2.0)

    # Part 2: Drifted C++ field names or non-decimal values show up as not
    # parsed (None / False / {}), never as silent zeros.
    drifted = [
        self._test_marker(),
        '03-01 10:00:01.000   900   901 I starboard: '
        '[player_worker/901:INFO:audio_track_audio_sink_type.cc(231)] '
        'Creating audio sink starts at 0, options={}\n',
        # Drifted key `underruns=0` and non-decimal `underrun_count=0x10`
        '03-01 10:00:02.000   900   901 I starboard: '
        '[player_worker/901:INFO:audio_track_audio_sink_type.cc(250)] '
        'AudioTrack stream closed: underruns=0\n',
        '03-01 10:00:02.500   900   901 I starboard: '
        '[player_worker/901:INFO:audio_track_audio_sink_type.cc(250)] '
        'AudioTrack stream closed: underrun_count=0x10\n',
    ]
    at_drift = endurance_audio_facts.extract_audio_sink_facts(drifted)
    self.assertFalse(at_drift['audiotrack']['xruns_logged'])
    self.assertEqual(at_drift['audiotrack']['streams_closed'], 0)
    self.assertIsNone(at_drift['audiotrack']['xruns_per_stream'])
    self.assertFalse(at_drift['comparable_xruns']['logged'])

    ndk_drifted = [
        self._test_marker(),
        '03-01 10:00:01.000   900   902 I starboard: '
        '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(631)] '
        'AaudioAudioSink (Pull Mode) created: channels=2, rate=44100, '
        'burst=882, perfMode=10, share_mode=0, cap=10584, buffer_frames=5292, '
        'deferred_start=true, open_ms=30\n',
        '03-01 10:00:01.500   900   902 I starboard: '
        '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(645)] '
        'AAudio stream deferred start: elapsed_ms=4\n',
        '03-01 10:00:02.000   900   902 I starboard: '
        '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(663)] '
        'AAudio stream closed in 20 ms, xruns=0, init_xruns=0, play_xruns=0\n',
    ]
    aa_drift = endurance_audio_facts.extract_audio_sink_facts(
        ndk_drifted)['aaudio']
    self.assertEqual(aa_drift['perf_modes'], {})
    self.assertEqual(aa_drift['sharing_modes'], {})
    self.assertEqual(aa_drift['capacity_frames'], {})
    self.assertEqual(aa_drift['buffer_size_frames'], {})
    self.assertIsNone(aa_drift['deferred_starts'])
    self.assertIsNone(aa_drift['deferred_start_ms'])
    self.assertFalse(aa_drift['xruns_logged'])
    self.assertIsNone(aa_drift['xruns_per_stream'])
    self.assertFalse(aa_drift['startup_xruns_logged'])
    self.assertIsNone(aa_drift['startup_xruns_per_stream'])
    self.assertFalse(aa_drift['steady_xruns_logged'])
    self.assertIsNone(aa_drift['steady_xruns_per_stream'])

  def test_screening_and_pair_summaries_surface_comparable_xruns_and_config(
      self):
    at_lines = [self._test_marker()]
    ndk_base_lines = [self._test_marker()]
    ndk_all_lines = [self._test_marker()]
    for idx in range(6):
      at_lines += [
          f'03-01 10:00:0{idx + 1}.000   900   901 I starboard: '
          '[player_worker/901:INFO:audio_track_audio_sink_type.cc(231)] '
          'Creating audio sink starts at 0, options={}\n',
          f'03-01 10:00:0{idx + 1}.500   900   901 I starboard: '
          '[player_worker/901:INFO:audio_track_audio_sink_type.cc(250)] '
          'AudioTrack stream closed: underrun_count=0\n',
      ]
      ndk_base_lines += [
          f'03-01 10:00:0{idx + 1}.000   900   902 I starboard: '
          '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(631)] '
          'AaudioAudioSink (Pull Mode) created: channels=2, rate=44100, '
          'burst=882, perf_mode=12, sharing_mode=0, capacity=3528, '
          'buf_size=1764, deferred_start=0, open_ms=30, start_ms=2\n',
          f'03-01 10:00:0{idx + 1}.100   900   902 D AudioStreamTrack: '
          'open(), request notificationFrames = -8, frameCount = 0\n',
          f'03-01 10:00:0{idx + 1}.500   900   902 I starboard: '
          '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(663)] '
          'AAudio stream closed in 20 ms, xrun_count=140, startup_xruns=2, '
          'steady_xruns=138\n',
      ]
      ndk_all_lines += [
          f'03-01 10:00:0{idx + 1}.000   900   902 I starboard: '
          '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(631)] '
          'AaudioAudioSink (Pull Mode) created: channels=2, rate=44100, '
          'burst=882, perf_mode=10, sharing_mode=0, capacity=10584, '
          'buf_size=5292, deferred_start=1, open_ms=28, start_ms=0\n',
          f'03-01 10:00:0{idx + 1}.040   900   902 I starboard: '
          '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(645)] '
          'AAudio stream deferred start: start_ms=4\n',
          f'03-01 10:00:0{idx + 1}.100   900   902 D AudioStreamTrack: '
          'open(), request notificationFrames = -8, frameCount = 0\n',
          f'03-01 10:00:0{idx + 1}.500   900   902 I starboard: '
          '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(663)] '
          'AAudio stream closed in 18 ms, xrun_count=0, startup_xruns=0, '
          'steady_xruns=0\n',
      ]

    rows = self.latency_rows([300, 198, 202, 198, 202, 200])
    self.write_bundle(
        's1.audiotrack', self.latency_columns, rows, logcat=''.join(at_lines))
    self.write_bundle(
        's1.ndk_base',
        self.latency_columns,
        rows,
        logcat=''.join(ndk_base_lines))
    self.write_bundle(
        's1.ndk_all', self.latency_columns, rows, logcat=''.join(ndk_all_lines))

    screen_cells = [
        {
            'name': 's1.audiotrack',
            'iterations': 6,
            'screen_group': 's1_play9s_aac',
            'screen_arm': 'audiotrack',
            'screen_baseline': True,
        },
        {
            'name': 's1.ndk_base',
            'iterations': 6,
            'experimental_features': 'Media.NdkAudioMode=1',
            'screen_group': 's1_play9s_aac',
            'screen_arm': 'ndk_base',
            'screen_baseline': False,
        },
        {
            'name': 's1.ndk_all',
            'iterations': 6,
            'experimental_features':
                'Media.NdkAudioMode=1,Media.NdkAudioPerformanceMode=1,'
                'Media.NdkAudioBufferTargetMs=120,Media.NdkAudioDeferStart=1',
            'screen_group': 's1_play9s_aac',
            'screen_arm': 'ndk_all',
            'screen_baseline': False,
        },
    ]
    summary = summarize.build_summary(
        self.write_matrix(screen_cells), self.temp.name)
    group = summary['screens'][0]
    at_arm, base_arm, all_arm = group['arms']
    self.assertEqual(
        at_arm['audio_sink']['comparable_xruns']['xruns_per_stream']['median'],
        0.0)
    self.assertEqual(
        base_arm['audio_sink']['comparable_xruns']['xruns_per_stream']
        ['median'], 140.0)
    self.assertEqual(
        base_arm['audio_sink']['aaudio']['steady_xruns_per_stream']['median'],
        138.0)
    self.assertEqual(base_arm['audio_sink']['aaudio']['perf_modes'], {'12': 6})
    self.assertEqual(all_arm['audio_sink']['aaudio']['perf_modes'], {'10': 6})
    self.assertEqual(all_arm['audio_sink']['aaudio']['buffer_size_frames'],
                     {'5292': 6})
    self.assertEqual(all_arm['audio_sink']['aaudio']['capacity_frames'],
                     {'10584': 6})
    self.assertEqual(all_arm['audio_sink']['aaudio']['deferred_starts'], 6)
    self.assertEqual(
        all_arm['audio_sink']['aaudio']['deferred_start_ms']['median'], 4.0)
    self.assertEqual(
        all_arm['audio_sink']['comparable_xruns']['xruns_per_stream']['median'],
        0.0)

    markdown = summarize.render_markdown(summary)
    self.assertIn(
        '| `audiotrack` (baseline) | audiotrack | - | - | - | - |'
        ' 0.0 / 0 / 0 (0/6) | - | - | - | 0 |', markdown)
    self.assertIn(
        '| `ndk_base` | aaudio_pull (legacy) | 12 x6 | 0 x6 |'
        ' 1764 x6 / 3528 x6 (882 x6) | 0 / 6 | 140.0 / 140 / 840 (6/6) |'
        ' 2.0 / 2 / 12 | 138.0 / 138 / 828 (6/6) | 30.0 / 20.0 ms | 0 |',
        markdown)
    self.assertIn(
        '| `ndk_all` | aaudio_pull (legacy) | 10 x6 | 0 x6 |'
        ' 5292 x6 / 10584 x6 (882 x6) | 6 / 6 (4.0 ms) |'
        ' 0.0 / 0 / 0 (0/6) | 0.0 / 0 / 0 | 0.0 / 0 / 0 (0/6) |'
        ' 28.0 / 18.0 ms | 0 |', markdown)

    # Pair headline compares AudioTrack underrun median against NDK xrun median.
    pair_cells = [
        {
            'name': 's1.audiotrack',
            'iterations': 6,
            'pair': 'p_base',
            'arm': 'off',
        },
        {
            'name': 's1.ndk_base',
            'iterations': 6,
            'experimental_features': 'Media.NdkAudioMode=1',
            'pair': 'p_base',
            'arm': 'on',
        },
    ]
    pair_matrix_path = os.path.join(self.temp.name, 'pair_matrix.json')
    with open(pair_matrix_path, 'w', encoding='utf-8') as f:
      json.dump(pair_cells, f)
    pair_summary = summarize.build_summary(pair_matrix_path, self.temp.name)
    pair_headlines = {
        row['key']: row for row in pair_summary['pairs'][0]['headline']
    }
    self.assertEqual(
        pair_headlines['audio_xruns_per_stream_median'], {
            'key': 'audio_xruns_per_stream_median',
            'off': 0.0,
            'on': 140.0,
            'delta': 140.0,
            'delta_pct': None,
            'noise_range': None,
            'exceeds_noise': None,
        })

    # Mixed fallback cell (`sink == 'both'`) never merges AudioTrack + AAudio.
    mixed_lines = [
        self._test_marker(),
        '03-01 10:00:01.000   900   902 I starboard: '
        '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(631)] '
        'AaudioAudioSink (Pull Mode) created: channels=2, rate=44100, '
        'burst=882, perf_mode=12, sharing_mode=0, capacity=3528, '
        'buf_size=1764, deferred_start=0, open_ms=30, start_ms=2\n',
        '03-01 10:00:01.500   900   902 I starboard: '
        '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(663)] '
        'AAudio stream closed in 20 ms, xrun_count=5, startup_xruns=1, '
        'steady_xruns=4\n',
        '03-01 10:00:02.000   900   902 I starboard: '
        '[aaudio_worker/902:INFO:aaudio_audio_sink.cc(97)] '
        'AAUDIO_FALLBACK reason=open_failed\n',
        '03-01 10:00:02.100   900   901 I starboard: '
        '[player_worker/901:INFO:audio_track_audio_sink_type.cc(231)] '
        'Creating audio sink starts at 0, options={}\n',
        '03-01 10:00:02.500   900   901 I starboard: '
        '[player_worker/901:INFO:audio_track_audio_sink_type.cc(250)] '
        'AudioTrack stream closed: underrun_count=0\n',
    ]
    mixed_bundle = self.write_bundle(
        's1.mixed', self.latency_columns, rows, logcat=''.join(mixed_lines))
    mixed_summary = summarize.build_summary(None, mixed_bundle)
    mixed_facts = mixed_summary['cells'][0]['bundle']['audio_sink']
    self.assertEqual(mixed_facts['sink'], 'both')
    self.assertFalse(mixed_facts['comparable_xruns']['logged'])
    self.assertEqual(mixed_facts['comparable_xruns']['reason'], 'mixed_sinks')
    self.assertIsNone(mixed_facts['comparable_xruns']['xruns_per_stream'])
    self.assertIn('| `s1.mixed` | both | mixed sinks | 0.0 / 0 / 0 (0/1) |',
                  summarize.render_markdown(mixed_summary))


class StressSummarizeTest(SummarizeTestCase):
  """Tests stress cell validation, expected statuses, field errors, and LMK."""

  def test_validate_matrix_and_discover_cells_support_stress_keys(self):
    validated = summarize.validate_matrix([{
        'name': 'stress_cell',
        'iterations': 4,
        'abort_phase': 'cycle',
        'abort_delay_ms': 20,
        'abort_every': 2,
        'present_timeout_ms': 5000,
        'abandon_retries': 1,
        'seek_zero_every': 2,
        'memory_ballast_mb': 256,
        'cpu_load_threads': 2,
        'cpu_duty_pct': 70,
    }])
    self.assertEqual(validated[0]['abort_phase'], 'cycle')
    with self.assertRaises(ValueError):
      summarize.validate_matrix([{
          'name': 'bad_stress',
          'abort_phase': 'surface'
      }])
    with self.assertRaises(ValueError):
      summarize.validate_matrix([{'name': 'bad_duty', 'cpu_duty_pct': 0}])

    bundle = self.make_bundle(
        'disc_stress',
        [_csv_row(0, 100.0, 101.0),
         _csv_row(1, 101.0, 102.0)],
        manifest={
            'args': {
                'iterations': 2,
                'abort_phase': 'seeking',
                'abort_every': 2,
                'memory_ballast_mb': 512,
                'cpu_load_threads': 2,
                'cpu_duty_pct': 65,
            }
        },
    )
    _, cells = summarize.discover_cells(bundle)
    self.assertEqual(cells[0]['abort_phase'], 'seeking')
    self.assertEqual(cells[0]['abort_every'], 2)
    self.assertEqual(cells[0]['memory_ballast_mb'], 512)
    self.assertEqual(cells[0]['cpu_load_threads'], 2)
    self.assertEqual(cells[0]['cpu_duty_pct'], 65)

  def test_expected_stress_statuses_and_appended_columns_in_summary(self):
    bundle_dir = os.path.join(self.temp.name, 'stress_statuses')
    os.makedirs(bundle_dir)
    header = ('iteration,start_epoch_ms,create_to_presenting_ms,'
              'seeks_completed,seek_median_ms,destroy_ms,status,rss_kb,'
              'end_epoch_ms,stress_action,mem_available_kb\n')
    rows = [
        f'0,{int((100.0 + _OFFSET) * 1000)},180,0,,20,ok,1000,'
        f'{int((101.0 + _OFFSET) * 1000)},,520000\n',
        f'1,{int((101.0 + _OFFSET) * 1000)},,0,,12,aborted_preroll,1010,'
        f'{int((102.0 + _OFFSET) * 1000)},abort_preroll,480000\n',
        f'2,{int((102.0 + _OFFSET) * 1000)},,0,,15,abandoned,1020,'
        f'{int((103.0 + _OFFSET) * 1000)},abandon_timeout,450000\n',
        f'3,{int((103.0 + _OFFSET) * 1000)},190,0,,18,seek_abandoned,1030,'
        f'{int((104.0 + _OFFSET) * 1000)},seek_zero,460000\n',
    ]
    with open(
        os.path.join(bundle_dir, 'results.csv'), 'w', encoding='utf-8') as f:
      f.write(header + ''.join(rows))
    with open(
        os.path.join(bundle_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
      json.dump(
          {
              'setup_error': None,
              'runner_timed_out': False,
              'runner_exit_code': 0,
              'host_exit_code': 0,
              'args': {
                  'iterations': 4
              },
              'csv': {
                  'csv_present': True,
                  'row_count': 4
              },
          }, f)
    with open(
        os.path.join(bundle_dir, 'logcat.txt'), 'w', encoding='utf-8') as f:
      f.write('')

    summary = summarize.build_summary(None, bundle_dir)
    b = summary['cells'][0]['bundle']
    self.assertEqual(b['status'], 'complete')
    self.assertEqual(b['ok_count'], 1)
    self.assertEqual(b['expected_stress_count'], 3)
    self.assertEqual(b['failed_count'], 0)
    self.assertEqual(b['steady_only']['steady_failed_count'], 0)
    self.assertEqual(b['steady_only']['steady_expected_stress_count'], 3)
    self.assertEqual(b['error_breakdown'], {})
    self.assertFalse(b['findings']['failure'])
    self.assertFalse(b['findings']['flagged'])
    self.assertEqual(b['resource_metrics']['csv_mem_available_min_kb'], 450000)
    self.assertEqual(b['resource_metrics']['csv_mem_available_end_kb'], 460000)

  def test_field_error_count_headline_in_pair_comparison(self):
    off_log = ('11-16 10:00:00.100  1000  1010 I ActivityManager: '
               'Start proc 800:org.chromium.native_test:test_process/u0a1\n'
               '11-16 10:00:01.000   800   810 E starboard: '
               'Failed to reinitialize codec with error: start failed\n'
               '11-16 10:00:01.100   600   610 E ACodec  : '
               'signalError(omxError 0x80001009)\n'
               '11-16 10:00:01.200   800   810 E MediaCodecBridge: '
               'queueSecureInputBuffer status=10\n'
               '11-16 10:00:01.250   600   610 E DEBUG   : '
               'x0 0x8000100000 x1 0x80001009abcd\n')
    self.make_bundle(
        'off',
        [_csv_row(0, 100.0, 101.0, status='error'),
         _csv_row(1, 101.0, 102.0)],
        logcat=off_log,
    )
    self.make_bundle(
        'on',
        [_csv_row(0, 100.0, 101.0),
         _csv_row(1, 101.0, 102.0)],
        logcat=('11-16 10:00:00.100  1000  1010 I ActivityManager: '
                'Start proc 801:org.chromium.native_test:test_process/u0a1\n'
                '11-16 10:00:01.250   600   610 E DEBUG   : '
                'x0 0x8000100000 x1 0x80001009abcd\n'
                '11-16 10:00:01.260   500   505 I mma_drv : '
                'mma map, pid: 500, pa: 0x207bfd000, va: 0x80001000\n'),
    )
    matrix_path = self.write_matrix([
        {
            'name': 'off',
            'pair': 'fix',
            'arm': 'off',
            'iterations': 2
        },
        {
            'name': 'on',
            'pair': 'fix',
            'arm': 'on',
            'iterations': 2
        },
    ])
    summary = summarize.build_summary(matrix_path, self.temp.name)
    off_b = summary['cells'][0]['bundle']
    on_b = summary['cells'][1]['bundle']
    self.assertEqual(off_b['field_error_count'], 3)
    self.assertEqual(on_b['field_error_count'], 0)
    headlines = {r['key']: r for r in summary['pairs'][0]['headline']}
    self.assertEqual(headlines['field_error_count']['off'], 3)
    self.assertEqual(headlines['field_error_count']['on'], 0)
    self.assertEqual(headlines['field_error_count']['delta'], -3.0)

  def test_lmk_killed_bundle_marked_incomplete_and_not_codec_failure(self):
    self.make_bundle(
        'off',
        [_csv_row(0, 100.0, 101.0),
         _csv_row(1, 101.0, 102.0)],
    )
    on_dir = self.make_bundle(
        'on',
        [_csv_row(0, 100.0, 101.0)],
        manifest={
            'runner_exit_code': 137,
            'host_exit_code': 137,
            'args': {
                'iterations': 2
            },
            'csv': {
                'csv_present': True,
                'row_count': 1
            },
        },
    )
    with open(
        os.path.join(on_dir, 'exit_info.txt'), 'w', encoding='utf-8') as f:
      f.write('Activity Manager Process Exit Info:\n'
              '  ApplicationExitInfo #0:\n'
              '    timestamp=2026-11-16 16:05:00.000\n'
              '    pid=900\n'
              '    process=org.chromium.native_test:test_process\n'
              '    reason=3 (LOW_MEMORY)\n')
    matrix_path = self.write_matrix([
        {
            'name': 'off',
            'pair': 'mem',
            'arm': 'off',
            'iterations': 2
        },
        {
            'name': 'on',
            'pair': 'mem',
            'arm': 'on',
            'iterations': 2
        },
    ])
    summary = summarize.build_summary(matrix_path, self.temp.name)
    on_b = summary['cells'][1]['bundle']
    self.assertEqual(on_b['status'], 'incomplete')
    self.assertEqual(on_b['incomplete_reason'], 'lmk_killed')
    self.assertTrue(on_b['lmk_killed'])
    self.assertEqual(on_b['failed_count'], 0)
    self.assertTrue(on_b['findings']['lmk_killed'])
    self.assertFalse(on_b['findings']['failure'])
    self.assertFalse(summary['pairs'][0]['comparable'])
    md = summarize.render_markdown(summary)
    self.assertIn('`lmk_killed`', md)

  def test_lmk_killed_ignored_on_completed_bundle_and_unmatched_pid(self):
    done_dir = self.make_bundle(
        'done_errors',
        [_csv_row(0, 100.0, 101.0, status='error'),
         _csv_row(1, 101.0, 102.0)],
        manifest={
            'runner_exit_code': 1,
            'host_exit_code': 1,
            'args': {
                'iterations': 2
            },
            'csv': {
                'csv_present': True,
                'row_count': 2
            },
            'process_exit_info': {
                'lmk_killed': True
            },
        },
        logcat=('11-16 10:00:00.100  1000  1010 I ActivityManager: '
                'Start proc 800:org.chromium.native_test:test_process/u0a1\n'
                '11-16 10:00:01.000   400   400 I lmkd: '
                'Kill 799:org.chromium.native_test\n'),
    )
    with open(
        os.path.join(done_dir, 'exit_info.txt'), 'w', encoding='utf-8') as f:
      f.write('Activity Manager Process Exit Info:\n'
              '  ApplicationExitInfo #0:\n'
              '    timestamp=2026-11-16 16:05:00.000\n'
              '    pid=799\n'
              '    process=org.chromium.native_test\n'
              '    reason=3 (LOW_MEMORY)\n')

    short_dir = self.make_bundle(
        'short_unmatched',
        [_csv_row(0, 100.0, 101.0)],
        manifest={
            'runner_exit_code': 1,
            'host_exit_code': 1,
            'args': {
                'iterations': 2
            },
            'csv': {
                'csv_present': True,
                'row_count': 1
            },
        },
        logcat=('11-16 10:00:00.100  1000  1010 I ActivityManager: '
                'Start proc 800:org.chromium.native_test:test_process/u0a1\n'
                '11-16 10:00:01.000   400   400 I lmkd: '
                'Kill 800:org.chromium.native_test\n'
                '11-16 10:00:01.100   400   400 I lmkd: '
                'Kill 799:org.chromium.native_test:test_process\n'),
    )
    with open(
        os.path.join(short_dir, 'exit_info.txt'), 'w', encoding='utf-8') as f:
      f.write('Activity Manager Process Exit Info:\n'
              '  ApplicationExitInfo #0:\n'
              '    timestamp=2026-11-16 16:05:00.000\n'
              '    pid=800\n'
              '    process=org.chromium.native_test\n'
              '    reason=3 (LOW_MEMORY)\n'
              '  ApplicationExitInfo #1:\n'
              '    timestamp=2026-11-16 16:00:00.000\n'
              '    pid=799\n'
              '    process=org.chromium.native_test:test_process\n'
              '    reason=3 (LOW_MEMORY)\n')

    matrix_path = self.write_matrix([
        {
            'name': 'done_errors',
            'iterations': 2
        },
        {
            'name': 'short_unmatched',
            'iterations': 2
        },
    ])
    summary = summarize.build_summary(matrix_path, self.temp.name)
    done_b = summary['cells'][0]['bundle']
    short_b = summary['cells'][1]['bundle']

    self.assertEqual(done_b['status'], 'complete')
    self.assertIsNone(done_b['incomplete_reason'])
    self.assertFalse(done_b['lmk_killed'])
    self.assertEqual(done_b['failed_count'], 1)
    self.assertFalse(done_b['findings']['lmk_killed'])
    self.assertTrue(done_b['findings']['failure'])

    self.assertEqual(short_b['status'], 'incomplete')
    self.assertIsNone(short_b['incomplete_reason'])
    self.assertFalse(short_b['lmk_killed'])
    self.assertFalse(short_b['findings']['lmk_killed'])

  def test_video_switch_matrix_discovery_and_summary_metrics(self):
    ladder = ('vertical_1080p_24_fps_399_av1.dmp,'
              'vertical_480p_24_fps_397_av1.dmp,'
              'vertical_720p_24_fps_398_av1.dmp')
    validated = summarize.validate_matrix([{
        'name': 'abr_switch',
        'iterations': 2,
        'playback_ms': 30000,
        'switch_videos': ladder,
        'switch_every_ms': 5000,
    }])
    self.assertEqual(validated[0]['switch_videos'], ladder)
    self.assertEqual(validated[0]['switch_every_ms'], 5000)
    with self.assertRaises(ValueError):
      summarize.validate_matrix([{
          'name': 'missing_interval',
          'switch_videos': ladder
      }])
    with self.assertRaises(ValueError):
      summarize.validate_matrix([{
          'name': 'missing_clips',
          'switch_every_ms': 5000
      }])

    bundle_dir = os.path.join(self.temp.name, 'abr_switch_bundle')
    os.makedirs(bundle_dir)
    header = ('iteration,start_epoch_ms,create_to_presenting_ms,'
              'seeks_completed,seek_median_ms,destroy_ms,status,error_code,'
              'error_message,playback_wall_ms,playback_media_ms,'
              'playback_loops,rss_kb,end_epoch_ms,stress_action,'
              'mem_available_kb,playback_video_switches\n')
    rows = [
        f'0,{int((100.0 + _OFFSET) * 1000)},180,0,,20,ok,,,30000,29900,0,'
        f'1000,{int((130.0 + _OFFSET) * 1000)},,520000,6\n',
        f'1,{int((131.0 + _OFFSET) * 1000)},185,0,,22,playback_error,0,'
        '"OMX_ErrorInsufficientResources 0x80001000",15000,14900,0,'
        f'1020,{int((146.0 + _OFFSET) * 1000)},,500000,3\n',
    ]
    with open(
        os.path.join(bundle_dir, 'results.csv'), 'w', encoding='utf-8') as f:
      f.write(header + ''.join(rows))
    with open(
        os.path.join(bundle_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
      json.dump(
          {
              'setup_error': None,
              'runner_timed_out': False,
              'runner_exit_code': 1,
              'host_exit_code': 1,
              'args': {
                  'iterations': 2,
                  'playback_ms': 30000,
                  'switch_videos': ladder,
                  'switch_every_ms': 5000,
              },
              'csv': {
                  'csv_present': True,
                  'row_count': 2
              },
          }, f)
    with open(
        os.path.join(bundle_dir, 'logcat.txt'), 'w', encoding='utf-8') as f:
      f.write('')

    _, discovered = summarize.discover_cells(bundle_dir)
    self.assertEqual(discovered[0]['switch_videos'], ladder)
    self.assertEqual(discovered[0]['switch_every_ms'], 5000)

    summary = summarize.build_summary(None, bundle_dir)
    b = summary['cells'][0]['bundle']
    self.assertEqual(b['status'], 'complete')
    self.assertEqual(b['ok_count'], 1)
    self.assertEqual(b['failed_count'], 1)
    self.assertTrue(b['findings']['failure'])
    self.assertEqual(b['error_breakdown'], {'playback_error:0': 1})
    self.assertEqual(b['resource_metrics']['playback_video_switches_total'], 9)

  def test_concurrent_decoder_matrix_discovery_and_summary(self):
    validated = summarize.validate_matrix([
        {
            'name': 'holder_cell',
            'iterations': 3,
            'concurrent_mode': 'holder',
            'holder_video': 'vertical_1080p_24_fps_399_av1.dmp',
            'holder_recreate_every': 2,
        },
        {
            'name': 'overlap_cell',
            'iterations': 3,
            'concurrent_mode': 'overlap',
            'overlap_ms': -20,
        },
    ])
    self.assertEqual(validated[0]['concurrent_mode'], 'holder')
    self.assertEqual(validated[0]['holder_video'],
                     'vertical_1080p_24_fps_399_av1.dmp')
    self.assertEqual(validated[0]['holder_recreate_every'], 2)
    self.assertEqual(validated[1]['concurrent_mode'], 'overlap')
    self.assertEqual(validated[1]['overlap_ms'], -20)

    for bad_cell in (
        {
            'concurrent_mode': 'invalid'
        },
        {
            'holder_video': 'a.dmp'
        },
        {
            'holder_recreate_every': 2
        },
        {
            'overlap_ms': 100
        },
        {
            'concurrent_mode': 'overlap',
            'color_mode': 'hdr10'
        },
    ):
      with self.subTest(bad_cell=bad_cell):
        with self.assertRaises(ValueError):
          summarize.validate_matrix([{'name': 'bad_conc', **bad_cell}])

    bundle_dir = os.path.join(self.temp.name, 'concurrent_bundle')
    os.makedirs(bundle_dir)
    header = ('iteration,start_epoch_ms,create_to_presenting_ms,'
              'seeks_completed,seek_median_ms,destroy_ms,status,error_code,'
              'error_message,rss_kb,end_epoch_ms,stress_action,'
              'mem_available_kb,playback_video_switches,'
              'concurrent_mode,concurrent_alive,concurrent_overlap_ms\n')
    rows = [
        f'0,{int((100.0 + _OFFSET) * 1000)},180,0,,20,ok,,,1000,'
        f'{int((101.0 + _OFFSET) * 1000)},,520000,0,holder,1,210.000\n',
        f'1,{int((102.0 + _OFFSET) * 1000)},185,0,,22,holder_error,1,'
        f'"[holder] OMX_ErrorResourcesPreempted 0x80001013",1020,'
        f'{int((103.0 + _OFFSET) * 1000)},,510000,0,holder,1,190.000\n',
    ]
    with open(
        os.path.join(bundle_dir, 'results.csv'), 'w', encoding='utf-8') as f:
      f.write(header + ''.join(rows))
    with open(
        os.path.join(bundle_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
      json.dump(
          {
              'setup_error': None,
              'runner_timed_out': False,
              'runner_exit_code': 1,
              'host_exit_code': 1,
              'args': {
                  'iterations': 2,
                  'concurrent_mode': 'holder',
                  'holder_video': 'vertical_1080p_24_fps_399_av1.dmp',
                  'holder_recreate_every': 0,
                  'overlap_ms': 0,
              },
              'csv': {
                  'csv_present': True,
                  'row_count': 2
              },
          }, f)
    with open(
        os.path.join(bundle_dir, 'logcat.txt'), 'w', encoding='utf-8') as f:
      f.write(
          '11-17 10:00:01.900 500 505 I mma_drv: '
          'mma map, pid: 500, pa: 0x207bfd000, va: 0x80001000\n'
          '11-17 10:00:02.000 1000 1001 E ACodec: OMX_ErrorResourcesPreempted '
          '0x80001013\n'
          '11-17 10:00:02.500 1000 1001 E MediaCodec: NO_MEMORY 0xfffffff4\n'
          '11-17 10:00:02.600 1000 1001 E starboard: '
          'OnMediaCodecError (video): err\n'
          '11-17 10:00:02.610 1000 1001 E MediaCodec: '
          'onError error_neg_-2147483648\n'
          '11-17 10:00:02.620 1000 1001 E MediaCodec: '
          'Codec reported err 0x80000000, actionCode 0\n'
          '11-17 10:00:02.630 1000 1001 E OMXNodeInstance: '
          'NotifyEvent FatalError\n'
          '11-17 10:00:02.640 1000 1001 E MtkOmxVdec: Decode Fatal Error\n')

    _, discovered = summarize.discover_cells(bundle_dir)
    self.assertEqual(discovered[0]['concurrent_mode'], 'holder')
    self.assertEqual(discovered[0]['holder_video'],
                     'vertical_1080p_24_fps_399_av1.dmp')
    self.assertEqual(discovered[0]['holder_recreate_every'], 0)
    self.assertEqual(discovered[0]['overlap_ms'], 0)

    summary = summarize.build_summary(None, bundle_dir)
    b = summary['cells'][0]['bundle']
    self.assertEqual(b['status'], 'complete')
    self.assertEqual(b['ok_count'], 1)
    self.assertEqual(b['failed_count'], 1)
    self.assertTrue(b['findings']['failure'])
    self.assertEqual(b['error_breakdown'], {'holder_error:1': 1})
    self.assertEqual(b['resource_metrics']['concurrent_alive_rows'], 2)
    self.assertAlmostEqual(
        b['resource_metrics']['concurrent_overlap_ms']['median'], 200.0)
    by_sig = b['field_signature_errors']['by_signature']
    self.assertEqual(by_sig['omx_insufficient_resources_0x80001000'], 0)
    self.assertEqual(by_sig['omx_resources_preempted_0x80001013'], 1)
    self.assertEqual(by_sig['no_memory_0xfffffff4'], 1)
    self.assertEqual(by_sig['on_media_codec_error'], 1)
    self.assertEqual(by_sig['error_neg_int_min'], 1)
    self.assertEqual(by_sig['codec_reported_err_0x80000000'], 1)
    self.assertEqual(by_sig['notify_event_fatal_error'], 1)
    self.assertEqual(by_sig['decode_fatal_error'], 1)
    self.assertEqual(b['field_error_count'], 7)

    # F5 regression: overlap mode keeps destroy_ms for the row's own player and
    # records player i-1's destroy in prev_overlap_destroy_ms without losing
    # destroy stalls on final or deferred rows.
    ov_bundle = os.path.join(self.temp.name, 'overlap_destroy_bundle')
    os.makedirs(ov_bundle)
    ov_header = ('iteration,start_epoch_ms,create_to_presenting_ms,'
                 'seeks_completed,seek_median_ms,destroy_ms,status,error_code,'
                 'error_message,rss_kb,end_epoch_ms,stress_action,'
                 'mem_available_kb,playback_video_switches,'
                 'concurrent_mode,concurrent_alive,concurrent_overlap_ms,'
                 'prev_overlap_destroy_ms\n')
    ov_rows = [
        f'0,{int((200.0 + _OFFSET) * 1000)},150,0,,,ok,,,1000,'
        f'{int((201.0 + _OFFSET) * 1000)},,520000,0,overlap,0,,\n',
        f'1,{int((202.0 + _OFFSET) * 1000)},160,0,,18,ok,,,1010,'
        f'{int((204.0 + _OFFSET) * 1000)},,515000,0,overlap,1,250.0,1900.0\n',
    ]
    with open(
        os.path.join(ov_bundle, 'results.csv'), 'w', encoding='utf-8') as f:
      f.write(ov_header + ''.join(ov_rows))
    with open(
        os.path.join(ov_bundle, 'manifest.json'), 'w', encoding='utf-8') as f:
      json.dump(
          {
              'setup_error': None,
              'runner_timed_out': False,
              'runner_exit_code': 0,
              'host_exit_code': 0,
              'args': {
                  'iterations': 2,
                  'concurrent_mode': 'overlap',
                  'overlap_ms': 0,
              },
              'csv': {
                  'csv_present': True,
                  'row_count': 2
              },
          }, f)
    with open(
        os.path.join(ov_bundle, 'logcat.txt'), 'w', encoding='utf-8') as f:
      f.write('')
    ov_summary = summarize.build_summary(None, ov_bundle, stall_ms=1500.0)
    ob = ov_summary['cells'][0]['bundle']
    self.assertEqual(ob['stall_count'], 1)
    self.assertAlmostEqual(ob['max_ok_destroy_ms'], 1900.0)
    self.assertEqual(ob['slow_rows']['destroy']['iterations'], [1])
    self.assertAlmostEqual(
        ob['resource_metrics']['prev_overlap_destroy_ms']['max'], 1900.0)
    # Row 1's own destroy_ms stays 18.0 (unpolluted by row 0's 1900.0 destroy).
    self.assertAlmostEqual(ob['steady_metrics']['destroy_ms']['median'], 18.0)

  def test_video_playback_progress_metrics_and_stalled_rows(self):
    # Matrix validation accepts min_presented_ratio in [0, 1] and rejects bad
    # values.
    validated = summarize.validate_matrix([{
        'name': 'play_stall_check',
        'playback_ms': 5000,
        'min_presented_ratio': 0.5,
    }])
    self.assertAlmostEqual(validated[0]['min_presented_ratio'], 0.5)
    for bad_val in (True, -0.1, 1.1, float('nan'), '0.5'):
      with self.assertRaises(ValueError):
        summarize.validate_matrix([{
            'name': 'bad_ratio',
            'min_presented_ratio': bad_val,
        }])

    # Bundle with mix of healthy rows and silent-freeze rows (flag on ->
    # status=playback_video_stalled) plus flag-off bundle (status=ok with
    # first_frame_only=1).
    header = (
        'iteration,start_time,start_epoch_ms,video,gap_ms,create_ms,'
        'create_to_initialized_ms,create_to_presenting_ms,seeks_completed,'
        'seek_median_ms,seek_max_ms,destroy_ms,status,error_code,'
        'error_message,startup_wall_ms,startup_cpu_ms,playback_wall_ms,'
        'playback_cpu_ms,playback_media_ms,playback_loops,'
        'playback_total_video_frames,playback_dropped_video_frames,rss_kb,'
        'rss_peak_kb,end_epoch_ms,playback_written_video_frames,'
        'playback_steady_media_ms,playback_steady_wall_ms,'
        'playback_steady_spans,playback_early_dropped_video_frames,'
        'playback_steady_rate,playback_steady_max_residual_ms,seek_wall_ms,'
        'seek_cpu_ms,stress_action,mem_available_kb,playback_video_switches,'
        'concurrent_mode,concurrent_alive,concurrent_overlap_ms,'
        'prev_overlap_destroy_ms,playback_video_frames_due,'
        'playback_video_frames_presented,playback_video_first_frame_only,'
        'playback_video_samples_written,playback_video_samples_consumed,'
        'playback_video_samples_consumed_preroll\n')

    def _row(idx: int, status: str, *, due: int, presented: int, ffo: int,
             written: int, consumed: int, consumed_preroll: int) -> str:
      err = (f'"video playback stalled: presented={presented} due={due} '
             f'written={written} consumed={consumed} '
             f'(preroll={consumed_preroll} '
             f'play={consumed - consumed_preroll})"'
             if status == 'playback_video_stalled' else '')
      return (f'{idx},2026-11-17 00:00:{idx:02d}.000,{1000 + idx * 6000},v.dmp,'
              f'0.0,10.0,15.0,100.0,0,,,20.0,{status},,{err},105.0,20.0,5000.0,'
              f'50.0,5000.0,0,{due},0,1000,1200,{6000 + idx * 6000},0,3000.0,'
              f'3000.0,1,0,1.0,10.0,0.0,0.0,,500000,0,,,,,{due},{presented},'
              f'{ffo},{written},{consumed},{consumed_preroll}\n')

    with tempfile.TemporaryDirectory() as tmp:
      on_dir = os.path.join(tmp, 'ratio_on')
      off_dir = os.path.join(tmp, 'ratio_off')
      fast_dir = os.path.join(tmp, 'sony_fast_preroll')
      os.makedirs(on_dir)
      os.makedirs(off_dir)
      os.makedirs(fast_dir)
      with open(
          os.path.join(on_dir, 'results.csv'), 'w', encoding='utf-8') as f:
        f.write(header)
        # 10 rows: 1 frozen after preroll (0/120), 1 stops after 24 frames
        # (24/120 = 0.2), 8 healthy (120/120 = 1.0).
        f.write(
            _row(
                0,
                'playback_video_stalled',
                due=120,
                presented=0,
                ffo=1,
                written=240,
                consumed=0,
                consumed_preroll=0))
        f.write(
            _row(
                1,
                'playback_video_stalled',
                due=120,
                presented=24,
                ffo=0,
                written=240,
                consumed=24,
                consumed_preroll=12))
        for idx in range(2, 10):
          f.write(
              _row(
                  idx,
                  'ok',
                  due=120,
                  presented=120,
                  ffo=0,
                  written=240,
                  consumed=155,
                  consumed_preroll=35))
      with open(
          os.path.join(on_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 1,
                'host_exit_code': 1,
                'args': {
                    'iterations': 10,
                    'playback_ms': 5000,
                    'min_presented_ratio': 0.5,
                },
            }, f)

      with open(
          os.path.join(off_dir, 'results.csv'), 'w', encoding='utf-8') as f:
        f.write(header)
        f.write(
            _row(
                0,
                'ok',
                due=120,
                presented=0,
                ffo=1,
                written=240,
                consumed=0,
                consumed_preroll=0))
        f.write(
            _row(
                1,
                'ok',
                due=120,
                presented=120,
                ffo=0,
                written=240,
                consumed=155,
                consumed_preroll=35))
      with open(
          os.path.join(off_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 0,
                'host_exit_code': 0,
                'args': {
                    'iterations': 2,
                    'playback_ms': 5000,
                    'min_presented_ratio': 0.0,
                },
            }, f)

      # Fast OMX decoder (Sony 3 s VP9, 72 frames): swallows 41 during preroll
      # + 31 during play -> 71/71 healthy with raw counters preserved.
      with open(
          os.path.join(fast_dir, 'results.csv'), 'w', encoding='utf-8') as f:
        f.write(header)
        f.write(
            _row(
                0,
                'ok',
                due=71,
                presented=71,
                ffo=0,
                written=72,
                consumed=72,
                consumed_preroll=41))
        f.write(
            _row(
                1,
                'ok',
                due=70,
                presented=70,
                ffo=0,
                written=72,
                consumed=72,
                consumed_preroll=37))
      with open(
          os.path.join(fast_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 0,
                'host_exit_code': 0,
                'args': {
                    'iterations': 2,
                    'playback_ms': 3000,
                    'min_presented_ratio': 0.5,
                },
            }, f)

      # discover_cells preserves min_presented_ratio.
      _, discovered = summarize.discover_cells(tmp)
      by_name = {c['name']: c for c in discovered}
      self.assertAlmostEqual(by_name['ratio_on']['min_presented_ratio'], 0.5)
      self.assertAlmostEqual(by_name['ratio_off']['min_presented_ratio'], 0.0)
      self.assertAlmostEqual(
          by_name['sony_fast_preroll']['min_presented_ratio'], 0.5)

      summary = summarize.build_summary(None, tmp, stall_ms=1500.0)
      bundles_by_name = {c['name']: c['bundle'] for c in summary['cells']}
      on_bundle = bundles_by_name['ratio_on']
      self.assertEqual(on_bundle['failed_count'], 2)
      self.assertEqual(on_bundle['ok_count'], 8)
      res_on = on_bundle['resource_metrics']
      self.assertEqual(res_on['playback_video_stalled_rows'], 2)
      self.assertEqual(res_on['playback_video_first_frame_only_rows'], 1)
      self.assertEqual(res_on['playback_video_frames_due_total'], 1200)
      self.assertEqual(res_on['playback_video_frames_presented_total'], 984)
      self.assertEqual(res_on['playback_video_samples_written_total'], 2400)
      self.assertEqual(res_on['playback_video_samples_consumed_total'], 1264)
      self.assertEqual(res_on['playback_video_samples_consumed_preroll_total'],
                       292)
      ratio_on = res_on['playback_video_presented_ratio']
      self.assertIsNotNone(ratio_on)
      self.assertEqual(ratio_on['n'], 10)
      self.assertAlmostEqual(ratio_on['min'], 0.0)
      self.assertAlmostEqual(ratio_on['p05'], 0.0)
      self.assertAlmostEqual(ratio_on['p10'], 0.0)
      self.assertAlmostEqual(ratio_on['median'], 1.0)
      self.assertAlmostEqual(ratio_on['p95'], 1.0)
      self.assertAlmostEqual(ratio_on['max'], 1.0)

      off_bundle = bundles_by_name['ratio_off']
      self.assertEqual(off_bundle['failed_count'], 0)
      res_off = off_bundle['resource_metrics']
      self.assertEqual(res_off['playback_video_stalled_rows'], 0)
      self.assertEqual(res_off['playback_video_first_frame_only_rows'], 1)
      self.assertAlmostEqual(res_off['playback_video_presented_ratio']['min'],
                             0.0)
      self.assertAlmostEqual(res_off['playback_video_presented_ratio']['max'],
                             1.0)

      fast_bundle = bundles_by_name['sony_fast_preroll']
      self.assertEqual(fast_bundle['failed_count'], 0)
      res_fast = fast_bundle['resource_metrics']
      self.assertEqual(res_fast['playback_video_stalled_rows'], 0)
      self.assertEqual(res_fast['playback_video_first_frame_only_rows'], 0)
      self.assertEqual(res_fast['playback_video_samples_written_total'], 144)
      self.assertEqual(res_fast['playback_video_samples_consumed_total'], 144)
      self.assertEqual(
          res_fast['playback_video_samples_consumed_preroll_total'], 78)
      self.assertAlmostEqual(res_fast['playback_video_presented_ratio']['min'],
                             1.0)

      md = summarize.render_markdown(summary)
      self.assertIn('#### Video Playback Progress (presented / due)', md)
      self.assertIn('| `ratio_on` | 984 / 1200 |', md)
      self.assertIn('| `ratio_off` | 120 / 240 |', md)
      self.assertIn('| `sony_fast_preroll` | 141 / 141 |', md)
      self.assertIn('| 78 / 144 / 144 |', md)


class StartTriggerAndSurfaceLostSummaryTest(unittest.TestCase):
  """Tests summarizer support for start triggers and surface_lost status."""

  # pylint: disable=protected-access

  def test_matrix_validation_workload_signature_and_resource_metrics(self):
    valid = summarize.validate_matrix([
        {
            'name': 'fg_return',
            'iterations': 3,
            'start_trigger': 'surface',
            'trigger_every': 1,
            'trigger_timeout_ms': 60000,
        },
        {
            'name': 'file_trig',
            'iterations': 2,
            'start_trigger': 'file:/sdcard/Download/go.flag',
        },
    ])
    self.assertEqual(len(valid), 2)
    self.assertNotEqual(
        summarize._workload_signature(valid[0]),
        summarize._workload_signature({
            'name': 'plain',
            'iterations': 3
        }),
    )
    for bad_cell in (
        {
            'name': 'b1',
            'start_trigger': 'invalid'
        },
        {
            'name': 'b2',
            'start_trigger': 'file:rel'
        },
        {
            'name': 'b3',
            'trigger_every': 1
        },
        {
            'name': 'b4',
            'trigger_timeout_ms': 5000
        },
    ):
      with self.assertRaises(ValueError):
        summarize.validate_matrix([bad_cell])

    with tempfile.TemporaryDirectory() as tmp:
      bundle = os.path.join(tmp, 'fg_return')
      os.makedirs(bundle)
      with open(
          os.path.join(bundle, 'results.csv'), 'w', encoding='utf-8') as f:
        f.write(
            'iteration,start_time,start_epoch_ms,video,gap_ms,create_ms,'
            'create_to_initialized_ms,create_to_presenting_ms,seeks_completed,'
            'seek_median_ms,seek_max_ms,destroy_ms,status,error_code,'
            'error_message,rss_kb,rss_peak_kb,end_epoch_ms,trigger_wait_ms,'
            'trigger_to_create_ms,trigger_to_initialized_ms,'
            'trigger_to_presenting_ms\n')
        f.write(
            '0,2026-11-18 02:00:00.000,1000,av1.dmp,,10.0,60.0,120.0,0,,,20.0,'
            'ok,,,45000,50000,2000,8000.0,15.0,75.0,135.0\n')
        f.write(
            '1,2026-11-18 02:00:05.000,6000,av1.dmp,0.0,5.0,,,0,,,0.0,'
            'surface_lost,1,"Video surface is not available now",45000,50000,'
            '6050,5000.0,2.0,,\n')
      with open(os.path.join(bundle, 'logcat.txt'), 'w', encoding='utf-8') as f:
        f.write(
            '11-18 02:00:00.000  999  999 I ActivityManager: Start proc '
            '5000:org.chromium.native_test:test_process/u0a99\n'
            '11-18 02:00:05.001  5000 5001 E starboard: Failed to reinitialize '
            'codec with error: Video surface does not exist.\n')
      with open(
          os.path.join(bundle, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 0,
                'host_exit_code': 0,
                'args': {
                    'iterations': 2,
                    'start_trigger': 'surface',
                    'trigger_every': 1,
                    'trigger_timeout_ms': 60000,
                },
                'csv': {
                    'csv_present': True,
                    'row_count': 2,
                },
            }, f)

      _, discovered = summarize.discover_cells(tmp)
      self.assertEqual(discovered[0]['start_trigger'], 'surface')
      self.assertEqual(discovered[0]['trigger_every'], 1)
      self.assertEqual(discovered[0]['trigger_timeout_ms'], 60000)

      summary = summarize.build_summary(None, tmp, stall_ms=1500.0)
      cell = summary['cells'][0]['bundle']
      self.assertEqual(cell['ok_count'], 1)
      self.assertEqual(cell['expected_stress_count'], 1)
      self.assertEqual(cell['failed_count'], 0)
      self.assertEqual(cell['field_error_count'], 0)
      res = cell['resource_metrics']
      self.assertEqual(res['surface_lost_rows'], 1)
      self.assertEqual(res['trigger_wait_ms']['n'], 2)
      self.assertEqual(res['trigger_wait_ms']['max'], 8000.0)
      self.assertEqual(res['trigger_to_create_ms']['n'], 2)
      self.assertEqual(res['trigger_to_create_ms']['min'], 2.0)
      self.assertEqual(res['trigger_to_initialized_ms']['n'], 1)
      self.assertEqual(res['trigger_to_initialized_ms']['median'], 75.0)
      self.assertEqual(res['trigger_to_presenting_ms']['n'], 1)
      self.assertEqual(res['trigger_to_presenting_ms']['median'], 135.0)

  def test_output_side_media_metrics_columns_summarized_and_rendered(self):
    with tempfile.TemporaryDirectory() as tmp:
      bundle = os.path.join(tmp, 'wide_av1')
      os.makedirs(bundle)
      with open(
          os.path.join(bundle, 'results.csv'), 'w', encoding='utf-8') as f:
        f.write(
            'iteration,start_time,start_epoch_ms,video,gap_ms,create_ms,'
            'create_to_initialized_ms,create_to_presenting_ms,seeks_completed,'
            'seek_median_ms,seek_max_ms,destroy_ms,status,error_code,'
            'error_message,playback_wall_ms,playback_cpu_ms,playback_media_ms,'
            'playback_loops,playback_total_video_frames,'
            'playback_dropped_video_frames,rss_kb,rss_peak_kb,end_epoch_ms,'
            'playback_video_frames_due,playback_video_frames_presented,'
            'playback_video_first_frame_only,playback_video_samples_written,'
            'playback_video_samples_consumed,'
            'playback_video_samples_consumed_preroll,'
            'playback_video_frames_rendered,playback_video_frames_released,'
            'playback_video_frames_dropped_codec,'
            'playback_video_output_latency_n,'
            'playback_video_output_latency_unknown,'
            'playback_video_output_frames,playback_video_output_source\n')
        f.write(
            '0,2026-11-18 02:00:00.000,1000,wide.dmp,,10.0,40.0,90.0,0,,,20.0,'
            'playback_video_stalled,,"video playback stalled '
            '(media_metrics_rendered): output=0 due=223",10000.0,100.0,'
            '9300.0,1,223,0,45000,50000,11000,223,223,1,240,240,35,'
            '0,1,0,4,1,0,media_metrics_rendered\n')
        f.write(
            '1,2026-11-18 02:00:11.000,12000,wide.dmp,0.0,10.0,40.0,90.0,0,,,'
            '20.0,ok,,,10000.0,100.0,9300.0,1,223,0,45000,50000,22000,'
            '223,223,0,240,240,35,215,218,1,218,1,215,'
            'media_metrics_rendered\n')
      with open(
          os.path.join(bundle, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 0,
                'host_exit_code': 1,
                'args': {
                    'iterations': 2,
                    'playback_ms': 10000,
                    'min_presented_ratio': 0.5,
                },
                'csv': {
                    'csv_present': True,
                    'row_count': 2,
                },
            }, f)

      summary = summarize.build_summary(None, tmp, stall_ms=1500.0)
      cell = summary['cells'][0]['bundle']
      self.assertEqual(cell['ok_count'], 1)
      self.assertEqual(cell['failed_count'], 1)
      res = cell['resource_metrics']
      self.assertEqual(res['playback_video_stalled_rows'], 1)
      self.assertEqual(res['playback_video_first_frame_only_rows'], 1)
      self.assertEqual(res['playback_video_frames_rendered_total'], 215)
      self.assertEqual(res['playback_video_frames_released_total'], 219)
      self.assertEqual(res['playback_video_frames_dropped_codec_total'], 1)
      self.assertEqual(res['playback_video_output_latency_n_total'], 222)
      self.assertEqual(res['playback_video_output_latency_unknown_total'], 2)
      self.assertEqual(res['playback_video_output_frames_total'], 215)
      self.assertEqual(res['playback_video_output_due_total'], 446)
      self.assertEqual(res['playback_video_output_ratio']['n'], 2)
      self.assertAlmostEqual(res['playback_video_output_ratio']['min'], 0.0)
      self.assertAlmostEqual(
          res['playback_video_output_ratio']['max'], 215 / 223, places=4)
      self.assertEqual(res['playback_video_output_source_counts'],
                       {'media_metrics_rendered': 2})

      md = summarize.render_markdown(summary)
      self.assertIn('Output / due frames (`source`)', md)
      self.assertIn('215 / 446 (media_metrics_rendered=2)', md)


if __name__ == '__main__':
  unittest.main()
