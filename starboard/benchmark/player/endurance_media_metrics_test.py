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
"""Unit tests for endurance_media_metrics.py."""

import csv
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import endurance_media_metrics as emm  # pylint: disable=wrong-import-position

_BASE_HEADER = (
    'iteration,start_time,start_epoch_ms,video,gap_ms,create_ms,'
    'create_to_initialized_ms,create_to_presenting_ms,seeks_completed,'
    'seek_median_ms,seek_max_ms,destroy_ms,status,error_code,error_message,'
    'playback_dropped_video_frames,end_epoch_ms,playback_video_frames_due,'
    'playback_video_frames_presented,playback_video_first_frame_only,'
    'playback_video_samples_written,playback_video_samples_consumed,'
    'playback_video_samples_consumed_preroll')


def _v2_line(
    index: int,
    ts_local: str,
    uid: int,
    *,
    codec: str = 'c2.mtk.av1.decoder',
    codec_id: str = '1001',
    mode: str = 'video',
    encoder: int = 0,
    rendered=None,
    released=None,
    dropped=None,
    first_render_time_us=None,
    latency_n=None,
    latency_unknown=None,
    lifetime_ms=10300,
) -> str:
  parts = [
      f'android.media.mediacodec.codec={codec}',
      f'android.media.mediacodec.encoder={encoder}',
  ]
  if first_render_time_us is not None:
    parts.append(
        f'android.media.mediacodec.first-render-time-us={first_render_time_us}')
  if dropped is not None:
    parts.append(f'android.media.mediacodec.frames-dropped={dropped}')
  if released is not None:
    parts.append(f'android.media.mediacodec.frames-released={released}')
  if rendered is not None:
    parts.append(f'android.media.mediacodec.frames-rendered={rendered}')
  # Include a realistic histogram containing commas + braces to verify parsing.
  parts.append(
      'android.media.mediacodec.freeze-duration-ms-histogram=0{1,0,0,1}0')
  parts.append(f'android.media.mediacodec.id={codec_id}')
  if latency_n is not None:
    parts.append(f'android.media.mediacodec.latency.n={latency_n}')
  if latency_unknown is not None:
    parts.append(f'android.media.mediacodec.latency.unknown={latency_unknown}')
  if lifetime_ms is not None:
    parts.append(f'android.media.mediacodec.lifetimeMs={lifetime_ms}')
  parts.append(f'android.media.mediacodec.mode={mode}')
  joined = ', '.join(parts)
  return f'  {index}: {{codec, ({ts_local}), ({uid}, 0, {uid}), ({joined})}}'


def _v1_line(
    index: int,
    seq_id: int,
    uid: int,
    epoch_sec: int,
    *,
    codec: str = 'OMX.MTK.VIDEO.DECODER.VP9',
    mode: str = 'video',
    encoder: int = 0,
    latency_n=None,
    latency_unknown=None,
) -> str:
  props = [
      f'android.media.mediacodec.codec={codec}',
      f'android.media.mediacodec.mode={mode}',
      f'android.media.mediacodec.encoder={encoder}',
  ]
  if latency_n is not None:
    props.append(f'android.media.mediacodec.latency.n={latency_n}')
  if latency_unknown is not None:
    props.append(f'android.media.mediacodec.latency.unknown={latency_unknown}')
  joined = ':'.join(props)
  return (f'  {index}: [1:codec:{seq_id}:{uid}::0:1234:1:'
          f'{epoch_sec * 1_000_000_000}:{len(props)}:{joined}:]')


def _read_csv_rows(path: str):
  with open(path, 'r', encoding='utf-8') as f:
    lines = [line for line in f if line.strip() and not line.startswith('#')]
  return list(csv.DictReader(lines))


