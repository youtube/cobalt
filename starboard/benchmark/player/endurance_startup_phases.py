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
"""Extracts where the startup time of each player went, from logcat.txt.

Used by run_android_endurance.py (which stores the per-player table in the
bundle as startup_phases.csv) and by summarize_endurance.py (which recomputes
it from logcat.txt, so earlier bundles get it too). Reads `logcat -v
threadtime` text only; needs no device.

  python3 endurance_startup_phases.py BUNDLE/logcat.txt

prints the per-player table as CSV.

A player starts at the `SbPlayerCreate() called` line and ends at the next
one; the `Endurance iteration N` line the test logs when an iteration is over
gives the player its iteration. Every time is in ms after the player's
`SbPlayerCreate() called` line, from the log's own timestamps, which have a
resolution of 1 ms and are taken when the line is written, not when the event
happened. logd drops lines under load: a missing line leaves its column empty
and never shifts another player's times.
"""

import csv
import re
import statistics
import sys
from typing import Any, Dict, Iterable, List, Optional, Sequence

PHASES_VERSION = 3

_THREADTIME_RE = re.compile(r'^\d\d-\d\d (\d\d):(\d\d):(\d\d)\.(\d{3})\d*\s+'
                            r'(\d+)\s+(\d+)\s+[A-Z]\s+(.*)$')
_PREFILTER_RE = re.compile(
    r'SbPlayerCreate\(\) called|Creating "|Create(?:Audio|Video)MediaCodec:|'
    r'Audio codec prepare|Audio codec attached|Audio decoder summary:|'
    r'Audio renderer summary:|unknown frame index:|previous generation|'
    r'work f(?:or|ro)m old generation|Seek to |ndk_audio_mode|'
    r'audio sink|AaudioAudioSink|prerolled\.|Video preroll |MediaCodec first |'
    r'Video codec teardown|Destroying SbPlayerPrivateImpl|'
    r'Endurance trigger fired|Endurance iteration')

_TRIGGER_FIRED_RE = re.compile(r'Endurance trigger fired\b')
_CREATING_DECODER_RE = re.compile(r'Creating "([^"]+)" decoder')
_AUDIO_PREPARED_RE = re.compile(r'Audio codec prepared:\s*(.*)$')
_AUDIO_ATTACHED_RE = re.compile(r'Audio codec attached:\s*(.*)$')
_AUDIO_DECODER_SUMMARY_RE = re.compile(r'Audio decoder summary:\s*(.*)$')
_AUDIO_RENDERER_SUMMARY_RE = re.compile(r'Audio renderer summary:\s*(.*)$')
_REASON_VALUE_RE = re.compile(r'\breason=([A-Za-z0-9_]+)')
_C2_UNKNOWN_FRAME_RE = re.compile(
    r'SimpleC2Component:\s*unknown frame index:\s*(-?\d+)')
_AAC_PREV_GEN_DISCARD_PLAIN_RE = re.compile(
    r'SimpleC2Component:\s*work f(?:or|ro)m old generation|'
    r'AAC decoder discarding output from previous generation', re.IGNORECASE)
_AAC_PREV_GEN_DISCARD_CCODEC_RE = re.compile(
    r'CCodecBufferChannel:\s*\[[^\]]*aac[^\]]*\]\s*'
    r'Discard frames from previous generation', re.IGNORECASE)
_ITERATION_RE = re.compile(r'Endurance iteration (\d+)\b')
_PREROLL_RE = re.compile(r'Video preroll (complete|timeout):(.*)$')
_KEY_VALUE_RE = re.compile(r'([\w()]+)=(-?\d[\d,]*)')
_BOOL_VALUE_RE = re.compile(r'([\w()]+)=(true|false)\b')
_PATH_VALUE_RE = re.compile(r'\bpath=([A-Za-z0-9_]+)')
_FIRST_IO_RE = re.compile(
    r'MediaCodec first (input queued|output available): type=(audio|video)')
_TEARDOWN_RE = re.compile(r'Video codec teardown: inputs_written=(-?\d+), '
                          r'decoded_frames_since_flush=(-?\d+)')
_DAY_MS = 24 * 60 * 60 * 1000

