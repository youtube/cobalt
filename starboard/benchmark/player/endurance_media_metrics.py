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
"""Parses `dumpsys media.metrics` video codec output counts for endurance runs.

Without modifying Starboard production code, `SbPlayerGetInfo` only exposes an
input-write frame counter (`total_video_frames`) and a dropped-frame counter
that stays 0 when a hardware decoder silently freezes. On Android,
`dumpsys media.metrics` records per-`MediaCodec` output-side telemetry when
each codec is released:

  * Android 12+ (API 31+) punch-out video decoders emit
    `android.media.mediacodec.frames-rendered`, `frames-released`, and
    `frames-dropped`, plus `latency.n` / `latency.unknown`.
  * Android 10-11 (API 29-30) and `decode_to_texture` (`SurfaceTexture`)
    decoders omit `frames-rendered` and emit `latency.n` + `latency.unknown`,
    whose sum is the count of decoded output buffers dequeued from MediaCodec.

Used by `run_android_endurance.py` to join new video codec records to
`results.csv` rows, populate trailing output-side CSV columns, and re-evaluate
`--min-presented-ratio` using the output-side measure when available. Can also
be run standalone on a bundle directory for inspection:

  python3 endurance_media_metrics.py BUNDLE_DIR [--uid UID] [--min-ratio 0.5]
"""

import argparse
import csv
import datetime
import glob
import json
import os
import re
import sys
from typing import Any, Dict, List, Optional, Sequence, Set, Tuple

# Trailing columns appended to results.csv (columns 52..58). Kept strictly
# after all existing columns so pre-existing parsers continue to work.
MEDIA_METRICS_COLUMNS = (
    'playback_video_frames_rendered',
    'playback_video_frames_released',
    'playback_video_frames_dropped_codec',
    'playback_video_output_latency_n',
    'playback_video_output_latency_unknown',
    'playback_video_output_frames',
    'playback_video_output_source',
)

MEDIA_METRICS_NUMERIC_COLUMNS = (
    'playback_video_frames_rendered',
    'playback_video_frames_released',
    'playback_video_frames_dropped_codec',
    'playback_video_output_latency_n',
    'playback_video_output_latency_unknown',
    'playback_video_output_frames',
)

# Android 11+ (API 30+):
#   1999: {codec, (11-17 21:05:41.345), (10115, 0, 10115), (android.media....)}
#   4: {codec, (11-17 20:20:53.327), (com.netflix.ninja, 0, 10077), (...)}
_V2_CODEC_RE = re.compile(
    r'^\s*(\d+):\s*\{codec,\s*\((\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\),\s*'
    r'\(([^,)]+),\s*(-?\d+),\s*(\d+)\),\s*\((.*)\)\s*\}\s*$')

# Android 9/10 (API 28/29):
#   8773: [1:codec:8917:10004::0:19181:1:1794971845000000000:15:android...:]
_V1_CODEC_RE = re.compile(
    r'^\s*(\d+):\s*\[(\d+):codec:(\d+):(\d+):([^:]*):(\d+):(\d+):(\d+):'
    r'(\d+):(\d+):(.*)\]\s*$')

_V2_KV_RE = re.compile(
    r'android\.media\.mediacodec\.([A-Za-z0-9._-]+)=([^,)]*)')
_V1_KV_RE = re.compile(r'android\.media\.mediacodec\.([A-Za-z0-9._-]+)=([^:]*)')
_DISCARDED_RE = re.compile(
    r'Records Discarded:\s*(\d+)\s*'
    r'(?:\(by Count:\s*(\d+)\s+by Expiration:\s*(\d+)\))?')
_ACCEPTED_RE = re.compile(r'\bAccepted:\s*(\d+)\b')

# Pre-configure MediaCodec stubs on Android 9-12 OMX devices emit only
# {codec, lifetimeMs, low-latency.*, mode=video, secure=0} without any
# post-configure attribute. Require at least one configured/output/error key.
_CONFIGURED_VIDEO_KEYS = frozenset((
    'width',
    'height',
    'mime',
    'encoder',
    'frames-rendered',
    'frames-released',
    'frames-dropped',
    'latency.n',
    'latency.unknown',
    'errcode',
    'error-code',
))

# Pure C++ input-heuristic (or prior host media.metrics) video stall message
# prefix; excludes secondary [holder]/[prev_overlap] errors or deferred load
# failures without error_code.
_PURE_INPUT_STALL_MSG_RE = re.compile(r'^(?:\[main\]\s+)?video playback stalled'
                                      r'(?:\s+\(media_metrics_[a-z_]+\))?:')

# Per-record guard thresholds when frames-rendered=0 & first-render-time-us=0
# despite healthy frames-released (e.g. a vendor codec that never delivers
# onFrameRendered callbacks even though another codec/UID in the dump did).
# BufferQueue depth (3-6) prevents releasing >=10 frames / >=80% of due if the
# display surface were genuinely frozen at frame 0.
_UNREPORTED_RENDERED_MIN_RELEASED = 10
_UNREPORTED_RENDERED_MIN_RATIO = 0.8

# Android multi-user UID stride (uid = user_id * 100000 + app_id).
_PER_USER_UID_RANGE = 100000

# How far outside the CSV [run_start, run_end] window a record may lie and still
# belong to this run (allows Binder submission latency + clock skew).
_RUN_START_SLACK_MS = 5000
_RUN_END_SLACK_MS = 15000
# Slack around a single iteration interval when matching records with
# lifetimeMs (Binder IPC to media.metrics often lands 5-50 ms after teardown).
_ROW_START_SLACK_MS = 200
_ROW_END_SLACK_MS = 1000
# Android 10 timestamps are rounded to whole seconds.
_V1_ROW_START_SLACK_MS = 1000
_V1_ROW_END_SLACK_MS = 2000