class EnduranceMediaMetricsTest(unittest.TestCase):

  def test_input_consumed_240_output_0_marks_stalled(self):
    """Core regression: input consumed 240, output 0 -> stalled."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      # UTC timestamps (local == UTC, offset = 0).
      # Iter 0: 2026-11-17 21:03:54.000 -> 21:04:04.400 (10400 ms).
      start_ms = 1794949434000
      end_ms = 1794949444400
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: none\n')
        f.write(_BASE_HEADER + '\n')
        # C++ marked ok because input consumed == 240, due == 223, dropped == 0.
        f.write(
            f'0,2026-11-17 21:03:54.000,{start_ms},wide_2048x1080_24_av1.dmp,'
            f',10.0,40.0,90.0,0,,,25.0,ok,,,0,{end_ms},223,223,0,240,240,35\n')

      before = ('Metrics Summary:\n'
                'Records Discarded: 100 (by Count: 100 by Expiration: 0)\n' +
                _v2_line(
                    1,
                    '11-17 21:00:00.000',
                    10115,
                    codec_id='900',
                    rendered=70,
                    released=72,
                    dropped=0,
                    latency_n=72,
                    latency_unknown=1,
                    lifetime_ms=3200) + '\n')
      # Binder record arrives +15 ms after row end; frames-rendered=0!
      after = ('Metrics Summary:\n'
               'Records Discarded: 100 (by Count: 100 by Expiration: 0)\n' +
               _v2_line(
                   1,
                   '11-17 21:00:00.000',
                   10115,
                   codec_id='900',
                   rendered=70,
                   released=72,
                   dropped=0,
                   latency_n=72,
                   latency_unknown=1,
                   lifetime_ms=3200) + '\n' + _v2_line(
                       2,
                       '11-17 21:04:04.415',
                       10115,
                       codec_id='901',
                       rendered=0,
                       released=1,
                       dropped=0,
                       latency_n=4,
                       latency_unknown=1,
                       lifetime_ms=10300) + '\n')

      summary = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text=before,
          snapshot_texts=[after],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertTrue(summary['available'])
      self.assertTrue(summary['csv_enriched'])
      self.assertEqual(summary['matched_rows'], 1)
      self.assertEqual(summary['rows_marked_stalled'], 1)
      self.assertEqual(summary['output_source_counts'],
                       {'media_metrics_rendered': 1})

      rows = _read_csv_rows(csv_path)
      self.assertEqual(len(rows), 1)
      row = rows[0]
      # Old input-consumption columns are preserved intact.
      self.assertEqual(row['playback_video_frames_due'], '223')
      self.assertEqual(row['playback_video_frames_presented'], '223')
      self.assertEqual(row['playback_video_samples_consumed'], '240')
      # Output-side columns and stall verdict reflect rendered=0.
      self.assertEqual(row['playback_video_frames_rendered'], '0')
      self.assertEqual(row['playback_video_frames_released'], '1')
      self.assertEqual(row['playback_video_output_frames'], '0')
      self.assertEqual(row['playback_video_output_source'],
                       'media_metrics_rendered')
      self.assertEqual(row['playback_video_first_frame_only'], '1')
      self.assertEqual(row['status'], 'playback_video_stalled')
      self.assertIn('output=0', row['error_message'])
      self.assertIn('input_presented=223', row['error_message'])

  def test_zero_output_omitted_keys_marks_stalled(self):
    """Codec without frames-rendered or latency.n counts as output 0."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      start_ms = 1794949434000
      end_ms = 1794949444400
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        f.write(
            f'0,2026-11-17 21:03:54.000,{start_ms},wide_av1.dmp,'
            f',10.0,40.0,90.0,0,,,25.0,ok,,,0,{end_ms},223,223,0,240,240,0\n')

      after = ('Metrics Summary:\n' + _v2_line(
          5,
          '11-17 21:04:04.410',
          10115,
          codec_id='905',
          rendered=None,
          released=None,
          dropped=None,
          latency_n=None,
          latency_unknown=None,
          lifetime_ms=10250) + '\n')

      summary = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text='',
          snapshot_texts=[after],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertEqual(summary['rows_marked_stalled'], 1)
      row = _read_csv_rows(csv_path)[0]
      self.assertEqual(row['status'], 'playback_video_stalled')
      # F14: never synthesize frames_rendered=0 when frames-rendered was absent.
      self.assertEqual(row['playback_video_frames_rendered'], '')
      self.assertEqual(row['playback_video_output_frames'], '0')
      self.assertEqual(row['playback_video_output_source'],
                       'media_metrics_zero_output')
      self.assertEqual(row['playback_video_first_frame_only'], '1')

  def test_partial_silent_degradation_and_binder_delay_join(self):
    """TCL E3a pattern: Binder delay past next iter start still joins iter 0."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      # Simulate PST (-08:00) device local time to verify timezone handling!
      # 2026-11-17 13:03:54.000 PST == 2026-11-17 21:03:54.000 UTC.
      s0 = 1794949434000
      e0 = s0 + 10400
      s1 = e0 + 1  # gap_ms = 0
      e1 = s1 + 10400
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        f.write(f'0,2026-11-17 13:03:54.000,{s0},wide_av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},223,190,0,240,240,35\n')
        f.write(
            f'1,2026-11-17 13:04:04.401,{s1},wide_av1.dmp,0,10,40,90,0,,,25,'
            f'ok,,,0,{e1},223,185,0,240,240,35\n')

      # Iter 0 codec submits 30 ms AFTER iter 0 end (29 ms into iter 1!).
      # Iter 1 codec is healthy (215 rendered).
      after = (
          'Metrics Summary:\n' + _v2_line(
              10,
              '11-17 13:04:04.430',
              10115,
              codec_id='10',
              rendered=58,
              released=60,
              dropped=2,
              latency_n=60,
              latency_unknown=115,
              lifetime_ms=10300) + '\n' + _v2_line(
                  11,
                  '11-17 13:04:14.810',
                  10115,
                  codec_id='11',
                  rendered=215,
                  released=220,
                  dropped=1,
                  latency_n=120,
                  latency_unknown=105,
                  lifetime_ms=10300) + '\n' +
          # Audio codec and another app's video codec must be ignored.
          _v2_line(
              12,
              '11-17 13:04:04.440',
              10115,
              codec='c2.android.aac.decoder',
              codec_id='12',
              mode='audio',
              lifetime_ms=10300) + '\n' + _v2_line(
                  13,
                  '11-17 13:04:04.450',
                  10200,
                  codec='c2.mtk.av1.decoder',
                  codec_id='13',
                  rendered=220,
                  lifetime_ms=10300) + '\n')

      summary = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text='',
          snapshot_texts=[after],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertEqual(summary['other_uid_video_codecs'], 1)
      self.assertEqual(summary['matched_rows'], 2)
      self.assertEqual(summary['rows_marked_stalled'], 1)

      rows = _read_csv_rows(csv_path)
      self.assertEqual(rows[0]['status'], 'playback_video_stalled')
      self.assertEqual(rows[0]['playback_video_frames_rendered'], '58')
      self.assertEqual(rows[0]['playback_video_first_frame_only'], '0')
      self.assertEqual(rows[1]['status'], 'ok')
      self.assertEqual(rows[1]['playback_video_frames_rendered'], '215')

  def test_sony_vp9_fast_preroll_android10_and_android12_stay_ok(self):
    """Sony VP9 3s 24fps fast-preroll (41 preroll + 31 play, 72/71) stays ok."""
    with tempfile.TemporaryDirectory() as tmp:
      # Android 10 (API 29 v1 format): no frames-rendered, only latency.n/unk.
      csv_v1 = os.path.join(tmp, 'results_v1.csv')
      s0_sec = 1794971840
      e0_sec = 1794971844
      with open(csv_v1, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        f.write(
            f'0,2026-11-17 18:17:20.000,{s0_sec * 1000},vp9_24fps.dmp,,10,40,'
            f'90,0,,,25,ok,,,0,{e0_sec * 1000},71,71,0,72,72,41\n')

      v1_after = ('Metrics Summary:\n' + _v1_line(
          8770, 8914, 10004, e0_sec, latency_n=71, latency_unknown=1) + '\n')
      res_v1 = emm.enrich_csv_with_media_metrics(
          csv_path=csv_v1,
          before_text='',
          snapshot_texts=[v1_after],
          target_uid=10004,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res_v1['rows_marked_stalled'], 0)
      row_v1 = _read_csv_rows(csv_v1)[0]
      self.assertEqual(row_v1['status'], 'ok')
      self.assertEqual(row_v1['playback_video_frames_rendered'], '')
      self.assertEqual(row_v1['playback_video_output_latency_n'], '71')
      self.assertEqual(row_v1['playback_video_output_latency_unknown'], '1')
      self.assertEqual(row_v1['playback_video_output_frames'], '72')
      self.assertEqual(row_v1['playback_video_output_source'],
                       'media_metrics_latency')

      # Wedged Android 10 codec (latency.n=5, latency.unknown=1 out of 223 due)
      # MUST still be caught as playback_video_stalled!
      csv_wedged = os.path.join(tmp, 'results_wedged.csv')
      with open(csv_wedged, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        f.write(
            f'0,2026-11-17 18:17:20.000,{s0_sec * 1000},avc_1080p.dmp,,10,40,'
            f'90,0,,,25,ok,,,0,{(s0_sec + 10) * 1000},223,223,0,240,240,20\n')
      v1_wedged = ('Metrics Summary:\n' + _v1_line(
          8773,
          8917,
          10004,
          s0_sec + 10,
          codec='OMX.MTK.VIDEO.DECODER.AVC',
          latency_n=5,
          latency_unknown=1) + '\n')
      res_w = emm.enrich_csv_with_media_metrics(
          csv_path=csv_wedged,
          before_text='',
          snapshot_texts=[v1_wedged],
          target_uid=10004,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res_w['rows_marked_stalled'], 1)
      self.assertEqual(
          _read_csv_rows(csv_wedged)[0]['status'], 'playback_video_stalled')

  def test_decode_to_texture_latency_sum_and_drops(self):
    """decode_to_texture sums latency.n + latency.unknown minus drops."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      s0 = 1794949434000
      e0 = s0 + 15700
      s1 = e0 + 100
      e1 = s1 + 10000
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('# output_mode: decode_to_texture\n')
        f.write(_BASE_HEADER + '\n')
        # Healthy looped decode_to_texture: latency.unknown 225 + 136 = 361.
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},355,355,0,360,360,30\n')
        # Broken decode_to_texture where renderer dropped 140 of 150 decoded.
        f.write(f'1,2026-11-17 21:04:09.800,{s1},av1.dmp,100,10,40,90,0,,,25,'
                f'ok,,,140,{e1},150,150,0,150,150,20\n')

      after = ('Metrics Summary:\n' + _v2_line(
          1,
          '11-17 21:04:09.710',
          10114,
          codec_id='201',
          rendered=None,
          latency_n=136,
          latency_unknown=225,
          lifetime_ms=15650) + '\n' + _v2_line(
              2,
              '11-17 21:04:19.820',
              10114,
              codec_id='202',
              rendered=None,
              latency_n=148,
              latency_unknown=2,
              lifetime_ms=9950) + '\n')
      res = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text='',
          snapshot_texts=[after],
          target_uid=10114,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res['rows_marked_stalled'], 1)
      rows = _read_csv_rows(csv_path)
      self.assertEqual(rows[0]['status'], 'ok')
      self.assertEqual(rows[0]['playback_video_output_frames'], '361')
      self.assertEqual(rows[1]['status'], 'playback_video_stalled')
      self.assertEqual(rows[1]['playback_video_output_frames'], '10')

  def test_holder_excluded_and_overlap_matches_creating_iter(self):
    """Holder span codec is excluded; overlap codecs join creating iteration."""
    with tempfile.TemporaryDirectory() as tmp:
      # Holder mode: 2 main iterations + 1 long-lived holder spanning both.
      csv_h = os.path.join(tmp, 'holder.csv')
      s0 = 1794949434000
      e0 = s0 + 3500
      s1 = e0 + 1
      e1 = s1 + 3500
      with open(csv_h, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: holder\n')
        f.write(_BASE_HEADER + '\n')
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},70,70,0,72,72,20\n')
        f.write(f'1,2026-11-17 21:03:57.501,{s1},av1.dmp,0,10,40,90,0,,,25,'
                f'ok,,,0,{e1},70,70,0,72,72,20\n')

      after_h = (
          'Metrics Summary:\n' + _v2_line(
              1,
              '11-17 21:03:57.490',
              10114,
              codec_id='301',
              rendered=67,
              latency_n=72,
              lifetime_ms=3300) + '\n' + _v2_line(
                  2,
                  '11-17 21:04:01.010',
                  10114,
                  codec_id='302',
                  rendered=66,
                  latency_n=72,
                  lifetime_ms=3300) + '\n' +
          # Long-lived decode_to_texture holder spanning both iterations:
          _v2_line(
              3,
              '11-17 21:04:01.100',
              10114,
              codec_id='303',
              rendered=None,
              latency_n=170,
              lifetime_ms=7050) + '\n')
      res_h = emm.enrich_csv_with_media_metrics(
          csv_path=csv_h,
          before_text='',
          snapshot_texts=[after_h],
          target_uid=10114,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res_h['excluded_holder_codecs'], 1)
      self.assertEqual(res_h['matched_codecs'], 2)
      rows_h = _read_csv_rows(csv_h)
      self.assertEqual(rows_h[0]['playback_video_frames_rendered'], '67')
      self.assertEqual(rows_h[1]['playback_video_frames_rendered'], '66')

      # Overlap mode: player 0 created during iter 0, destroyed 1.2s into iter 1
      csv_o = os.path.join(tmp, 'overlap.csv')
      with open(csv_o, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: overlap\n')
        f.write(_BASE_HEADER + '\n')
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},70,70,0,72,72,20\n')
        f.write(f'1,2026-11-17 21:03:57.501,{s1},av1.dmp,0,10,40,90,0,,,25,'
                f'ok,,,0,{e1},70,70,0,72,72,20\n')

      after_o = (
          'Metrics Summary:\n' +
          # Player 0: created 21:03:54.200, destroyed 21:03:58.700 (life=4500).
          _v2_line(
              1,
              '11-17 21:03:58.700',
              10114,
              codec_id='401',
              rendered=90,
              latency_n=95,
              lifetime_ms=4500) + '\n' +
          # Player 1 (decode_to_texture): 21:03:57.650 -> 21:04:01.000.
          _v2_line(
              2,
              '11-17 21:04:01.000',
              10114,
              codec_id='402',
              rendered=None,
              latency_n=80,
              lifetime_ms=3350) + '\n')
      res_o = emm.enrich_csv_with_media_metrics(
          csv_path=csv_o,
          before_text='',
          snapshot_texts=[after_o],
          target_uid=10114,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res_o['matched_rows'], 2)
      rows_o = _read_csv_rows(csv_o)
      self.assertEqual(rows_o[0]['playback_video_output_source'],
                       'media_metrics_rendered')
      self.assertEqual(rows_o[0]['playback_video_output_frames'], '90')
      self.assertEqual(rows_o[1]['playback_video_output_source'],
                       'media_metrics_latency')
      self.assertEqual(rows_o[1]['playback_video_output_frames'], '80')

  def test_periodic_snapshots_dedup_and_non_ok_preserved(self):
    """Periodic snapshots rescue evicted records; errors stay untouched."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      s0 = 1794949434000
      e0 = s0 + 3500
      s1 = e0 + 1
      e1 = s1 + 3500
      s2 = e1 + 1
      e2 = s2 + 3500
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        # Iter 0: ok in C++, evicted from final dump, captured in periodic snap.
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},72,72,0,72,72,20\n')
        # Iter 1: real playback_error must NOT be overwritten by stall check.
        f.write(f'1,2026-11-17 21:03:57.501,{s1},av1.dmp,0,10,40,90,0,,,25,'
                f'playback_error,1,"OMX error",0,{e1},72,5,0,72,5,5\n')
        # Iter 2: C++ false-positive input stall recovered when rendered=72/72.
        f.write(
            f'2,2026-11-17 21:04:01.002,{s2},av1.dmp,0,10,40,90,0,,,25,'
            f'playback_video_stalled,,"video playback stalled: presented=10",0,'
            f'{e2},72,10,0,72,10,10\n')

      snap_periodic = (
          'Metrics Summary:\n'
          'Records Discarded: 10 (by Count: 10 by Expiration: 0)\n' + _v2_line(
              1,
              '11-17 21:03:57.495',
              10115,
              codec_id='501',
              rendered=1,
              latency_n=2,
              lifetime_ms=3400) + '\n' + _v2_line(
                  2,
                  '11-17 21:04:00.995',
                  10115,
                  codec_id='502',
                  rendered=2,
                  latency_n=2,
                  lifetime_ms=3400) + '\n')
      # Final dump evicted 501, retained 502 (must dedup!), added 503.
      snap_after = ('Metrics Summary:\n'
                    'Records Discarded: 15 (by Count: 15 by Expiration: 0)\n' +
                    _v2_line(
                        2,
                        '11-17 21:04:00.995',
                        10115,
                        codec_id='502',
                        rendered=2,
                        latency_n=2,
                        lifetime_ms=3400) + '\n' + _v2_line(
                            3,
                            '11-17 21:04:04.500',
                            10115,
                            codec_id='503',
                            rendered=72,
                            latency_n=72,
                            lifetime_ms=3400) + '\n')

      res = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text='Records Discarded: 10 (by Count: 10 by Expiration: 0)\n',
          snapshot_texts=[snap_periodic, snap_after],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res['new_video_codecs'], 3)
      self.assertEqual(res['discarded_delta'], 5)
      self.assertEqual(res['rows_marked_stalled'], 1)
      self.assertEqual(res['rows_recovered_ok'], 1)

      rows = _read_csv_rows(csv_path)
      self.assertEqual(rows[0]['status'], 'playback_video_stalled')
      self.assertEqual(rows[0]['playback_video_frames_rendered'], '1')
      self.assertEqual(rows[1]['status'], 'playback_error')
      self.assertEqual(rows[1]['error_code'], '1')
      self.assertEqual(rows[2]['status'], 'ok')
      self.assertEqual(rows[2]['error_message'], '')
      self.assertEqual(rows[2]['playback_video_frames_rendered'], '72')

  def test_unavailable_service_and_min_ratio_zero_and_order_fallback(self):
    """Unavailable service leaves CSV untouched; min_ratio=0 never fails ok."""
    with tempfile.TemporaryDirectory() as tmp:
      # Unavailable service -> no rewrite, csv_enriched=False.
      csv_unavail = os.path.join(tmp, 'unavail.csv')
      with open(csv_unavail, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        f.write('0,2026-11-17 21:03:54.000,1000,av1.dmp,,10,40,90,0,,,25,'
                'ok,,,0,11000,223,223,0,240,240,35\n')
      res_u = emm.enrich_csv_with_media_metrics(
          csv_path=csv_unavail,
          before_text="Can't find service: media.metrics\n",
          snapshot_texts=["Can't find service: media.metrics\n"],
          min_presented_ratio=0.5,
      )
      self.assertFalse(res_u['available'])
      self.assertFalse(res_u['csv_enriched'])
      self.assertEqual(_read_csv_rows(csv_unavail)[0]['status'], 'ok')

      # Order fallback (no start_epoch_ms/end_epoch_ms) + min_ratio=0.
      csv_ord = os.path.join(tmp, 'order.csv')
      with open(csv_ord, 'w', encoding='utf-8') as f:
        f.write('iteration,status,playback_video_frames_due,'
                'playback_video_frames_presented,'
                'playback_video_first_frame_only\n')
        f.write('0,ok,223,223,0\n')
      after_ord = ('Metrics Summary:\n' + _v2_line(
          1,
          '11-17 21:04:04.415',
          10115,
          codec_id='601',
          rendered=0,
          lifetime_ms=10300) + '\n')
      res_o = emm.enrich_csv_with_media_metrics(
          csv_path=csv_ord,
          before_text='',
          snapshot_texts=[after_ord],
          target_uid=10115,
          min_presented_ratio=0.0,
      )
      self.assertEqual(res_o['join_method'], 'order_fallback')
      self.assertEqual(res_o['rows_marked_stalled'], 0)
      row_o = _read_csv_rows(csv_ord)[0]
      # min_presented_ratio=0 populates output columns without changing status.
      self.assertEqual(row_o['status'], 'ok')
      self.assertEqual(row_o['playback_video_frames_rendered'], '0')
      self.assertEqual(row_o['playback_video_output_frames'], '0')
      self.assertEqual(row_o['playback_video_first_frame_only'], '1')

  def test_f1_unconfigured_pre_configure_stub_ignored_and_falls_back(self):
    """F1: pre-configure OMX stub must not trigger media_metrics_zero_output."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      s0 = 1794949434000
      e0 = s0 + 60000
      s1 = e0 + 1
      e1 = s1 + 60000
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},1435,1435,0,1440,1440,30\n')
        f.write(f'1,2026-11-17 21:04:54.001,{s1},av1.dmp,0,10,40,90,0,,,25,'
                f'ok,,,0,{e1},1435,1435,0,1440,1440,30\n')

      # Iter 0 has stub + real playback codec; iter 1 was killed before async
      # release so ONLY its 12 ms unconfigured stub appears in media.metrics.
      stub_0 = (
          '  1: {codec, (11-17 21:03:54.050), (10033, 0, 10033), '
          '(android.media.mediacodec.codec=OMX.amlogic.av1.decoder.awesome2, '
          'android.media.mediacodec.lifetimeMs=13, '
          'android.media.mediacodec.low-latency.first-frame=-1, '
          'android.media.mediacodec.mode=video, '
          'android.media.mediacodec.secure=0)}\n')
      stub_1 = (
          '  3: {codec, (11-17 21:04:54.050), (10033, 0, 10033), '
          '(android.media.mediacodec.codec=OMX.amlogic.av1.decoder.awesome2, '
          'android.media.mediacodec.lifetimeMs=12, '
          'android.media.mediacodec.low-latency.first-frame=-1, '
          'android.media.mediacodec.mode=video, '
          'android.media.mediacodec.secure=0)}\n')
      after = ('Metrics Summary:\n' + stub_0 + _v2_line(
          2,
          '11-17 21:04:54.010',
          10033,
          codec_id='100',
          rendered=None,
          latency_n=1440,
          latency_unknown=3,
          lifetime_ms=59900) + '\n' + stub_1)

      res = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text='',
          snapshot_texts=[after],
          target_uid=10033,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res['stub_video_codecs_ignored'], 2)
      self.assertEqual(res['rows_marked_stalled'], 0)
      self.assertEqual(res['fallback_rows_total'], 1)
      rows = _read_csv_rows(csv_path)
      self.assertEqual(rows[0]['status'], 'ok')
      self.assertEqual(rows[0]['playback_video_output_source'],
                       'media_metrics_latency')
      self.assertEqual(rows[1]['status'], 'ok')
      self.assertEqual(rows[1]['playback_video_output_frames'], '')
      self.assertEqual(rows[1]['playback_video_output_source'],
                       'input_consumed_fallback')

      # Stubs must also not misalign order_fallback.
      csv_ord = os.path.join(tmp, 'ord.csv')
      with open(csv_ord, 'w', encoding='utf-8') as f:
        f.write('iteration,status,playback_video_frames_due,'
                'playback_video_frames_presented\n')
        f.write('0,ok,1435,1435\n')
      res_ord = emm.enrich_csv_with_media_metrics(
          csv_path=csv_ord,
          before_text='',
          snapshot_texts=[after],
          target_uid=10033,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res_ord['join_method'], 'order_fallback')
      self.assertEqual(res_ord['rows_marked_stalled'], 0)
      self.assertEqual(
          _read_csv_rows(csv_ord)[0]['playback_video_output_frames'], '1443')

  def test_f2_v1_join_does_not_steal_multi_codec_end_record(self):
    """F2: Android 9/10 v1 multi-codec iteration keeps its own end codec."""
    # Modeled on sony_atv3/part4/wedge_char/wedge_avc_1080p_10s (3 codecs/iter).
    auth = [
        (0, {
            'iteration': '0',
            'status': 'ok',
            'video': 'avc.dmp',
            'start_epoch_ms': '1794971815341',
            'end_epoch_ms': '1794971826693',
        }),
        (1, {
            'iteration': '1',
            'status': 'ok',
            'video': 'avc.dmp',
            'start_epoch_ms': '1794971826694',
            'end_epoch_ms': '1794971837801',
        }),
        (2, {
            'iteration': '2',
            'status': 'ok',
            'video': 'avc.dmp',
            'start_epoch_ms': '1794971837801',
            'end_epoch_ms': '1794971848887',
        }),
    ]
    v1_dump = 'Metrics Summary:\n' + '\n'.join([
        _v1_line(1, 10, 10004, 1794971819, latency_n=5, latency_unknown=1),
        _v1_line(2, 11, 10004, 1794971823, latency_n=5, latency_unknown=1),
        _v1_line(3, 12, 10004, 1794971827, latency_n=4, latency_unknown=1),
        _v1_line(4, 13, 10004, 1794971830, latency_n=5, latency_unknown=1),
        _v1_line(5, 14, 10004, 1794971834, latency_n=5, latency_unknown=1),
        _v1_line(6, 15, 10004, 1794971838, latency_n=4, latency_unknown=1),
        _v1_line(7, 16, 10004, 1794971842, latency_n=5, latency_unknown=1),
        _v1_line(8, 17, 10004, 1794971845, latency_n=5, latency_unknown=1),
        _v1_line(9, 18, 10004, 1794971849, latency_n=4, latency_unknown=1),
    ]) + '\n'
    recs, _ = emm.collect_new_video_codec_records(
        '', [v1_dump], target_uid=10004)
    matched, _ = emm.join_video_codecs_to_rows(recs, auth)
    self.assertEqual([c['epoch_ms'] for c in matched[0]],
                     [1794971819000, 1794971823000, 1794971827000])
    self.assertEqual([c['epoch_ms'] for c in matched[1]],
                     [1794971830000, 1794971834000, 1794971838000])
    self.assertEqual([c['epoch_ms'] for c in matched[2]],
                     [1794971842000, 1794971845000, 1794971849000])

    # Fast <1s iterations in the same 1s bucket still tie-break 1:1.
    fast_auth = [
        (0, {
            'iteration': '0',
            'status': 'ok',
            'video': 'avc.dmp',
            'start_epoch_ms': '1794971900100',
            'end_epoch_ms': '1794971900400',
        }),
        (1, {
            'iteration': '1',
            'status': 'ok',
            'video': 'avc.dmp',
            'start_epoch_ms': '1794971900401',
            'end_epoch_ms': '1794971900700',
        }),
    ]
    fast_dump = ('Metrics Summary:\n' +
                 _v1_line(1, 20, 10004, 1794971900, latency_n=10) + '\n' +
                 _v1_line(2, 21, 10004, 1794971900, latency_n=12) + '\n')
    fast_recs, _ = emm.collect_new_video_codec_records(
        '', [fast_dump], target_uid=10004)
    fast_m, _ = emm.join_video_codecs_to_rows(fast_recs, fast_auth)
    self.assertEqual(len(fast_m[0]), 1)
    self.assertEqual(len(fast_m[1]), 1)

  def test_f3_and_f9_v2_pkg_name_tuple_negative_pid_and_multi_user_uid(self):
    """F3+F9: non-numeric pkgName, pid=-1, and secondary-user UID match."""
    dump = ('Metrics Summary:\n'
            '  4: {codec, (11-17 20:20:53.327), (com.netflix.ninja, 0, 10077), '
            '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
            'android.media.mediacodec.encoder=0, '
            'android.media.mediacodec.frames-rendered=100, '
            'android.media.mediacodec.id=1, '
            'android.media.mediacodec.lifetimeMs=3000, '
            'android.media.mediacodec.mode=video)}\n'
            '  5: {codec, (11-17 20:20:57.100), '
            '(org.chromium.native_test, -1, 1010115), '
            '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
            'android.media.mediacodec.encoder=0, '
            'android.media.mediacodec.frames-rendered=72, '
            'android.media.mediacodec.id=2, '
            'android.media.mediacodec.lifetimeMs=3200, '
            'android.media.mediacodec.mode=video)}\n')
    # Base appId 10115 from dumpsys package matches secondary-user UID 1010115
    # and rejects Netflix UID 10077.
    recs, stats = emm.collect_new_video_codec_records(
        '', [dump], target_uid=10115)
    self.assertEqual(stats['other_uid_video_codecs'], 1)
    self.assertEqual(len(recs), 1)
    self.assertEqual(recs[0]['uid'], 1010115)
    self.assertEqual(recs[0]['pid'], -1)
    self.assertEqual(recs[0]['pkg'], 'org.chromium.native_test')
    self.assertEqual(recs[0]['frames_rendered'], 72)

  def test_f4_holder_span_without_1_5x_gate_and_ambiguous_fallback(self):
    """F4: boundary holder excluded; inseparable single iter falls back."""
    with tempfile.TemporaryDirectory() as tmp:
      # Part A: Mi Stick holder pattern where iter 1 is 7.7s and holder is 9.1s
      # (< 1.5 * 7.7s), plus iter 1 has an extra single-iter holder codec.
      csv_p = os.path.join(tmp, 'holder_span.csv')
      s0 = 1794949434000
      e0 = s0 + 4800
      s1 = e0 + 1
      e1 = s1 + 7700
      with open(csv_p, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: holder\n')
        f.write(_BASE_HEADER + '\n')
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},70,70,0,72,72,20\n')
        f.write(f'1,2026-11-17 21:03:58.801,{s1},av1.dmp,0,10,40,90,0,,,25,'
                f'ok,,,0,{e1},70,70,0,72,72,20\n')
      after = (
          'Metrics Summary:\n'
          # Iter 0 main (no frames-rendered, Android 11):
          + _v2_line(
              1,
              '11-17 21:03:58.790',
              10033,
              codec_id='1',
              rendered=None,
              latency_n=74,
              lifetime_ms=4100) + '\n'
          # Holder spanning iter 0 + iter 1 (life=9123 < 1.5*7700):
          + _v2_line(
              2,
              '11-17 21:04:03.300',
              10033,
              codec_id='2',
              rendered=None,
              latency_n=119,
              lifetime_ms=9123) + '\n'
          # Iter 1 main:
          + _v2_line(
              3,
              '11-17 21:04:06.450',
              10033,
              codec_id='3',
              rendered=None,
              latency_n=75,
              lifetime_ms=7400) + '\n')
      res = emm.enrich_csv_with_media_metrics(
          csv_path=csv_p,
          before_text='',
          snapshot_texts=[after],
          target_uid=10033,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res['excluded_holder_codecs'], 1)
      self.assertEqual(res['matched_codecs'], 2)
      rows = _read_csv_rows(csv_p)
      self.assertEqual(rows[0]['playback_video_output_frames'], '74')
      self.assertEqual(rows[1]['playback_video_output_frames'], '75')

      # Part B: 1-iteration holder run where frozen punch_out main omitted
      # frames-rendered alongside healthy holder -> must fall back, NOT sum!
      csv_1 = os.path.join(tmp, 'holder_1iter.csv')
      with open(csv_1, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: holder\n')
        f.write(_BASE_HEADER + '\n')
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},119,119,0,120,120,20\n')
      after_1 = (
          'Metrics Summary:\n'
          # Frozen main (configured, no frames-rendered, no latency.n):
          + _v2_line(
              1,
              '11-17 21:03:58.750',
              10115,
              codec_id='10',
              rendered=None,
              latency_n=None,
              lifetime_ms=4600) + '\n'
          # Healthy holder (no frames-rendered, latency.n=129):
          + _v2_line(
              2,
              '11-17 21:03:58.800',
              10115,
              codec_id='11',
              rendered=None,
              latency_n=129,
              lifetime_ms=4650) + '\n')
      res_1 = emm.enrich_csv_with_media_metrics(
          csv_path=csv_1,
          before_text='',
          snapshot_texts=[after_1],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res_1['ambiguous_holder_rows'], 1)
      self.assertEqual(res_1['fallback_rows_ambiguous_holder'], 1)
      self.assertEqual(res_1['fallback_rows_possible_eviction'], 0)
      row_1 = _read_csv_rows(csv_1)[0]
      self.assertEqual(row_1['playback_video_output_frames'], '')
      self.assertEqual(row_1['playback_video_output_source'],
                       'input_consumed_fallback')

  def test_f6_recovery_does_not_wipe_holder_or_load_error(self):
    """F6: recovery only clears pure input-heuristic video stall rows."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      s0 = 1794949434000
      e0 = s0 + 3400
      s1 = e0 + 1
      e1 = s1 + 3400
      s2 = e1 + 1
      e2 = s2 + 3400
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        # Iter 0: pure input-heuristic stall -> recovers to ok.
        f.write(
            f'0,2026-11-17 21:03:54.000,{s0},vp9.dmp,,10,40,90,0,,,25,'
            f'playback_video_stalled,,"video playback stalled: presented=31 '
            f'due=71",0,{e0},71,31,0,72,31,31\n')
        # Iter 1: stall combined with [holder] error (no error_code) -> KEEP!
        f.write(
            f'1,2026-11-17 21:03:57.401,{s1},vp9.dmp,0,10,40,90,0,,,25,'
            f'playback_video_stalled,,"[main] video playback stalled: '
            f'presented=31 due=71; [holder] presenting failed",0,{e1},71,31,'
            f'0,72,31,31\n')
        # Iter 2: stall combined with deferred load failure -> KEEP!
        f.write(
            f'2,2026-11-17 21:04:00.802,{s2},vp9.dmp,0,10,40,90,0,,,25,'
            f'playback_video_stalled,,"failed to load clip.dmp",0,{e2},71,31,'
            f'0,72,31,31\n')

      after = ('Metrics Summary:\n' + _v2_line(
          1,
          '11-17 21:03:57.410',
          10115,
          codec_id='1',
          rendered=72,
          lifetime_ms=3300) + '\n' + _v2_line(
              2,
              '11-17 21:04:00.810',
              10115,
              codec_id='2',
              rendered=72,
              lifetime_ms=3300) + '\n' + _v2_line(
                  3,
                  '11-17 21:04:04.210',
                  10115,
                  codec_id='3',
                  rendered=72,
                  lifetime_ms=3300) + '\n')
      res = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text='',
          snapshot_texts=[after],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res['rows_recovered_ok'], 1)
      rows = _read_csv_rows(csv_path)
      self.assertEqual(rows[0]['status'], 'ok')
      self.assertEqual(rows[0]['error_message'], '')
      self.assertEqual(rows[1]['status'], 'playback_video_stalled')
      self.assertIn('[holder] presenting failed', rows[1]['error_message'])
      self.assertEqual(rows[2]['status'], 'playback_video_stalled')
      self.assertIn('failed to load clip.dmp', rows[2]['error_message'])

  def test_f7_eviction_fallback_count_reported(self):
    """F7: unmatched playback rows with discarded_delta > 0 count eviction."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      s0 = 1794949434000
      e0 = s0 + 3400
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write(_BASE_HEADER + '\n')
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},71,71,0,72,72,20\n')
      before = ('Metrics Summary:\n'
                'Accepted: 2000\n'
                'Records Discarded: 0 (by Count: 0 by Expiration: 0)\n')
      after = ('Metrics Summary:\n'
               'Accepted: 4500\n'
               'Records Discarded: 2500 (by Count: 2500 by Expiration: 0)\n')
      res = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text=before,
          snapshot_texts=[after],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertEqual(res['accepted_delta'], 2500)
      self.assertEqual(res['discarded_delta'], 2500)
      self.assertEqual(res['fallback_rows_total'], 1)
      self.assertEqual(res['fallback_rows_possible_eviction'], 1)

  def test_kirkwood_unsupported_frames_rendered_uses_frames_released(self):
    """Real kirkwood (MT8696 API 34) records with rendered=0 stay ok."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      # Real timestamps/counts from validate_f11_kirkwood (PST -08:00):
      # 4 healthy 3s 24fps AV1 punch_out iterations.
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: none\n')
        f.write(_BASE_HEADER + '\n')
        f.write('0,2026-11-17 22:31:58.423,1794983518423,'
                'vertical_1080p_24_fps_399_av1.dmp,,2.6,82.0,460.8,0,,,103.8,'
                'ok,,,0,1794983521988,73,73,0,240,90,17\n')
        f.write('1,2026-11-17 22:32:01.989,1794983521989,'
                'vertical_1080p_24_fps_399_av1.dmp,0.8,5.7,13.4,289.0,0,,,70.3,'
                'ok,,,0,1794983525349,72,72,0,240,89,17\n')
        f.write('2,2026-11-17 22:32:05.351,1794983525351,'
                'vertical_1080p_24_fps_399_av1.dmp,2.4,3.2,14.1,315.6,0,,,85.7,'
                'ok,,,0,1794983528754,72,72,0,240,89,16\n')
        f.write('3,2026-11-17 22:32:08.755,1794983528755,'
                'vertical_1080p_24_fps_399_av1.dmp,2.2,4.2,13.1,281.7,0,,,81.5,'
                'ok,,,0,1794983532119,72,72,0,240,89,17\n')

      # Historical kirkwood records (before) + 4 new AV1 records (after):
      # frames-rendered=0 and first-render-time-us=0 everywhere while
      # frames-released tracks due (75/75/74/74).
      before = (
          'Since Boot: Submissions: 51500 Accepted: 51495\n'
          'Records Discarded: 49495 (by Count: 49179 by Expiration: 316)\n'
          '  1823: {codec, (11-17 18:31:27.605), (10083, 0, 10083), '
          '(android.media.mediacodec.codec=c2.mtk.vp9.decoder, '
          'android.media.mediacodec.encoder=0, '
          'android.media.mediacodec.first-render-time-us=0, '
          'android.media.mediacodec.frames-dropped=0, '
          'android.media.mediacodec.frames-released=298, '
          'android.media.mediacodec.frames-rendered=0, '
          'android.media.mediacodec.height=1080, '
          'android.media.mediacodec.id=-68629763459121152, '
          'android.media.mediacodec.latency.n=308, '
          'android.media.mediacodec.latency.unknown=1, '
          'android.media.mediacodec.lifetimeMs=12375, '
          'android.media.mediacodec.mime=video/x-vnd.on2.vp9, '
          'android.media.mediacodec.mode=video, '
          'android.media.mediacodec.width=1920)}\n'
          '  1839: {codec, (11-17 18:31:39.979), (10083, 0, 10083), '
          '(android.media.mediacodec.codec=c2.mtk.vp9.decoder, '
          'android.media.mediacodec.encoder=0, '
          'android.media.mediacodec.first-render-time-us=0, '
          'android.media.mediacodec.frames-dropped=0, '
          'android.media.mediacodec.frames-released=297, '
          'android.media.mediacodec.frames-rendered=0, '
          'android.media.mediacodec.height=1080, '
          'android.media.mediacodec.id=-68629763459121150, '
          'android.media.mediacodec.latency.n=307, '
          'android.media.mediacodec.latency.unknown=1, '
          'android.media.mediacodec.lifetimeMs=12316, '
          'android.media.mediacodec.mime=video/x-vnd.on2.vp9, '
          'android.media.mediacodec.mode=video, '
          'android.media.mediacodec.width=1920)}\n')
      after = (
          before + '  1948: {codec, (11-17 22:32:01.983), (10083, 0, 10083), '
          '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
          'android.media.mediacodec.encoder=0, '
          'android.media.mediacodec.first-render-time-us=0, '
          'android.media.mediacodec.frames-dropped=0, '
          'android.media.mediacodec.frames-released=75, '
          'android.media.mediacodec.frames-rendered=0, '
          'android.media.mediacodec.height=1920, '
          'android.media.mediacodec.id=5757619800222203905, '
          'android.media.mediacodec.latency.n=81, '
          'android.media.mediacodec.latency.unknown=1, '
          'android.media.mediacodec.lifetimeMs=3321, '
          'android.media.mediacodec.mime=video/av01, '
          'android.media.mediacodec.mode=video, '
          'android.media.mediacodec.width=1080)}\n'
          '  1965: {codec, (11-17 22:32:05.366), (10083, 0, 10083), '
          '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
          'android.media.mediacodec.encoder=0, '
          'android.media.mediacodec.first-render-time-us=0, '
          'android.media.mediacodec.frames-dropped=0, '
          'android.media.mediacodec.frames-released=75, '
          'android.media.mediacodec.frames-rendered=0, '
          'android.media.mediacodec.height=1920, '
          'android.media.mediacodec.id=5757619800222203907, '
          'android.media.mediacodec.latency.n=81, '
          'android.media.mediacodec.latency.unknown=1, '
          'android.media.mediacodec.lifetimeMs=3272, '
          'android.media.mediacodec.mime=video/av01, '
          'android.media.mediacodec.mode=video, '
          'android.media.mediacodec.width=1080)}\n'
          '  1981: {codec, (11-17 22:32:08.754), (10083, 0, 10083), '
          '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
          'android.media.mediacodec.encoder=0, '
          'android.media.mediacodec.first-render-time-us=0, '
          'android.media.mediacodec.frames-dropped=0, '
          'android.media.mediacodec.frames-released=74, '
          'android.media.mediacodec.frames-rendered=0, '
          'android.media.mediacodec.height=1920, '
          'android.media.mediacodec.id=5757619800222203909, '
          'android.media.mediacodec.latency.n=80, '
          'android.media.mediacodec.latency.unknown=1, '
          'android.media.mediacodec.lifetimeMs=3277, '
          'android.media.mediacodec.mime=video/av01, '
          'android.media.mediacodec.mode=video, '
          'android.media.mediacodec.width=1080)}\n'
          '  1997: {codec, (11-17 22:32:12.123), (10083, 0, 10083), '
          '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
          'android.media.mediacodec.encoder=0, '
          'android.media.mediacodec.first-render-time-us=0, '
          'android.media.mediacodec.frames-dropped=0, '
          'android.media.mediacodec.frames-released=74, '
          'android.media.mediacodec.frames-rendered=0, '
          'android.media.mediacodec.height=1920, '
          'android.media.mediacodec.id=5757619800222203911, '
          'android.media.mediacodec.latency.n=80, '
          'android.media.mediacodec.latency.unknown=1, '
          'android.media.mediacodec.lifetimeMs=3264, '
          'android.media.mediacodec.mime=video/av01, '
          'android.media.mediacodec.mode=video, '
          'android.media.mediacodec.width=1080)}\n')

      res = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text=before,
          snapshot_texts=[after],
          target_uid=10083,
          min_presented_ratio=0.5,
      )
      self.assertTrue(res['available'])
      self.assertFalse(res['frames_rendered_supported'])
      self.assertTrue(res['frames_rendered_field_present'])
      self.assertEqual(res['frames_rendered_probe_records'], 6)
      self.assertEqual(res['frames_rendered_positive_records'], 0)
      self.assertEqual(res['matched_rows'], 4)
      self.assertEqual(res['rows_marked_stalled'], 0)
      self.assertEqual(res['output_source_counts'],
                       {'media_metrics_released': 4})

      rows = _read_csv_rows(csv_path)
      self.assertEqual(len(rows), 4)
      for row, expected_rel in zip(rows, ('75', '75', '74', '74')):
        self.assertEqual(row['status'], 'ok')
        self.assertEqual(row['playback_video_first_frame_only'], '0')
        self.assertEqual(row['playback_video_frames_rendered'], '0')
        self.assertEqual(row['playback_video_frames_released'], expected_rel)
        self.assertEqual(row['playback_video_output_frames'], expected_rel)
        self.assertEqual(row['playback_video_output_source'],
                         'media_metrics_released')

      # Also verify re-enriching a bundle previously marked stalled by
      # media_metrics_rendered (as in validate_f11_kirkwood) recovers 4/4 ok
      # and resets playback_video_first_frame_only back to 0.
      stale_csv = os.path.join(tmp, 'stale.csv')
      with open(stale_csv, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: none\n')
        f.write(_BASE_HEADER + '\n')
        f.write('0,2026-11-17 22:31:58.423,1794983518423,'
                'vertical_1080p_24_fps_399_av1.dmp,,2.6,82.0,460.8,0,,,103.8,'
                'playback_video_stalled,,"video playback stalled '
                '(media_metrics_rendered): output=0 due=73 ratio=0.000 < '
                'min_presented_ratio=0.500 (rendered=0 released=75 '
                'first_frame_only=1)",0,1794983521988,73,73,1,240,90,17\n')
      res_re = emm.enrich_csv_with_media_metrics(
          csv_path=stale_csv,
          before_text=before,
          snapshot_texts=[after],
          target_uid=10083,
          min_presented_ratio=0.5,
      )
      self.assertFalse(res_re['frames_rendered_supported'])
      self.assertEqual(res_re['rows_recovered_ok'], 1)
      re_row = _read_csv_rows(stale_csv)[0]
      self.assertEqual(re_row['status'], 'ok')
      self.assertEqual(re_row['error_message'], '')
      self.assertEqual(re_row['playback_video_first_frame_only'], '0')
      self.assertEqual(re_row['playback_video_output_source'],
                       'media_metrics_released')

  def test_per_record_unreported_rendered_guard_and_released_catches_stalls(
      self):
    """Per-record fallback saves healthy codec; released catches stalls."""
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      s0 = 1794949434000
      e0 = s0 + 3400
      s1 = e0 + 1
      e1 = s1 + 10400
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: none\n')
        f.write(_BASE_HEADER + '\n')
        # Iter 0: healthy HW codec with frames-rendered=0, first-render-time=0,
        # frames-released=75 vs due=73 on a dump where another app reported >0.
        f.write(f'0,2026-11-17 21:03:54.000,{s0},av1.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},73,73,0,240,90,17\n')
        # Iter 1: genuine TCL-style wide AV1 silent degradation (latency=183
        # but frames-released=58, frames-rendered=0, first-render-time=0).
        f.write(f'1,2026-11-17 21:03:57.401,{s1},wide.dmp,0,10,40,90,0,,,25,'
                f'ok,,,0,{e1},223,180,0,240,240,35\n')

      # Another UID's SW codec proves frames_rendered_supported=True.
      before = ('Metrics Summary:\n' + _v2_line(
          1,
          '11-17 21:00:00.000',
          10999,
          codec='c2.android.avc.decoder',
          codec_id='other-1',
          rendered=90,
          released=92,
          dropped=0,
          first_render_time_us=123456789,
          latency_n=92,
          latency_unknown=1,
          lifetime_ms=3500) + '\n')
      after = (
          before + _v2_line(
              2,
              '11-17 21:03:57.405',
              10115,
              codec='c2.mtk.av1.decoder',
              codec_id='t-0',
              rendered=0,
              released=75,
              dropped=0,
              first_render_time_us=0,
              latency_n=81,
              latency_unknown=1,
              lifetime_ms=3300) + '\n' + _v2_line(
                  3,
                  '11-17 21:04:07.810',
                  10115,
                  codec='c2.mtk.av1.decoder',
                  codec_id='t-1',
                  rendered=0,
                  released=1,
                  dropped=0,
                  first_render_time_us=0,
                  latency_n=183,
                  latency_unknown=0,
                  lifetime_ms=10300) + '\n')

      res = emm.enrich_csv_with_media_metrics(
          csv_path=csv_path,
          before_text=before,
          snapshot_texts=[after],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertTrue(res['frames_rendered_supported'])
      self.assertEqual(res['rows_marked_stalled'], 1)
      rows = _read_csv_rows(csv_path)
      # Iter 0 saved by per-record guard -> media_metrics_released, ok, ffo=0.
      self.assertEqual(rows[0]['status'], 'ok')
      self.assertEqual(rows[0]['playback_video_output_source'],
                       'media_metrics_released')
      self.assertEqual(rows[0]['playback_video_output_frames'], '75')
      self.assertEqual(rows[0]['playback_video_first_frame_only'], '0')
      # Iter 1 genuinely frozen (released=1 << due=223) -> still stalled!
      self.assertEqual(rows[1]['status'], 'playback_video_stalled')
      self.assertEqual(rows[1]['playback_video_output_source'],
                       'media_metrics_rendered')
      self.assertEqual(rows[1]['playback_video_output_frames'], '0')
      self.assertEqual(rows[1]['playback_video_first_frame_only'], '1')

      # Also verify degraded release count (58/223, latency=183) is still
      # caught as stalled when frames_rendered_supported=False.
      csv_unsup = os.path.join(tmp, 'unsup.csv')
      with open(csv_unsup, 'w', encoding='utf-8') as f:
        f.write('# output_mode: punch_out\n# concurrent_mode: none\n')
        f.write(_BASE_HEADER + '\n')
        f.write(f'0,2026-11-17 21:03:54.000,{s0},wide.dmp,,10,40,90,0,,,25,'
                f'ok,,,0,{e0},223,180,0,240,240,35\n')
      after_unsup = ('Metrics Summary:\n' + _v2_line(
          4,
          '11-17 21:03:57.405',
          10115,
          codec='c2.mtk.av1.decoder',
          codec_id='u-0',
          rendered=0,
          released=58,
          dropped=0,
          first_render_time_us=0,
          latency_n=183,
          latency_unknown=0,
          lifetime_ms=3300) + '\n')
      res_u = emm.enrich_csv_with_media_metrics(
          csv_path=csv_unsup,
          before_text='',
          snapshot_texts=[after_unsup],
          target_uid=10115,
          min_presented_ratio=0.5,
      )
      self.assertFalse(res_u['frames_rendered_supported'])
      self.assertEqual(res_u['rows_marked_stalled'], 1)
      row_u = _read_csv_rows(csv_unsup)[0]
      self.assertEqual(row_u['status'], 'playback_video_stalled')
      self.assertEqual(row_u['playback_video_output_source'],
                       'media_metrics_released')
      self.assertEqual(row_u['playback_video_output_frames'], '58')
      self.assertEqual(row_u['playback_video_first_frame_only'], '0')


if __name__ == '__main__':
  unittest.main()