_AUDIO_DECODER_TOKENS = frozenset({
    'aac', 'opus', 'vorbis', 'flac', 'mp3', 'ac3', 'eac3', 'ec3', 'ac4', 'pcm',
    'iamf', 'amr', 'amrnb', 'amrwb', 'raw', 'g711', 'alac'
})
_VIDEO_DECODER_TOKENS = frozenset({
    'av1', 'gav1', 'dav1d', 'vp9', 'vp8', 'avc', 'h264', 'hevc', 'h265', 'mpeg',
    'mpeg2', 'mpeg4', 'dvhe', 'dvh1', 'dolby'
})
_AUDIO_DECODER_SUBSTRINGS = ('aac', 'opus', 'vorbis', 'flac', 'mp3', 'eac3',
                             'ac3', 'pcm', 'iamf', 'amr')
_VIDEO_DECODER_SUBSTRINGS = ('av1', 'dav1d', 'vp9', 'vp8', 'avc', 'h264',
                             'hevc', 'h265', 'mpeg', 'dvhe', 'dolby')

# Columns of startup_phases.csv after `iteration`. The `_ms` columns are ms
# after `SbPlayerCreate() called`.
TIME_COLUMNS = (
    'audio_codec_start_ms',
    'audio_codec_end_ms',
    'audio_prepare_started_ms',
    'audio_prepared_ms',
    'audio_attached_ms',
    'video_codec_start_ms',
    'video_codec_end_ms',
    'audio_sink_created_ms',
    'audio_first_input_ms',
    'audio_first_output_ms',
    'video_first_input_ms',
    'video_first_output_ms',
    'audio_prerolled_ms',
    'video_prerolled_ms',
    'destroy_start_ms',
)
OTHER_COLUMNS = (
    'audio_codec',
    'audio_codec_on_worker',
    'audio_prepare_create_ms',
    'audio_prepare_configure_ms',
    'audio_prepare_ok',
    'audio_attach_start_ms',
    'audio_waited_for_worker_ms',
    'audio_since_prepare_started_ms',
    'audio_parked_buffers',
    'audio_parked_eos',
    'audio_async_fallback',
    'audio_attach_ok',
    'video_codec',
    'video_codec_on_worker',
    'audio_sink',
    'last_prerolled',
    'preroll_outcome',
    'preroll_path',
    'preroll_decoded_frames',
    'preroll_input_buffers_sent',
    'preroll_elapsed_since_seek_ms',
    'teardown_decoded_frames',
    'teardown_inputs_written',
    'audio_decoder_creates',
    'audio_decoder_summaries',
    'audio_decoder_resets',
    'audio_decode_calls',
    'audio_inputs_written',
    'audio_outputs_read',
    'audio_peak_pending_work',
    'audio_consumed_deferred',
    'audio_renderer_summaries',
    'audio_renderer_seeks',
    'audio_renderer_write_calls',
    'audio_renderer_samples_written',
    'audio_pre_first_output_samples',
    'audio_renderer_frames_decoded',
    'c2_unknown_frame_index_count',
    'c2_unknown_frame_index_max',
    'aac_prev_gen_discards',
    'trigger_to_create_ms',
    'trigger_to_video_codec_start_ms',
    'trigger_to_video_codec_end_ms',
)
COLUMNS = ('iteration',) + TIME_COLUMNS + OTHER_COLUMNS

# Durations derived from the columns, as (key, label, start column or None
# for the create line, end column).
DERIVED = (
    ('create_to_audio_codec_start_ms', 'create -> audio codec creation', None,
     'audio_codec_start_ms'),
    ('audio_codec_create_ms', 'audio codec creation', 'audio_codec_start_ms',
     'audio_codec_end_ms'),
    ('create_to_video_codec_start_ms', 'create -> video codec creation', None,
     'video_codec_start_ms'),
    ('video_codec_create_ms', 'video codec creation', 'video_codec_start_ms',
     'video_codec_end_ms'),
    ('video_codec_to_first_input_ms', 'video codec ready -> first input queued',
     'video_codec_end_ms', 'video_first_input_ms'),
    ('video_first_input_to_output_ms', 'first video input -> first output',
     'video_first_input_ms', 'video_first_output_ms'),
    ('create_to_video_first_output_ms', 'create -> first video output', None,
     'video_first_output_ms'),
    ('video_first_output_to_prerolled_ms', 'first video output -> prerolled',
     'video_first_output_ms', 'video_prerolled_ms'),
    ('video_codec_to_prerolled_ms', 'video codec ready -> video prerolled',
     'video_codec_end_ms', 'video_prerolled_ms'),
    ('create_to_audio_sink_ms', 'create -> audio sink created', None,
     'audio_sink_created_ms'),
    ('create_to_audio_prerolled_ms', 'create -> audio prerolled', None,
     'audio_prerolled_ms'),
    ('create_to_video_prerolled_ms', 'create -> video prerolled', None,
     'video_prerolled_ms'),
)