def _parse_optional_int(raw: Optional[str]) -> Optional[int]:
  if raw is None:
    return None
  text = raw.strip()
  if not text:
    return None
  try:
    return int(text)
  except ValueError:
    return None


def _parse_local_datetime_utc_ms(text: str) -> Optional[int]:
  """Parses `YYYY-MM-DD HH:MM:SS[.mmm]` treating it as naive UTC ms."""
  cleaned = text.strip()
  if not cleaned:
    return None
  for fmt in ('%Y-%m-%d %H:%M:%S.%f', '%Y-%m-%d %H:%M:%S'):
    try:
      dt = datetime.datetime.strptime(cleaned,
                                      fmt).replace(tzinfo=datetime.timezone.utc)
      return int(round(dt.timestamp() * 1000.0))
    except ValueError:
      continue
  return None


def _infer_tz_offset_and_year(
    rows: Sequence[Dict[str, str]],) -> Tuple[Optional[int], Optional[int]]:
  """Returns `(local_minus_utc_ms, ref_year)` from CSV start_time/epoch_ms."""
  for row in rows:
    start_time = (row.get('start_time') or '').strip()
    start_epoch_ms = _parse_optional_int(row.get('start_epoch_ms'))
    if not start_time or start_epoch_ms is None:
      continue
    naive_ms = _parse_local_datetime_utc_ms(start_time)
    if naive_ms is None:
      continue
    try:
      ref_year = int(start_time[:4])
    except ValueError:
      continue
    # Round to nearest minute to absorb sub-ms formatting jitter.
    offset_ms = int(round((naive_ms - start_epoch_ms) / 60000.0)) * 60000
    return offset_ms, ref_year
  return None, None