def classify_decoder_name(name: str) -> Optional[str]:
  """Classifies a MediaCodec decoder name as 'audio', 'video', or None."""
  lower = name.lower()
  if 'audio' in lower:
    return 'audio'
  if 'video' in lower:
    return 'video'
  tokens = set(re.split(r'[^a-z0-9]+', lower))
  if tokens & _AUDIO_DECODER_TOKENS:
    return 'audio'
  if tokens & _VIDEO_DECODER_TOKENS:
    return 'video'
  for token in _AUDIO_DECODER_SUBSTRINGS:
    if token in lower:
      return 'audio'
  for token in _VIDEO_DECODER_SUBSTRINGS:
    if token in lower:
      return 'video'
  return None


def _parse_int_fields(text: str) -> Dict[str, int]:
  return {
      key: int(value.replace(',', ''))
      for key, value in _KEY_VALUE_RE.findall(text)
  }


def _parse_bool_fields(text: str) -> Dict[str, bool]:
  return {key: value == 'true' for key, value in _BOOL_VALUE_RE.findall(text)}


def _new_player(create_ms: int, pid: int) -> Dict[str, Any]:
  player: Dict[str, Any] = {column: None for column in COLUMNS}
  for counter_col in (
      'audio_decoder_creates',
      'audio_decoder_summaries',
      'audio_decoder_resets',
      'audio_renderer_summaries',
      'audio_renderer_seeks',
      'c2_unknown_frame_index_count',
      'aac_prev_gen_discards',
  ):
    player[counter_col] = 0
  player['_create_ms'] = create_ms
  player['_pid'] = pid
  player['_worker_tid'] = None
  player['_pending_decoders'] = {'audio': None, 'video': None, 'unknown': None}
  player['_audio_creating_tid'] = None
  player['_video_creating_tid'] = None
  player['_can_create_sink'] = False
  return player


def _accumulate_sum(player: Dict[str, Any], key: str,
                    value: Optional[int]) -> None:
  if value is None:
    return
  player[key] = value if player[key] is None else player[key] + value


def _accumulate_max(player: Dict[str, Any], key: str,
                    value: Optional[int]) -> None:
  if value is None:
    return
  player[key] = value if player[key] is None else max(player[key], value)


def extract_players(lines: Iterable[str]) -> List[Dict[str, Any]]:
  """Returns one dict per player of the `logcat -v threadtime` `lines`."""
  players: List[Dict[str, Any]] = []
  current: Optional[Dict[str, Any]] = None
  # Players whose iteration line has not been seen yet. The test logs the
  # line after the player is destroyed, so normally this is the current one.
  unlabelled: List[Dict[str, Any]] = []
  pending_trigger_ms_by_pid: Dict[int, int] = {}

  for line in lines:
    if not _PREFILTER_RE.search(line):
      continue
    parsed = _THREADTIME_RE.match(line.rstrip('\r\n'))
    if not parsed:
      continue
    now_ms = ((int(parsed.group(1)) * 60 + int(parsed.group(2))) * 60 +
              int(parsed.group(3))) * 1000 + int(parsed.group(4))
    pid = int(parsed.group(5))
    tid = int(parsed.group(6))
    message = parsed.group(7)

    if _TRIGGER_FIRED_RE.search(message):
      pending_trigger_ms_by_pid[pid] = now_ms
      continue

    if 'SbPlayerCreate() called' in message:
      current = _new_player(now_ms, pid)
      trig_ms = pending_trigger_ms_by_pid.pop(pid, None)
      if trig_ms is not None:
        trig_delta = now_ms - trig_ms
        if trig_delta < 0:
          trig_delta += _DAY_MS
        current['trigger_to_create_ms'] = trig_delta
      players.append(current)
      unlabelled.append(current)
      continue
    if current is None:
      continue

    c2_unknown = _C2_UNKNOWN_FRAME_RE.search(message)
    if c2_unknown:
      frame_idx = int(c2_unknown.group(1))
      current['c2_unknown_frame_index_count'] += 1
      _accumulate_max(current, 'c2_unknown_frame_index_max', frame_idx)
      continue
    if _AAC_PREV_GEN_DISCARD_PLAIN_RE.search(message) or (
        pid == current['_pid'] and
        _AAC_PREV_GEN_DISCARD_CCODEC_RE.search(message)):
      current['aac_prev_gen_discards'] += 1
      continue

    if pid != current['_pid']:
      continue

    found = _ITERATION_RE.search(message)
    if found:
      # The line of iteration N belongs to the last player created before it;
      # earlier players without a line lost theirs. Guard empty `unlabelled`
      # when an iteration never called SbPlayerCreate, lost its create line, or
      # logged a watchdog line before the end-of-iteration line.
      if unlabelled:
        unlabelled[-1]['iteration'] = int(found.group(1))
        unlabelled.clear()
      continue

    if current['_worker_tid'] is None and (
        '[player_worker/' in message or 'Seek to ' in message or
        'CreateAudioMediaCodec:' in message or '`ndk_audio_mode` is set to'
        in message or 'Audio codec prepare started.' in message or
        'Audio codec attached:' in message):
      current['_worker_tid'] = tid

    if ('Seek to ' in message or
        'AaudioAudioSink (Pull Mode) creating asynchronously' in message):
      current['_can_create_sink'] = True

    offset = now_ms - current['_create_ms']
    if offset < 0:
      offset += _DAY_MS

    def first(column: str, value: Any = offset) -> None:
      if current[column] is None:
        current[column] = value

    if 'Audio codec prepare started.' in message:
      first('audio_prepare_started_ms')
      continue
    found = _AUDIO_PREPARED_RE.search(message)
    if found:
      first('audio_prepared_ms')
      if current['audio_prepare_ok'] is None:
        ints = _parse_int_fields(found.group(1))
        bools = _parse_bool_fields(found.group(1))
        current['audio_prepare_create_ms'] = ints.get('create(msec)')
        current['audio_prepare_configure_ms'] = ints.get('configure(msec)')
        current['audio_prepare_ok'] = bools.get('ok')
      continue
    found = _AUDIO_ATTACHED_RE.search(message)
    if found:
      first('audio_attached_ms')
      if current['audio_attach_ok'] is None:
        ints = _parse_int_fields(found.group(1))
        bools = _parse_bool_fields(found.group(1))
        current['audio_attach_start_ms'] = ints.get('start(msec)')
        current['audio_waited_for_worker_ms'] = ints.get(
            'waited_for_worker(msec)')
        current['audio_since_prepare_started_ms'] = ints.get(
            'since_prepare_started(msec)')
        current['audio_parked_buffers'] = ints.get('parked_buffers')
        current['audio_parked_eos'] = bools.get('parked_end_of_stream')
        current['audio_async_fallback'] = bools.get('fallback')
        current['audio_attach_ok'] = bools.get('ok')
      continue

    found = _AUDIO_DECODER_SUMMARY_RE.search(message)
    if found:
      tail = found.group(1)
      ints = _parse_int_fields(tail)
      reason_match = _REASON_VALUE_RE.search(tail)
      reason = reason_match.group(1) if reason_match else None
      current['audio_decoder_summaries'] += 1
      if reason == 'reset':
        current['audio_decoder_resets'] += 1
      _accumulate_sum(current, 'audio_decode_calls', ints.get('decode_calls'))
      _accumulate_sum(current, 'audio_inputs_written',
                      ints.get('inputs_written'))
      _accumulate_sum(current, 'audio_outputs_read', ints.get('outputs_read'))
      _accumulate_max(current, 'audio_peak_pending_work',
                      ints.get('peak_pending_work'))
      _accumulate_sum(current, 'audio_consumed_deferred',
                      ints.get('consumed_deferred'))
      continue
    found = _AUDIO_RENDERER_SUMMARY_RE.search(message)
    if found:
      tail = found.group(1)
      ints = _parse_int_fields(tail)
      reason_match = _REASON_VALUE_RE.search(tail)
      reason = reason_match.group(1) if reason_match else None
      current['audio_renderer_summaries'] += 1
      if reason == 'seek':
        current['audio_renderer_seeks'] += 1
      _accumulate_sum(current, 'audio_renderer_write_calls',
                      ints.get('write_calls'))
      _accumulate_sum(current, 'audio_renderer_samples_written',
                      ints.get('samples_written'))
      _accumulate_max(current, 'audio_pre_first_output_samples',
                      ints.get('pre_first_output_samples'))
      _accumulate_sum(current, 'audio_renderer_frames_decoded',
                      ints.get('frames_decoded'))
      continue

    found = _CREATING_DECODER_RE.search(message)
    if found:
      decoder_name = found.group(1)
      slot = classify_decoder_name(decoder_name) or 'unknown'
      current['_pending_decoders'][slot] = (offset, decoder_name, tid)
      continue
    for kind in ('audio', 'video'):
      if f'Create{kind.capitalize()}MediaCodec:' in message:
        if kind == 'audio':
          current['audio_decoder_creates'] += 1
        current['_can_create_sink'] = True
        pending_map = current['_pending_decoders']
        pending = pending_map.get(kind)
        used_slot = kind
        if pending is None:
          pending = pending_map.get('unknown')
          used_slot = 'unknown'
        if current[f'{kind}_codec_end_ms'] is None:
          if pending is not None:
            current[f'{kind}_codec_start_ms'] = pending[0]
            current[f'{kind}_codec'] = pending[1]
            current[f'_{kind}_creating_tid'] = pending[2]
          current[f'{kind}_codec_end_ms'] = offset
        pending_map[kind] = None
        if used_slot == 'unknown':
          pending_map['unknown'] = None
        break
    else:
      found = _FIRST_IO_RE.search(message)
      if found:
        current['_can_create_sink'] = True
        first(f"{found.group(2)}_first_"
              f"{'input' if found.group(1).startswith('input') else 'output'}"
              '_ms')
        continue
      found = _PREROLL_RE.search(message)
      if found:
        if current['preroll_outcome'] is None:
          values = _parse_int_fields(found.group(2))
          path_match = _PATH_VALUE_RE.search(found.group(2))
          current['preroll_outcome'] = found.group(1)
          current['preroll_path'] = path_match.group(1) if path_match else None
          current['preroll_decoded_frames'] = values.get('decoded_frames')
          current['preroll_input_buffers_sent'] = values.get(
              'input_buffers_sent')
          current['preroll_elapsed_since_seek_ms'] = values.get(
              'elapsed_since_seek(msec)')
        continue
      found = _TEARDOWN_RE.search(message)
      if found:
        # Ignore a late async teardown from the previous player before this
        # player has created its own video codec; otherwise the last teardown of
        # this player counts (a codec can be torn down and recreated).
        if current['video_codec_end_ms'] is not None:
          current['teardown_inputs_written'] = int(found.group(1))
          current['teardown_decoded_frames'] = int(found.group(2))
        continue
      if 'Audio prerolled.' in message:
        if current['audio_prerolled_ms'] is None:
          current['audio_prerolled_ms'] = offset
          if current['video_prerolled_ms'] is not None:
            current['last_prerolled'] = 'audio'
      elif 'Video prerolled.' in message:
        if current['video_prerolled_ms'] is None:
          current['video_prerolled_ms'] = offset
          if current['audio_prerolled_ms'] is not None:
            current['last_prerolled'] = 'video'
      elif 'Destroying SbPlayerPrivateImpl' in message:
        first('destroy_start_ms')
      elif ('[player_worker/' in message and
            'Creating audio sink starts at' in message):
        if current['audio_sink'] is None:
          current['audio_sink'] = 'audiotrack'
        first('audio_sink_created_ms')
      elif 'AaudioAudioSink (Pull Mode) created' in message:
        # Ignore a late async AAudio open from the previous player arriving
        # before this player has started seeking or requested its own sink.
        if current['_can_create_sink']:
          if current['audio_sink'] is None:
            current['audio_sink'] = 'aaudio_pull'
          first('audio_sink_created_ms')

  for player in players:
    worker_tid = player.get('_worker_tid')
    for kind in ('audio', 'video'):
      creating_tid = player.get(f'_{kind}_creating_tid')
      if creating_tid is not None and worker_tid is not None:
        player[f'{kind}_codec_on_worker'] = creating_tid == worker_tid
    trig_to_create = player.get('trigger_to_create_ms')
    if trig_to_create is not None:
      if player.get('video_codec_start_ms') is not None:
        player['trigger_to_video_codec_start_ms'] = (
            trig_to_create + player['video_codec_start_ms'])
      if player.get('video_codec_end_ms') is not None:
        player['trigger_to_video_codec_end_ms'] = (
            trig_to_create + player['video_codec_end_ms'])
    for key in [key for key in player if key.startswith('_')]:
      del player[key]
  return players