def _resolve_v2_epoch_ms(
    ts_local: str,
    tz_offset_ms: Optional[int],
    ref_year: Optional[int],
    run_mid_epoch_ms: Optional[int],
) -> Optional[int]:
  """Converts a `MM-DD HH:MM:SS.mmm` media.metrics local timestamp to epoch."""
  if tz_offset_ms is None or ref_year is None:
    return None
  candidates: List[int] = []
  for year in (ref_year - 1, ref_year, ref_year + 1):
    naive_ms = _parse_local_datetime_utc_ms(f'{year:04d}-{ts_local}')
    if naive_ms is not None:
      candidates.append(naive_ms - tz_offset_ms)
  if not candidates:
    return None
  if run_mid_epoch_ms is None:
    return candidates[len(candidates) // 2]
  return min(candidates, key=lambda ep: abs(ep - run_mid_epoch_ms))


def _is_configured_video_codec(kv: Dict[str, str]) -> bool:
  """Returns True if `kv` contains at least one post-configure attribute."""
  return any(key in kv for key in _CONFIGURED_VIDEO_KEYS)


def _uid_matches(record_uid: int, target_uid: int) -> bool:
  """Matches exact UID or multi-user `user_id * 100000 + app_id` base appId."""
  if record_uid == target_uid:
    return True
  if target_uid < _PER_USER_UID_RANGE:
    return (record_uid % _PER_USER_UID_RANGE) == target_uid
  return False


def _is_pure_input_stall_message(error_message: str) -> bool:
  """Returns True if `error_message` is purely a C++ input-heuristic stall."""
  msg = error_message.strip()
  if not _PURE_INPUT_STALL_MSG_RE.match(msg):
    return False
  if '; ' in msg or '[holder]' in msg or '[prev_overlap]' in msg:
    return False
  return True


def _record_proves_frames_rendered_supported(rec: Dict[str, Any]) -> bool:
  """Returns True if `rec` proves the device delivers onFrameRendered."""
  frames_rendered = rec.get('frames_rendered')
  if frames_rendered is None or frames_rendered <= 0:
    return False
  first_render_time_us = rec.get('first_render_time_us')
  # Real Android 12+ records always emit first-render-time-us alongside
  # frames-rendered; require > 0 when present (allow None for minimal fixtures).
  if first_render_time_us is not None and first_render_time_us <= 0:
    return False
  return True


def _has_surface_render_metrics(rec: Dict[str, Any]) -> bool:
  """Returns True if `rec` carries display-Surface render metrics."""
  return (rec.get('frames_rendered') is not None or
          rec.get('frames_released') is not None)


def parse_media_metrics_dump(text: str) -> Dict[str, Any]:
  """Parses `dumpsys media.metrics` text into video decoder records + stats."""
  available = False
  accepted_total: Optional[int] = None
  discarded_total: Optional[int] = None
  discarded_by_count: Optional[int] = None
  discarded_by_expiration: Optional[int] = None
  stub_count = 0
  records: List[Dict[str, Any]] = []

  if not text or "Can't find service" in text:
    return {
        'available': False,
        'accepted_total': None,
        'discarded_total': None,
        'discarded_by_count': None,
        'discarded_by_expiration': None,
        'stub_video_codecs': 0,
        'video_records': [],
    }

  for raw_line in text.splitlines():
    if 'Metrics Summary:' in raw_line or 'Since Boot:' in raw_line:
      available = True
    acc = _ACCEPTED_RE.search(raw_line)
    if acc:
      available = True
      accepted_total = int(acc.group(1))
    disc = _DISCARDED_RE.search(raw_line)
    if disc:
      available = True
      discarded_total = int(disc.group(1))
      if disc.group(2) is not None:
        discarded_by_count = int(disc.group(2))
      if disc.group(3) is not None:
        discarded_by_expiration = int(disc.group(3))
      continue

    if 'mediacodec.' not in raw_line:
      continue

    v2 = _V2_CODEC_RE.match(raw_line)
    if v2:
      available = True
      ts_local = v2.group(2)
      pkg_name = v2.group(3).strip()
      pid = int(v2.group(4))
      uid = int(v2.group(5))
      kv = dict(_V2_KV_RE.findall(v2.group(6)))
      if kv.get('mode') != 'video' or kv.get('encoder') == '1':
        continue
      if not _is_configured_video_codec(kv):
        stub_count += 1
        continue
      codec_id = kv.get('id') or ''
      frames_rendered = _parse_optional_int(kv.get('frames-rendered'))
      frames_released = _parse_optional_int(kv.get('frames-released'))
      frames_dropped = _parse_optional_int(kv.get('frames-dropped'))
      first_render_time_us = _parse_optional_int(kv.get('first-render-time-us'))
      latency_n = _parse_optional_int(kv.get('latency.n'))
      latency_unknown = _parse_optional_int(kv.get('latency.unknown'))
      lifetime_ms = _parse_optional_int(kv.get('lifetimeMs'))
      codec_name = kv.get('codec', '')
      if codec_id:
        dedup_key: Tuple[Any, ...] = ('v2_id', ts_local, uid, codec_id)
      else:
        dedup_key = (
            'v2',
            ts_local,
            uid,
            codec_name,
            lifetime_ms,
            frames_rendered,
            frames_released,
            latency_n,
            latency_unknown,
        )
      records.append({
          'format':
              'v2',
          'dedup_key':
              dedup_key,
          'ts_local':
              ts_local,
          'epoch_ms':
              None,
          'pkg':
              pkg_name,
          'uid':
              uid,
          'pid':
              pid,
          'codec':
              codec_name,
          'codec_id':
              codec_id or None,
          'width':
              _parse_optional_int(kv.get('width')),
          'height':
              _parse_optional_int(kv.get('height')),
          'lifetime_ms':
              lifetime_ms,
          'output_surface':
              _parse_optional_int(kv.get('output-surface')),
          'frames_rendered':
              frames_rendered,
          'frames_released':
              frames_released,
          'frames_dropped':
              frames_dropped,
          'first_render_time_us':
              first_render_time_us,
          'latency_n':
              latency_n,
          'latency_unknown':
              latency_unknown,
          'errcode':
              _parse_optional_int(kv.get('errcode') or kv.get('error-code')),
      })
      continue

    v1 = _V1_CODEC_RE.match(raw_line)
    if v1:
      available = True
      seq_id = int(v1.group(3))
      uid = int(v1.group(4))
      pkg_name = v1.group(5).strip()
      pid = int(v1.group(7))
      ts_ns = int(v1.group(9))
      kv = dict(_V1_KV_RE.findall(v1.group(11)))
      if kv.get('mode') != 'video' or kv.get('encoder') == '1':
        continue
      if not _is_configured_video_codec(kv):
        stub_count += 1
        continue
      records.append({
          'format':
              'v1',
          'dedup_key': ('v1', seq_id, uid, ts_ns),
          'ts_local':
              None,
          'epoch_ms':
              ts_ns // 1_000_000,
          'pkg':
              pkg_name,
          'uid':
              uid,
          'pid':
              pid,
          'codec':
              kv.get('codec', ''),
          'codec_id':
              str(seq_id),
          'width':
              _parse_optional_int(kv.get('width')),
          'height':
              _parse_optional_int(kv.get('height')),
          'lifetime_ms':
              _parse_optional_int(kv.get('lifetimeMs')),
          'output_surface':
              _parse_optional_int(kv.get('output-surface')),
          'frames_rendered':
              _parse_optional_int(kv.get('frames-rendered')),
          'frames_released':
              _parse_optional_int(kv.get('frames-released')),
          'frames_dropped':
              _parse_optional_int(kv.get('frames-dropped')),
          'first_render_time_us':
              _parse_optional_int(kv.get('first-render-time-us')),
          'latency_n':
              _parse_optional_int(kv.get('latency.n')),
          'latency_unknown':
              _parse_optional_int(kv.get('latency.unknown')),
          'errcode':
              _parse_optional_int(kv.get('errcode') or kv.get('error-code')),
      })

  return {
      'available': available,
      'accepted_total': accepted_total,
      'discarded_total': discarded_total,
      'discarded_by_count': discarded_by_count,
      'discarded_by_expiration': discarded_by_expiration,
      'stub_video_codecs': stub_count,
      'video_records': records,
  }


def collect_new_video_codec_records(
    before_text: str,
    snapshot_texts: Sequence[str],
    target_uid: Optional[int] = None,
) -> Tuple[List[Dict[str, Any]], Dict[str, Any]]:
  """Diffs before vs periodic/after dumps and filters to target UID."""
  before_parsed = parse_media_metrics_dump(before_text)
  seen_keys: Set[Tuple[Any, ...]] = set()
  frames_rendered_probe_records = 0
  frames_rendered_positive_records = 0

  def _observe_render_probe(rec: Dict[str, Any]) -> None:
    nonlocal frames_rendered_probe_records, frames_rendered_positive_records
    if rec.get('frames_rendered') is not None:
      frames_rendered_probe_records += 1
      if _record_proves_frames_rendered_supported(rec):
        frames_rendered_positive_records += 1

  for rec in before_parsed['video_records']:
    key = rec['dedup_key']
    if key in seen_keys:
      continue
    seen_keys.add(key)
    _observe_render_probe(rec)

  available = bool(before_parsed['available'])
  merged: List[Dict[str, Any]] = []
  other_uid_count = 0
  stub_ignored = 0
  accepted_after: Optional[int] = before_parsed['accepted_total']
  discarded_after: Optional[int] = before_parsed['discarded_total']

  for text in snapshot_texts:
    parsed = parse_media_metrics_dump(text)
    if parsed['available']:
      available = True
    if parsed['accepted_total'] is not None:
      accepted_after = parsed['accepted_total']
    if parsed['discarded_total'] is not None:
      discarded_after = parsed['discarded_total']
    stub_ignored += parsed['stub_video_codecs']
    for rec in parsed['video_records']:
      key = rec['dedup_key']
      if key in seen_keys:
        continue
      seen_keys.add(key)
      # Probe device-level frames-rendered support across ALL UIDs (before
      # target_uid filtering) so historical/other-app decoders inform support.
      _observe_render_probe(rec)
      if target_uid is not None and not _uid_matches(rec['uid'], target_uid):
        other_uid_count += 1
        continue
      merged.append(rec)

  accepted_before = before_parsed['accepted_total']
  accepted_delta = (
      accepted_after - accepted_before
      if accepted_before is not None and accepted_after is not None else None)
  discarded_before = before_parsed['discarded_total']
  discarded_delta = (
      discarded_after - discarded_before
      if discarded_before is not None and discarded_after is not None else None)

  stats: Dict[str, Any] = {
      'available': available,
      'target_uid': target_uid,
      'before_video_codecs': len(before_parsed['video_records']),
      'new_video_codecs': len(merged),
      'other_uid_video_codecs': other_uid_count,
      'stub_video_codecs_ignored': stub_ignored,
      'frames_rendered_supported': frames_rendered_positive_records > 0,
      'frames_rendered_field_present': frames_rendered_probe_records > 0,
      'frames_rendered_probe_records': frames_rendered_probe_records,
      'frames_rendered_positive_records': frames_rendered_positive_records,
      'accepted_before': accepted_before,
      'accepted_after': accepted_after,
      'accepted_delta': accepted_delta,
      'discarded_before': discarded_before,
      'discarded_after': discarded_after,
      'discarded_delta': discarded_delta,
  }
  return merged, stats


def _is_candidate_video_row(row: Dict[str, str]) -> bool:
  """Returns True if this iteration could have created a video MediaCodec."""
  status = (row.get('status') or '').strip()
  if status == 'trigger_timeout':
    return False
  if (status == 'surface_lost' and not (row.get('create_ms') or '').strip() and
      not (row.get('create_to_initialized_ms') or '').strip()):
    return False
  video = (row.get('video') or '').strip()
  if 'video' in row and not video:
    return False
  return True


def _is_holder_span_codec(
    rec: Dict[str, Any],
    row_windows: Sequence[Tuple[int, int, int]],
) -> bool:
  """Returns True if a holder-mode codec crosses a row boundary > slack."""
  lifetime_ms = rec.get('lifetime_ms')
  rec_end = rec.get('epoch_ms')
  if lifetime_ms is None or rec_end is None or len(row_windows) < 2:
    return False
  rec_start = rec_end - lifetime_ms
  overlaps = sorted(
      (max(0,
           min(rec_end, row_end) - max(rec_start, row_start))
       for _, row_start, row_end in row_windows),
      reverse=True,
  )
  # A serialized main player is torn down before the next iteration starts, so
  # Binder IPC delay never overlaps a second iteration by > _ROW_END_SLACK_MS.
  return len(overlaps) >= 2 and overlaps[1] > _ROW_END_SLACK_MS


def join_video_codecs_to_rows(
    records: Sequence[Dict[str, Any]],
    authoritative_rows: Sequence[Tuple[int, Dict[str, str]]],
    *,
    concurrent_mode: str = 'none',
    output_mode: str = 'punch_out',
) -> Tuple[Dict[int, List[Dict[str, Any]]], Dict[str, Any]]:
  """Matches video codec `media.metrics` records to authoritative CSV rows."""
  rows_only = [row for _, row in authoritative_rows]
  tz_offset_ms, ref_year = _infer_tz_offset_and_year(rows_only)

  row_windows: List[Tuple[int, int, int]] = []
  candidate_iters: List[int] = []
  for iter_idx, row in authoritative_rows:
    if not _is_candidate_video_row(row):
      continue
    candidate_iters.append(iter_idx)
    start_ep = _parse_optional_int(row.get('start_epoch_ms'))
    end_ep = _parse_optional_int(row.get('end_epoch_ms'))
    if start_ep is not None:
      if end_ep is None or end_ep < start_ep:
        end_ep = start_ep
      row_windows.append((iter_idx, start_ep, end_ep))

  has_row_timestamps = (
      len(row_windows) == len(candidate_iters) and bool(row_windows))
  run_start_ms = row_windows[0][1] if row_windows else None
  run_end_ms = row_windows[-1][2] if row_windows else None
  run_mid_ms = ((run_start_ms + run_end_ms) // 2 if run_start_ms is not None and
                run_end_ms is not None else None)

  resolved_records: List[Dict[str, Any]] = []
  out_of_window_count = 0
  for rec in records:
    rec_copy = dict(rec)
    if rec_copy['epoch_ms'] is None and rec_copy['ts_local']:
      rec_copy['epoch_ms'] = _resolve_v2_epoch_ms(rec_copy['ts_local'],
                                                  tz_offset_ms, ref_year,
                                                  run_mid_ms)
    ep = rec_copy['epoch_ms']
    if (has_row_timestamps and ep is not None and run_start_ms is not None and
        run_end_ms is not None):
      if (ep < run_start_ms - _RUN_START_SLACK_MS or
          ep > run_end_ms + _RUN_END_SLACK_MS):
        out_of_window_count += 1
        continue
    resolved_records.append(rec_copy)

  matched: Dict[int, List[Dict[str, Any]]] = {}
  excluded_holder = 0
  unmatched = 0
  join_method = 'none'

  can_use_timestamps = (
      has_row_timestamps and bool(resolved_records) and
      all(rec['epoch_ms'] is not None for rec in resolved_records))

  if can_use_timestamps:
    join_method = 'timestamp'
    assigned_v1_iters: Set[int] = set()
    for rec in resolved_records:
      if concurrent_mode == 'holder' and _is_holder_span_codec(
          rec, row_windows):
        excluded_holder += 1
        continue
      rec_end = int(rec['epoch_ms'])
      lifetime_ms = rec.get('lifetime_ms')
      best_iter: Optional[int] = None

      if lifetime_ms is not None and lifetime_ms >= 0:
        rec_start = rec_end - lifetime_ms
        best_score: Optional[Tuple[int, int, int]] = None
        for iter_idx, row_start, row_end in row_windows:
          if (rec_end < row_start - _ROW_START_SLACK_MS or
              rec_start > row_end + _ROW_END_SLACK_MS):
            continue
          overlap = max(0, min(rec_end, row_end) - max(rec_start, row_start))
          starts_in_row = (1 if (row_start - 100 <= rec_start <= row_end + 100)
                           else 0)
          near_end = abs(rec_end - row_end) <= _ROW_END_SLACK_MS
          if overlap <= 0 and not starts_in_row and not near_end:
            continue
          if concurrent_mode == 'overlap':
            score = (starts_in_row, overlap, -abs(rec_start - row_start))
          else:
            score = (overlap, starts_in_row, -abs(rec_end - row_end))
          if best_score is None or score > best_score:
            best_score = score
            best_iter = iter_idx
      else:
        # Android 9/10 (v1): whole-second timestamps, no lifetimeMs.
        # Prioritize temporal membership / proximity to row_end; use unassigned
        # only to break ties within the 1-second timestamp rounding ambiguity.
        best_v1_score: Optional[Tuple[int, int, int, int, int]] = None
        for iter_idx, row_start, row_end in row_windows:
          if (rec_end < row_start - _V1_ROW_START_SLACK_MS or
              rec_end > row_end + _V1_ROW_END_SLACK_MS):
            continue
          dist_to_end = abs(rec_end - row_end)
          inside_body = row_start + 1000 <= rec_end <= row_end
          in_primary = 1 if (inside_body or dist_to_end <= 1000) else 0
          dist_bucket_1s = 0 if inside_body else (dist_to_end // 1000)
          unassigned = 0 if iter_idx in assigned_v1_iters else 1
          score = (
              in_primary,
              -dist_bucket_1s,
              unassigned,
              -dist_to_end,
              -iter_idx,
          )
          if best_v1_score is None or score > best_v1_score:
            best_v1_score = score
            best_iter = iter_idx
        if best_iter is not None:
          assigned_v1_iters.add(best_iter)

      if best_iter is not None:
        matched.setdefault(best_iter, []).append(rec)
      else:
        unmatched += 1
  elif resolved_records and candidate_iters:
    join_method = 'order_fallback'
    order_records = list(resolved_records)
    if (concurrent_mode == 'holder' and output_mode == 'punch_out' and
        any(_has_surface_render_metrics(r) for r in order_records)):
      kept = [r for r in order_records if _has_surface_render_metrics(r)]
      excluded_holder += len(order_records) - len(kept)
      order_records = kept
    if (concurrent_mode == 'holder' and
        not (output_mode == 'punch_out' and
             all(_has_surface_render_metrics(r) for r in order_records)) and
        len(order_records) > len(candidate_iters)):
      # Interleaved holder and main codecs without timestamps cannot be
      # separated safely; leave all rows unmatched so they fall back.
      unmatched = len(order_records)
      order_records = []
    for iter_idx, rec in zip(candidate_iters, order_records):
      matched.setdefault(iter_idx, []).append(rec)
    if len(order_records) > len(candidate_iters):
      unmatched = len(order_records) - len(candidate_iters)

  # In holder mode, separate punch_out main codecs (which report display-surface
  # render metrics) from decode_to_texture holder codecs; when multiple codecs
  # land in one iteration and cannot be separated (Android 9-11,
  # decode_to_texture main, or a frozen punch_out main omitting render metrics),
  # fall back instead of summing holder frames onto main.
  ambiguous_holder_iters: Set[int] = set()
  if concurrent_mode == 'holder':
    for iter_idx, iter_recs in list(matched.items()):
      with_surface_metrics = [
          r for r in iter_recs if _has_surface_render_metrics(r)
      ]
      if output_mode == 'punch_out' and with_surface_metrics:
        if len(with_surface_metrics) < len(iter_recs):
          excluded_holder += len(iter_recs) - len(with_surface_metrics)
          matched[iter_idx] = with_surface_metrics
      elif len(iter_recs) >= 2:
        ambiguous_holder_iters.add(iter_idx)
        del matched[iter_idx]

  join_stats: Dict[str, Any] = {
      'join_method': join_method,
      'candidate_rows': len(candidate_iters),
      'matched_rows': len(matched),
      'matched_codecs': sum(len(v) for v in matched.values()),
      'excluded_holder_codecs': excluded_holder,
      'ambiguous_holder_rows': len(ambiguous_holder_iters),
      'ambiguous_holder_iters': sorted(ambiguous_holder_iters),
      'out_of_window_codecs': out_of_window_count,
      'unmatched_codecs': unmatched,
  }
  return matched, join_stats


def _format_output_stall_message(
    *,
    output_source: str,
    output_frames: int,
    due_frames: int,
    output_ratio: float,
    min_presented_ratio: float,
    first_frame_only: bool,
    rendered: Optional[int],
    released: Optional[int],
    dropped_codec: Optional[int],
    latency_n: Optional[int],
    latency_unknown: Optional[int],
    input_presented: Optional[int],
) -> str:
  """Builds a diagnostic error_message for output-side video stalls."""

  def _fmt(val: Optional[int]) -> str:
    return 'na' if val is None else str(val)

  if output_ratio < min_presented_ratio:
    reason = (f'ratio={output_ratio:.3f} < '
              f'min_presented_ratio={min_presented_ratio:.3f}')
  else:
    reason = f'ratio={output_ratio:.3f} first_frame_only=1'
  return (f'video playback stalled ({output_source}): output={output_frames} '
          f'due={due_frames} {reason} '
          f'(rendered={_fmt(rendered)} released={_fmt(released)} '
          f'codec_dropped={_fmt(dropped_codec)} '
          f'latency_n={_fmt(latency_n)} '
          f'latency_unknown={_fmt(latency_unknown)} '
          f'input_presented={_fmt(input_presented)} '
          f'first_frame_only={1 if first_frame_only else 0})')


def evaluate_row_output_metrics(
    row: Dict[str, str],
    matched_codecs: Sequence[Dict[str, Any]],
    *,
    min_presented_ratio: float = 0.0,
    frames_rendered_supported: bool = True,
) -> Dict[str, Any]:
  """Populates trailing output columns on `row` and re-evaluates stall status.

  Mutates `row` in place. Returns a small summary dict describing what changed.
  """
  rendered_vals = [
      r['frames_rendered']
      for r in matched_codecs
      if r['frames_rendered'] is not None
  ]
  released_vals = [
      r['frames_released']
      for r in matched_codecs
      if r['frames_released'] is not None
  ]
  dropped_vals = [
      r['frames_dropped']
      for r in matched_codecs
      if r['frames_dropped'] is not None
  ]
  lat_n_vals = [
      r['latency_n'] for r in matched_codecs if r['latency_n'] is not None
  ]
  lat_unk_vals = [
      r['latency_unknown']
      for r in matched_codecs
      if r['latency_unknown'] is not None
  ]
  first_render_times = [
      r.get('first_render_time_us')
      for r in matched_codecs
      if r.get('first_render_time_us') is not None
  ]

  due = _parse_optional_int(row.get('playback_video_frames_due'))
  sb_dropped = max(
      0,
      _parse_optional_int(row.get('playback_dropped_video_frames')) or 0)
  input_presented = _parse_optional_int(
      row.get('playback_video_frames_presented'))

  rendered_sum: Optional[int] = sum(rendered_vals) if rendered_vals else None
  released_sum: Optional[int] = sum(released_vals) if released_vals else None
  dropped_sum: Optional[int] = sum(dropped_vals) if dropped_vals else None
  lat_n_sum: Optional[int] = sum(lat_n_vals) if lat_n_vals else None
  lat_unk_sum: Optional[int] = sum(lat_unk_vals) if lat_unk_vals else None

  per_record_rendered_unreported = (
      due is not None and due > 0 and rendered_sum == 0 and
      bool(first_render_times) and all(t == 0 for t in first_render_times) and
      (dropped_sum or 0) == 0 and released_sum is not None and
      released_sum >= _UNREPORTED_RENDERED_MIN_RELEASED and
      released_sum >= _UNREPORTED_RENDERED_MIN_RATIO * due)

  output_frames: Optional[int] = None
  output_source = ''
  if due is not None and due > 0:
    if (rendered_sum is not None and frames_rendered_supported and
        not per_record_rendered_unreported):
      output_frames = rendered_sum
      output_source = 'media_metrics_rendered'
    elif released_sum is not None:
      # In AOSP MediaCodec::onReleaseOutputBuffer, frames-released counts only
      # non-empty output frames released with render=true to a display Surface
      # (render=false drops go to frames-skipped instead), making it strictly
      # more accurate than latency.n + latency.unknown when frames-rendered is
      # unsupported on the device/codec path (e.g. kirkwood MT8696 Android 14).
      output_frames = released_sum
      output_source = 'media_metrics_released'
    elif lat_n_sum is not None or lat_unk_sum is not None:
      decoded_total = (lat_n_sum or 0) + (lat_unk_sum or 0)
      output_frames = max(0, decoded_total - sb_dropped)
      output_source = 'media_metrics_latency'
    elif matched_codecs:
      # Configured video MediaCodec ran and released without recording render
      # metrics or any latency samples => zero decoded output frames.
      # Leave rendered_sum=None so platforms without frames-rendered do not get
      # synthetic 0s in playback_video_frames_rendered.
      output_frames = 0
      output_source = 'media_metrics_zero_output'
    else:
      output_source = 'input_consumed_fallback'

  row['playback_video_frames_rendered'] = ('' if rendered_sum is None else
                                           str(rendered_sum))
  row['playback_video_frames_released'] = ('' if released_sum is None else
                                           str(released_sum))
  row['playback_video_frames_dropped_codec'] = ('' if dropped_sum is None else
                                                str(dropped_sum))
  row['playback_video_output_latency_n'] = ('' if lat_n_sum is None else
                                            str(lat_n_sum))
  row['playback_video_output_latency_unknown'] = ('' if lat_unk_sum is None else
                                                  str(lat_unk_sum))
  row['playback_video_output_frames'] = ('' if output_frames is None else
                                         str(output_frames))
  row['playback_video_output_source'] = output_source

  outcome = {
      'output_source': output_source,
      'output_frames': output_frames,
      'marked_stalled': False,
      'confirmed_stalled': False,
      'recovered_ok': False,
  }

  if due is None or due <= 0 or output_frames is None:
    return outcome

  output_ratio = output_frames / float(due)
  output_ffo = (output_frames == 0) or (output_frames <= 1 and due > 5)
  status = (row.get('status') or '').strip()
  error_code = (row.get('error_code') or '').strip()

  # Always keep first_frame_only accurate when the column is present.
  if 'playback_video_first_frame_only' in row:
    row['playback_video_first_frame_only'] = '1' if output_ffo else '0'

  if min_presented_ratio <= 0.0:
    return outcome

  # Only update rows whose status is ok or a pure C++ input-heuristic video
  # stall (never overwrite playback_error, create_failed, playback_stalled,
  # *_hung, or a stall combined with a [holder]/[prev_overlap]/load error).
  error_message = (row.get('error_message') or '').strip()
  is_pure_input_stall = (
      status == 'playback_video_stalled' and not error_code and
      _is_pure_input_stall_message(error_message))
  can_reevaluate = (status == 'ok' or is_pure_input_stall)
  if not can_reevaluate:
    return outcome

  output_stalled = output_ffo or (output_ratio < min_presented_ratio)
  if output_stalled:
    row['status'] = 'playback_video_stalled'
    row['error_message'] = _format_output_stall_message(
        output_source=output_source,
        output_frames=output_frames,
        due_frames=due,
        output_ratio=output_ratio,
        min_presented_ratio=min_presented_ratio,
        first_frame_only=output_ffo,
        rendered=rendered_sum,
        released=released_sum,
        dropped_codec=dropped_sum,
        latency_n=lat_n_sum,
        latency_unknown=lat_unk_sum,
        input_presented=input_presented,
    )
    if status == 'ok':
      outcome['marked_stalled'] = True
    else:
      outcome['confirmed_stalled'] = True
  elif status == 'playback_video_stalled':
    row['status'] = 'ok'
    row['error_message'] = ''
    outcome['recovered_ok'] = True

  return outcome


def _parse_csv_header_comments(comment_lines: Sequence[str],) -> Dict[str, str]:
  """Extracts `# key: value` metadata lines from the top of results.csv."""
  meta: Dict[str, str] = {}
  for line in comment_lines:
    body = line[1:].strip()
    if ':' not in body:
      continue
    key, value = body.split(':', 1)
    meta[key.strip()] = value.strip()
  return meta


def enrich_csv_with_media_metrics(
    *,
    csv_path: str,
    before_text: str,
    snapshot_texts: Sequence[str],
    target_uid: Optional[int] = None,
    min_presented_ratio: float = 0.0,
    concurrent_mode: Optional[str] = None,
    output_mode: Optional[str] = None,
    write_csv: bool = True,
) -> Dict[str, Any]:
  """Joins `dumpsys media.metrics` onto `results.csv` and updates stall status.

  Preserves `#` comment lines, all existing columns 0..51, and any interim
  watchdog rows. Appends `MEDIA_METRICS_COLUMNS` if not already present in the
  CSV header, and atomically rewrites `csv_path` when `write_csv=True` and
  `media.metrics` data is available (or the CSV already carries those columns).
  """
  records, collect_stats = collect_new_video_codec_records(
      before_text, snapshot_texts, target_uid=target_uid)
  summary: Dict[str, Any] = dict(collect_stats)
  summary.update({
      'csv_enriched': False,
      'join_method': 'none',
      'candidate_rows': 0,
      'matched_rows': 0,
      'matched_codecs': 0,
      'excluded_holder_codecs': 0,
      'ambiguous_holder_rows': 0,
      'out_of_window_codecs': 0,
      'unmatched_codecs': 0,
      'min_presented_ratio': min_presented_ratio,
      'rows_marked_stalled': 0,
      'rows_confirmed_stalled': 0,
      'rows_recovered_ok': 0,
      'fallback_rows_total': 0,
      'fallback_rows_ambiguous_holder': 0,
      'fallback_rows_possible_eviction': 0,
      'output_source_counts': {},
  })
  if not os.path.isfile(csv_path):
    return summary

  comment_lines: List[str] = []
  data_lines: List[str] = []
  with open(csv_path, 'r', encoding='utf-8', errors='replace') as csv_file:
    for raw_line in csv_file:
      stripped = raw_line.rstrip('\r\n')
      if not stripped:
        continue
      if stripped.startswith('#'):
        comment_lines.append(stripped)
      else:
        data_lines.append(stripped)

  if not data_lines:
    return summary

  header_meta = _parse_csv_header_comments(comment_lines)
  eff_concurrent = concurrent_mode or header_meta.get('concurrent_mode', 'none')
  eff_output_mode = output_mode or header_meta.get('output_mode', 'punch_out')

  fieldnames = list(next(csv.reader([data_lines[0]])))
  raw_rows: List[Dict[str, str]] = []
  for line in data_lines[1:]:
    parsed = next(csv.DictReader([line], fieldnames=fieldnames, restval=''))
    parsed.pop(None, None)
    raw_rows.append(parsed)

  # Map each iteration to the index of its final (authoritative) row in
  # raw_rows so watchdog interim rows are preserved untouched.
  last_row_index_by_iter: Dict[int, int] = {}
  for idx, row in enumerate(raw_rows):
    iter_idx = _parse_optional_int(row.get('iteration'))
    if iter_idx is not None:
      last_row_index_by_iter[iter_idx] = idx

  authoritative_rows: List[Tuple[int, Dict[str, str]]] = [
      (iter_idx, raw_rows[row_idx])
      for iter_idx, row_idx in sorted(last_row_index_by_iter.items())
  ]

  if not collect_stats['available']:
    return summary

  matched_by_iter, join_stats = join_video_codecs_to_rows(
      records,
      authoritative_rows,
      concurrent_mode=eff_concurrent,
      output_mode=eff_output_mode,
  )
  ambiguous_holder_set = set(join_stats.pop('ambiguous_holder_iters', ()))
  summary.update(join_stats)

  out_fieldnames = list(fieldnames)
  for col in MEDIA_METRICS_COLUMNS:
    if col not in out_fieldnames:
      out_fieldnames.append(col)

  for row in raw_rows:
    for col in MEDIA_METRICS_COLUMNS:
      row.setdefault(col, '')

  frames_rendered_supported = bool(collect_stats['frames_rendered_supported'])
  source_counts: Dict[str, int] = {}
  marked_stalled = 0
  confirmed_stalled = 0
  recovered_ok = 0
  fallback_ambiguous = 0
  for iter_idx, row in authoritative_rows:
    outcome = evaluate_row_output_metrics(
        row,
        matched_by_iter.get(iter_idx, ()),
        min_presented_ratio=min_presented_ratio,
        frames_rendered_supported=frames_rendered_supported,
    )
    src = outcome['output_source']
    if src:
      source_counts[src] = source_counts.get(src, 0) + 1
    if src == 'input_consumed_fallback' and iter_idx in ambiguous_holder_set:
      fallback_ambiguous += 1
    if outcome['marked_stalled']:
      marked_stalled += 1
    if outcome['confirmed_stalled']:
      confirmed_stalled += 1
    if outcome['recovered_ok']:
      recovered_ok += 1

  fallback_total = source_counts.get('input_consumed_fallback', 0)
  non_holder_fallback = max(0, fallback_total - fallback_ambiguous)
  discarded_delta = summary.get('discarded_delta')
  possible_eviction = (
      non_holder_fallback
      if discarded_delta is not None and discarded_delta > 0 else 0)

  summary['rows_marked_stalled'] = marked_stalled
  summary['rows_confirmed_stalled'] = confirmed_stalled
  summary['rows_recovered_ok'] = recovered_ok
  summary['fallback_rows_total'] = fallback_total
  summary['fallback_rows_ambiguous_holder'] = fallback_ambiguous
  summary['fallback_rows_possible_eviction'] = possible_eviction
  summary['output_source_counts'] = source_counts

  if write_csv:
    tmp_path = f'{csv_path}.media_metrics.tmp'
    with open(tmp_path, 'w', encoding='utf-8', newline='') as out_file:
      for comment in comment_lines:
        out_file.write(f'{comment}\n')
      writer = csv.DictWriter(
          out_file,
          fieldnames=out_fieldnames,
          extrasaction='ignore',
          lineterminator='\n',
      )
      writer.writeheader()
      for row in raw_rows:
        writer.writerow(row)
    os.replace(tmp_path, csv_path)
    summary['csv_enriched'] = True

  return summary


def collect_bundle_media_metrics(
    bundle_dir: str,
    *,
    target_uid: Optional[int] = None,
    min_presented_ratio: float = 0.0,
    concurrent_mode: Optional[str] = None,
    output_mode: Optional[str] = None,
    write_csv: bool = True,
) -> Dict[str, Any]:
  """Loads media_metrics dumps from `bundle_dir` and enriches results.csv."""
  before_path = os.path.join(bundle_dir, 'media_metrics_before.txt')
  after_path = os.path.join(bundle_dir, 'media_metrics_after.txt')
  if not os.path.isfile(after_path):
    legacy_path = os.path.join(bundle_dir, 'media_metrics.txt')
    if os.path.isfile(legacy_path):
      after_path = legacy_path
  dumpsys_dir = os.path.join(bundle_dir, 'dumpsys')

  before_text = ''
  if os.path.isfile(before_path):
    with open(before_path, 'r', encoding='utf-8', errors='replace') as f:
      before_text = f.read()

  snapshot_paths: List[str] = []
  if os.path.isdir(dumpsys_dir):
    periodic = sorted(
        glob.glob(os.path.join(dumpsys_dir, 'iter_*_media_metrics.txt')))
    snapshot_paths.extend(periodic)
  if os.path.isfile(after_path):
    snapshot_paths.append(after_path)

  snapshot_texts: List[str] = []
  for path in snapshot_paths:
    try:
      with open(path, 'r', encoding='utf-8', errors='replace') as f:
        snapshot_texts.append(f.read())
    except OSError:
      continue

  result = enrich_csv_with_media_metrics(
      csv_path=os.path.join(bundle_dir, 'results.csv'),
      before_text=before_text,
      snapshot_texts=snapshot_texts,
      target_uid=target_uid,
      min_presented_ratio=min_presented_ratio,
      concurrent_mode=concurrent_mode,
      output_mode=output_mode,
      write_csv=write_csv,
  )
  result['snapshot_files'] = [
      os.path.relpath(p, bundle_dir) for p in snapshot_paths
  ]
  return result


def main(argv: Optional[Sequence[str]] = None) -> int:
  parser = argparse.ArgumentParser(
      description='Inspect or apply dumpsys media.metrics join on a bundle.')
  parser.add_argument('bundle_dir', help='Endurance bundle directory.')
  parser.add_argument(
      '--uid', type=int, default=None, help='Test app UID filter.')
  parser.add_argument(
      '--min-ratio',
      type=float,
      default=0.0,
      help='Output-side min-presented-ratio threshold (0 = report only).')
  parser.add_argument(
      '--write',
      action='store_true',
      help='Rewrite results.csv in place (default: dry-run).')
  args = parser.parse_args(argv)
  summary = collect_bundle_media_metrics(
      args.bundle_dir,
      target_uid=args.uid,
      min_presented_ratio=args.min_ratio,
      write_csv=args.write,
  )
  print(json.dumps(summary, indent=2))
  return 0


if __name__ == '__main__':
  sys.exit(main())