def derived_durations(player: Dict[str, Any]) -> Dict[str, Optional[float]]:
  """The DERIVED durations of one player; None where a line is missing."""
  result: Dict[str, Optional[float]] = {}
  for key, _, start, end in DERIVED:
    start_ms = 0 if start is None else player.get(start)
    end_ms = player.get(end)
    result[key] = (None if start_ms is None or end_ms is None else
                   float(end_ms - start_ms))
  return result


def _median(values: Sequence[float]) -> Optional[float]:
  return round(statistics.median(values), 3) if values else None


def _max_int(values: Sequence[int]) -> Optional[int]:
  return int(max(values)) if values else None


def _present_ints(players: Sequence[Dict[str, Any]], key: str) -> List[int]:
  return [int(p[key]) for p in players if p.get(key) is not None]


def _which_prerolled_last(player: Dict[str, Any]) -> str:
  diff = player['video_prerolled_ms'] - player['audio_prerolled_ms']
  if diff < 0:
    return 'audio'
  if diff > 0:
    return 'video'
  return player.get('last_prerolled') or 'video'


def summarize_players(
    players: Sequence[Dict[str, Any]],
    ok_iterations: Optional[Iterable[int]] = None,
) -> Dict[str, Any]:
  """Medians and counts over the players of iterations >= 1.

  If `ok_iterations` is given, only players of those iterations are used.
  Players without an iteration (their line was lost) are left out and
  counted.
  """
  allowed = None if ok_iterations is None else set(ok_iterations)
  used = [
      p for p in players
      if p['iteration'] is not None and p['iteration'] >= 1 and
      (allowed is None or p['iteration'] in allowed)
  ]
  durations: Dict[str, Any] = {}
  for key, label, _, _ in DERIVED:
    values = [
        value for value in (derived_durations(p)[key] for p in used)
        if value is not None
    ]
    durations[key] = {
        'label': label,
        'n': len(values),
        'median': _median(values)
    }

  def _histogram(values: Iterable[Optional[int]]) -> Dict[str, int]:
    counts: Dict[str, int] = {}
    for value in values:
      if value is not None:
        counts[str(value)] = counts.get(str(value), 0) + 1
    return {key: counts[key] for key in sorted(counts, key=int)}

  timeouts = [p for p in used if p['preroll_outcome'] == 'timeout']
  completes = [p for p in used if p['preroll_outcome'] == 'complete']
  teardown = [
      p['teardown_decoded_frames']
      for p in used
      if p['teardown_decoded_frames'] is not None
  ]

  decoded = [
      p['preroll_decoded_frames']
      for p in used
      if p['preroll_decoded_frames'] is not None
  ]
  both_prerolled = [
      p for p in used if p['video_prerolled_ms'] is not None and
      p['audio_prerolled_ms'] is not None
  ]
  # Video prerolled minus audio prerolled: negative if audio came last.
  slacks = [
      float(p['video_prerolled_ms'] - p['audio_prerolled_ms'])
      for p in both_prerolled
  ]

  def _to_prerolled(group: Sequence[Dict[str, Any]]) -> Optional[float]:
    return _median([
        float(p['video_prerolled_ms'])
        for p in group
        if p['video_prerolled_ms'] is not None
    ])

  return {
      'version':
          PHASES_VERSION,
      'players':
          len(players),
      'players_used':
          len(used),
      'players_without_iteration':
          sum(1 for p in players if p['iteration'] is None),
      'durations':
          durations,
      'preroll': {
          'complete':
              len(completes),
          'timeout':
              len(timeouts),
          'not_logged':
              len(used) - len(completes) - len(timeouts),
          'paths':
              _histogram_text(p.get('preroll_path') for p in timeouts),
          'decoded_frames_at_timeout':
              _histogram(p['preroll_decoded_frames'] for p in timeouts),
          'create_to_video_prerolled_ms_complete':
              _to_prerolled(completes),
          'create_to_video_prerolled_ms_timeout':
              _to_prerolled(timeouts),
          # Frames decoded when the video prerolled, timer or not.
          'decoded_frames': {
              'n': len(decoded),
              'median': _median([float(value) for value in decoded]),
              'exactly_1': sum(1 for value in decoded if value == 1),
          },
          # Which stream prerolled last, and by how much; ties broken by log
          # line order.
          'last': {
              'audio':
                  sum(1 for p in both_prerolled
                      if _which_prerolled_last(p) == 'audio'),
              'video':
                  sum(1 for p in both_prerolled
                      if _which_prerolled_last(p) == 'video'),
              'slack_ms_median':
                  _median([abs(slack) for slack in slacks]),
          },
      },
      'teardown': {
          # None logged by binaries from before the teardown line existed.
          'logged': len(teardown),
          'decoded_frames_le_1': sum(1 for value in teardown if value <= 1),
          'decoded_frames_median': _median([float(v) for v in teardown]),
      },
      'audio_codecs':
          _histogram_text(p['audio_codec'] for p in used),
      'video_codecs':
          _histogram_text(p['video_codec'] for p in used),
      'audio_codec_on_worker': {
          'on_worker':
              sum(1 for p in used if p.get('audio_codec_on_worker') is True),
          'off_worker':
              sum(1 for p in used if p.get('audio_codec_on_worker') is False),
      },
      'video_codec_on_worker': {
          'on_worker':
              sum(1 for p in used if p.get('video_codec_on_worker') is True),
          'off_worker':
              sum(1 for p in used if p.get('video_codec_on_worker') is False),
      },
      'audio_async': {
          'prepare_started':
              sum(1 for p in used
                  if p.get('audio_prepare_started_ms') is not None),
          'prepared_ok':
              sum(1 for p in used if p.get('audio_prepare_ok') is True),
          'prepared_failed':
              sum(1 for p in used if p.get('audio_prepare_ok') is False),
          'attached':
              sum(1 for p in used if p.get('audio_attached_ms') is not None),
          'attach_ok':
              sum(1 for p in used if p.get('audio_attach_ok') is True),
          'fallback':
              sum(1 for p in used if p.get('audio_async_fallback') is True),
          'parked_buffers_gt_0':
              sum(1 for p in used if (p.get('audio_parked_buffers') or 0) > 0),
          'parked_eos':
              sum(1 for p in used if p.get('audio_parked_eos') is True),
          'create_ms_median':
              _median([
                  float(p['audio_prepare_create_ms'])
                  for p in used
                  if p.get('audio_prepare_create_ms') is not None
              ]),
          'configure_ms_median':
              _median([
                  float(p['audio_prepare_configure_ms'])
                  for p in used
                  if p.get('audio_prepare_configure_ms') is not None
              ]),
          'start_ms_median':
              _median([
                  float(p['audio_attach_start_ms'])
                  for p in used
                  if p.get('audio_attach_start_ms') is not None
              ]),
          'waited_for_worker_ms_median':
              _median([
                  float(p['audio_waited_for_worker_ms'])
                  for p in used
                  if p.get('audio_waited_for_worker_ms') is not None
              ]),
          'since_prepare_started_ms_median':
              _median([
                  float(p['audio_since_prepare_started_ms'])
                  for p in used
                  if p.get('audio_since_prepare_started_ms') is not None
              ]),
      },
      'audio_backpressure':
          _summarize_audio_backpressure(used, players),
      'trigger':
          _summarize_trigger_timings(players),
  }


def _summarize_trigger_timings(
    all_players: Sequence[Dict[str, Any]],) -> Dict[str, Any]:
  """Summarizes trigger->create and trigger->video_codec latencies."""
  triggered = [
      p for p in all_players if p.get('trigger_to_create_ms') is not None
  ]
  return {
      'players':
          len(triggered),
      'trigger_to_create_ms_median':
          _median([float(p['trigger_to_create_ms']) for p in triggered]),
      'trigger_to_video_codec_start_ms_median':
          _median([
              float(p['trigger_to_video_codec_start_ms'])
              for p in triggered
              if p.get('trigger_to_video_codec_start_ms') is not None
          ]),
      'trigger_to_video_codec_end_ms_median':
          _median([
              float(p['trigger_to_video_codec_end_ms'])
              for p in triggered
              if p.get('trigger_to_video_codec_end_ms') is not None
          ]),
  }


def _summarize_audio_backpressure(
    used: Sequence[Dict[str, Any]],
    all_players: Sequence[Dict[str, Any]],
) -> Dict[str, Any]:
  """Cell-level audio queue/backpressure medians, maxes, and counts."""
  decode_calls = _present_ints(used, 'audio_decode_calls')
  inputs_written = _present_ints(used, 'audio_inputs_written')
  outputs_read = _present_ints(used, 'audio_outputs_read')
  peak_pending = _present_ints(used, 'audio_peak_pending_work')
  consumed_deferred = _present_ints(used, 'audio_consumed_deferred')
  write_calls = _present_ints(used, 'audio_renderer_write_calls')
  samples_written = _present_ints(used, 'audio_renderer_samples_written')
  pre_first_output = _present_ints(used, 'audio_pre_first_output_samples')
  frames_decoded = _present_ints(used, 'audio_renderer_frames_decoded')
  creates = [int(p.get('audio_decoder_creates') or 0) for p in used]
  resets = [int(p.get('audio_decoder_resets') or 0) for p in used]
  renderer_seeks = [int(p.get('audio_renderer_seeks') or 0) for p in used]
  c2_maxes = _present_ints(used, 'c2_unknown_frame_index_max')
  all_c2_maxes = _present_ints(all_players, 'c2_unknown_frame_index_max')

  return {
      'decoder_summary_players':
          sum(1 for p in used if (p.get('audio_decoder_summaries') or 0) > 0),
      'renderer_summary_players':
          sum(1 for p in used if (p.get('audio_renderer_summaries') or 0) > 0),
      'audio_decoder_creates_total':
          sum(creates),
      'audio_decoder_creates_per_player_median':
          _median([float(v) for v in creates]),
      'audio_decoder_creates_per_player_max':
          _max_int(creates),
      'audio_decoder_resets_total':
          sum(resets),
      'audio_decoder_resets_per_player_median':
          _median([float(v) for v in resets]),
      'audio_decode_calls_median':
          _median([float(v) for v in decode_calls]),
      'audio_decode_calls_max':
          _max_int(decode_calls),
      'audio_inputs_written_median':
          _median([float(v) for v in inputs_written]),
      'audio_inputs_written_max':
          _max_int(inputs_written),
      'audio_outputs_read_median':
          _median([float(v) for v in outputs_read]),
      'audio_outputs_read_max':
          _max_int(outputs_read),
      'audio_peak_pending_work_median':
          _median([float(v) for v in peak_pending]),
      'audio_peak_pending_work_max':
          _max_int(peak_pending),
      'audio_consumed_deferred_median':
          _median([float(v) for v in consumed_deferred]),
      'audio_consumed_deferred_max':
          _max_int(consumed_deferred),
      'audio_consumed_deferred_total':
          sum(consumed_deferred) if consumed_deferred else None,
      'audio_renderer_seeks_total':
          sum(renderer_seeks),
      'audio_renderer_seeks_per_player_median':
          _median([float(v) for v in renderer_seeks]),
      'audio_renderer_write_calls_median':
          _median([float(v) for v in write_calls]),
      'audio_renderer_write_calls_max':
          _max_int(write_calls),
      'audio_renderer_samples_written_median':
          _median([float(v) for v in samples_written]),
      'audio_renderer_samples_written_max':
          _max_int(samples_written),
      'audio_pre_first_output_samples_median':
          _median([float(v) for v in pre_first_output]),
      'audio_pre_first_output_samples_max':
          _max_int(pre_first_output),
      'audio_renderer_frames_decoded_median':
          _median([float(v) for v in frames_decoded]),
      'audio_renderer_frames_decoded_max':
          _max_int(frames_decoded),
      'c2_unknown_frame_index_count':
          sum(int(p.get('c2_unknown_frame_index_count') or 0) for p in used),
      'players_with_c2_unknown_frame_index':
          sum(1 for p in used
              if (p.get('c2_unknown_frame_index_count') or 0) > 0),
      'c2_unknown_frame_index_max':
          _max_int(c2_maxes),
      'aac_prev_gen_discards':
          sum(int(p.get('aac_prev_gen_discards') or 0) for p in used),
      'players_with_aac_prev_gen_discards':
          sum(1 for p in used if (p.get('aac_prev_gen_discards') or 0) > 0),
      'cell_c2_unknown_frame_index_count':
          sum(
              int(p.get('c2_unknown_frame_index_count') or 0)
              for p in all_players),
      'cell_c2_unknown_frame_index_max':
          _max_int(all_c2_maxes),
      'cell_aac_prev_gen_discards':
          sum(int(p.get('aac_prev_gen_discards') or 0) for p in all_players),
  }


def _histogram_text(values: Iterable[Optional[str]]) -> Dict[str, int]:
  counts: Dict[str, int] = {}
  for value in values:
    if value is not None:
      counts[value] = counts.get(value, 0) + 1
  return {key: counts[key] for key in sorted(counts)}


def extract_from_file(logcat_path: str) -> List[Dict[str, Any]]:
  """extract_players() of a file; raises OSError if unreadable."""
  with open(logcat_path, 'r', encoding='utf-8', errors='replace') as log_file:
    return extract_players(log_file)


def _format_csv_cell(value: Any) -> Any:
  if value is None:
    return ''
  if value is True:
    return 'true'
  if value is False:
    return 'false'
  return value


def write_csv(players: Sequence[Dict[str, Any]], out_file: Any) -> None:
  """Writes the per-player table, one row per player in log order."""
  writer = csv.writer(out_file, lineterminator='\n')
  writer.writerow(COLUMNS)
  for player in players:
    writer.writerow(
        [_format_csv_cell(player.get(column)) for column in COLUMNS])


def main(argv: List[str]) -> int:
  if len(argv) != 1:
    print(__doc__, file=sys.stderr)
    return 2
  write_csv(extract_from_file(argv[0]), sys.stdout)
  return 0


if __name__ == '__main__':
  sys.exit(main(sys.argv[1:]))
