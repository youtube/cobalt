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
"""Summarizes SbPlayer Android endurance bundles into JSON and Markdown reports.

Reads a matrix JSON file and a directory of collected bundles, computes per-cell
steady-state latency distributions, within-cell startup/teardown drift, periodic
package PSS deltas, CPU load, memory and dropped-frame metrics of the test
process, CPU load of the codec service processes and system memory from the
out-of-process samples, counts of codec events in logcat, per-cell threshold
findings, optional paired ON minus OFF comparisons when pairs are declared, and
the spread of each headline metric across the runs of `repeat` cells.
"""

import argparse
import bisect
import collections
import csv
import datetime
import glob
import json
import math
import os
import re
import statistics
import sys
from typing import Any, Dict, List, Optional, Sequence, Set, Tuple

try:
  import endurance_audio_facts
except ImportError:  # Copied without its sibling file: the rest still works.
  endurance_audio_facts = None
try:
  import endurance_startup_phases
except ImportError:
  endurance_startup_phases = None

BASE_METRICS = ('create_ms', 'create_to_presenting_ms', 'destroy_ms', 'gap_ms')
SEEK_METRICS = ('seek_median_ms', 'seek_max_ms')
ALL_METRICS = BASE_METRICS + SEEK_METRICS
# Columns appended to results.csv for CPU, memory and the playback phase.
# Bundles collected before they existed have none of them.
RESOURCE_COLUMNS = (
    'startup_wall_ms',
    'startup_cpu_ms',
    'seek_wall_ms',
    'seek_cpu_ms',
    'playback_wall_ms',
    'playback_cpu_ms',
    'playback_media_ms',
    'playback_loops',
    'playback_total_video_frames',
    'playback_dropped_video_frames',
    'rss_kb',
    'rss_peak_kb',
    'mem_available_kb',
    'playback_video_switches',
    'concurrent_alive',
    'concurrent_overlap_ms',
    'prev_overlap_destroy_ms',
    'playback_video_frames_due',
    'playback_video_frames_presented',
    'playback_video_first_frame_only',
    'playback_video_samples_written',
    'playback_video_samples_consumed',
    'playback_video_samples_consumed_preroll',
    'trigger_wait_ms',
    'trigger_to_create_ms',
    'trigger_to_initialized_ms',
    'trigger_to_presenting_ms',
    'playback_video_frames_rendered',
    'playback_video_frames_released',
    'playback_video_frames_dropped_codec',
    'playback_video_output_latency_n',
    'playback_video_output_latency_unknown',
    'playback_video_output_frames',
)

_TEST_PROCESS_NAME = 'org.chromium.native_test:test_process'
# How far outside the test's first and last CSV rows an out-of-process sample
# may be and still be used. The sample requested when the last row arrives is
# taken within about a second of the end of the test.
_WINDOW_START_SLACK_SEC = 0.5
_WINDOW_END_SLACK_SEC = 1.5

LogPattern = collections.namedtuple(
    'LogPattern', ['key', 'regex', 'test_process_only', 'label'])

# Events counted in logcat.txt, one count per pattern. To count something new,
# add a row: `key` names the count in the JSON, `regex` is searched in the
# message part of each `logcat -v threadtime` line, and `test_process_only`
# restricts the count to lines logged by the test process (use False for lines
# that system services log on its behalf). C++ and Java log the creation of a
# video codec separately; both are counted because logd may drop either.
LOG_PATTERNS = (
    LogPattern('video_codec_create_cpp', r'CreateVideoMediaCodec:', True,
               'Video codec creations (C++ `CreateVideoMediaCodec:`)'),
    LogPattern(
        'decoder_create_java', r'Creating "[^"]+" decoder\.', True,
        'Decoder creations, audio and video (Java `Creating "..." '
        'decoder.`)'),
    LogPattern(
        'hw_decoder_create_java',
        r'Creating "(?!(?i:c2\.android\.|c2\.google\.|omx\.google\.))[^"]+" '
        r'decoder\.', True,
        'Hardware decoder creations (Java, names not starting with '
        '`c2.android.`, `c2.google.` or `omx.google.` in any case)'),
    LogPattern(
        'ndk_codec_create', r'NdkMediaCodec created: decoder=', True,
        'Codec creations through the NDK (`NdkMediaCodec created:`), '
        'which log neither of the lines above'),
    LogPattern('codec_reinit', r'Reinitializing codec', True,
               'Codec re-initializations (`Reinitializing codec`)'),
    LogPattern('mediacodec_reclaim', r'MediaCodec::reclaim\(', True,
               '`MediaCodec::reclaim` calls in the test process'),
    LogPattern(
        'resource_reclaim',
        r'reclaimResource|[Rr]eclaim(?:ed|ing)? (?:resource|codec)|'
        r'ResourceManager\w*\s*: .*reclaim', False,
        'Resource reclaim lines from any process'),
    LogPattern(
        'codec_create_retry', r'(?i:\bretry(?:ing)?\b.*\b(?:codec|decoder)\b|'
        r'\b(?:codec|decoder)\b.*\bretry(?:ing)?\b)', True,
        'Codec creation retries (any line with "retry" and "codec"/"decoder")'),
    LogPattern(
        'codec_error', r'OnMediaCodecError|MediaCodecDecoder encountered|'
        r'Failed to (?:create|configure|start|flush)\b.*codec|'
        r'Cannot configure the (?:video|audio) codec|CodecException|'
        r'MEDIA_CODEC_ERROR', True, 'Codec error lines'),
    LogPattern(
        'codec_release_timeout',
        r'forcing the release of codec|failed to enter Loaded state', False,
        'Codec teardown that the framework had to force (`forcing the release '
        'of codec`, `failed to enter Loaded state`), from any process'),
    LogPattern('video_frame_dropped', r'Video frame dropped:', True,
               'Dropped-frame warnings (`Video frame dropped:`)'),
    LogPattern(
        'endurance_iteration', r'Endurance iteration \d+ \(', True,
        'Per-iteration lines of the test (one per CSV row if no log '
        'line was dropped)'),
    LogPattern('logd_chatty', r'^chatty\s*: ', False,
               '`chatty` lines (logd dropped or collapsed lines)'),
)
TaggedLine = collections.namedtuple(
    'TaggedLine', ['key', 'regex', 'breakdown_field', 'numeric_fields'])

# Log lines of the test process that carry a tag, counted per tag. To follow a
# new kind of line, add a row: `regex` must have a group named `tag`;
# `breakdown_field`, if set, names a `<field>=<value>` item of the line by
# whose value each tag's count is broken down; `numeric_fields` names
# `<field>=<number>` items whose values are summarized (negative values mean
# "not measured" and are left out).
TAGGED_LINES = (
    TaggedLine('reuse_video_codec', r'ReuseVideoCodec: (?P<tag>\w+)', 'reason',
               ()),
    TaggedLine('skipped_codec_flush',
               r'Skipped MediaCodec flush in destructor: type=(?P<tag>\w+)',
               None, ()),
    TaggedLine('push_blank_buffers_on_stop',
               r'PushBlankBuffersOnStop: (?P<tag>set|released)\b', None,
               ('stop_ms', 'release_ms')),
)
_LOG_PREFILTER_RE = re.compile('|'.join(
    f'(?:{regex})' for regex in [p.regex for p in LOG_PATTERNS] +
    [t.regex.replace('?P<tag>', '') for t in TAGGED_LINES]
    if not regex.startswith('^')) +
                               r'|chatty|Start proc|player_endurance_test\.cc')
_THREADTIME_RE = re.compile(
    r'^(\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\s+(\d+)\s+(\d+)\s+[A-Z]\s+(.*)$')
_THREADTIME_HEAD_RE = re.compile(
    r'^(\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\s+(\d+)\s+(\d+)\s')
# Lines of one event that are at most this far apart are one episode.
_EPISODE_GAP_SEC = 5.0
# Patterns whose lines come in groups per event, also counted as episodes.
_EPISODE_PATTERN_KEYS = ('codec_release_timeout',)
_BLOCKING_RECLAIM_THRESHOLDS_MS = (50, 400, 1500)
# The creation counts that are also split by where in the iteration they fall.
_CREATION_PATTERN_KEYS = ('video_codec_create_cpp', 'hw_decoder_create_java',
                          'ndk_codec_create')
_START_PROC_RE = re.compile(r'Start proc (\d+):' +
                            re.escape(_TEST_PROCESS_NAME) + r'/')
_CHATTY_EXPIRE_RE = re.compile(r'(?:expire|identical) (\d+) lines?')

# Below this many values, reports list the values instead of percentiles.
SMALL_N = 5

DEFAULT_STALL_MS = 1500.0
DEFAULT_PSS_GROWTH_MB = 20.0
DEFAULT_DRIFT_MS = 50.0
DEFAULT_DRIFT_PCT = 25.0

_CELL_NAME_RE = re.compile(r'^[A-Za-z0-9][A-Za-z0-9._-]*$')
_RESERVED_NAMES = frozenset({'_incomplete'})
_VALID_OUTPUT_MODES = frozenset({'punch_out', 'decode_to_texture'})
_VALID_COLOR_MODES = frozenset({'default', 'hdr10', 'bt601', 'abr_bt709_bt601'})
_VALID_ARMS = frozenset({'off', 'on'})
_VALID_LOGCAT_MODES = frozenset({'stream', 'dump'})
_VALID_ABORT_PHASES = frozenset({
    'none',
    'creating',
    'initialized',
    'preroll',
    'seeking',
    'cycle',
})
_VALID_CONCURRENT_MODES = frozenset({'none', 'holder', 'overlap'})
_DEFAULT_TRIGGER_TIMEOUT_MS = 120000
EXPECTED_STRESS_STATUSES = frozenset({
    'aborted_creating',
    'aborted_initialized',
    'aborted_preroll',
    'aborted_seeking',
    'abandoned',
    'seek_abandoned',
    'surface_lost',
})
FIELD_SIGNATURE_PATTERNS = (
    ('reinit_start_failed',
     re.compile(r'Failed to reinitialize codec with error:.*start failed'),
     'test'),
    ('reinit_failed',
     re.compile(
         r'Failed to reinitialize codec\b(?!.*Video surface does not exist)'),
     'test'),
    ('init_start_failed',
     re.compile(
         r'Failed to initialize video decoder with error:.*start failed'),
     'test'),
    ('start_failed', re.compile(r'\bstart failed\b'), 'codec_or_test'),
    ('omx_hardware_0x80001009', re.compile(r'\b0x80001009\b|-2147479543\b'),
     'hex_error'),
    ('omx_insufficient_resources_0x80001000',
     re.compile(r'\b0x80001000\b|-2147479552\b'), 'hex_error'),
    ('omx_resources_preempted_0x80001013',
     re.compile(r'\b0x80001013\b|-2147479533\b'), 'hex_error'),
    ('no_memory_0xfffffff4', re.compile(r'\b0xfffffff4\b|\bNO_MEMORY\b'),
     'hex_error'),
    ('queue_input_status_10',
     re.compile(
         r'queue(?:Secure)?InputBuffer.*status[=: ]+10\b|\bMEDIA_CODEC_ERROR\b'
     ), 'test'),
    ('on_media_codec_error', re.compile(r'\bOnMediaCodecError\b'), 'any'),
    ('error_neg_int_min', re.compile(r'\berror_neg_-2147483648\b'), 'any'),
    ('codec_reported_err_0x80000000',
     re.compile(r'Codec reported err\s+0x80000000\b'), 'any'),
    ('notify_event_fatal_error', re.compile(r'NotifyEvent\s+FatalError\b'),
     'any'),
    ('decode_fatal_error', re.compile(r'Decode Fatal Error\b'), 'any'),
)
_CODEC_CONTEXT_RE = re.compile(
    r'(?i:codec|decoder|omx|starboard|cobalt|illegalstateexception)')
_MEM_ADDRESS_LINE_RE = re.compile(
    r'(?i:\b(?:va|pa)\s*:\s*0x[0-9a-f]+\b|\bmma\s+map\b)')
_HEX_ERROR_CONTEXT_RE = re.compile(
    r'(?i:mediacodec|codecexception|omx(?:_error|error|\b)|'
    r'\bacodec\b|\bccodec\b|onerror|onmediacodecerror|error_neg_|'
    r'codec reported err|signalerror|starboard|sbplayer|cobalt|'
    r'mediacodecbridge|illegalstateexception)')
_ERROR_WORD_RE = re.compile(
    r'(?i:\berr(?:or)?\b|onerror|onmediacodecerror|signalerror|'
    r'omx_error|omxerror|error_neg_|codecexception|fatal|'
    r'\bfail(?:ed|ure)?\b|\bno_memory\b|preempted|insufficient|'
    r'illegalstateexception)')
_EXIT_INFO_BLOCK_RE = re.compile(r'^\s*ApplicationExitInfo\s+#(\d+):',
                                 re.MULTILINE)
_EXIT_INFO_KV_RE = re.compile(r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*)$')
_EXIT_INFO_REASON_CODE_FIRST_RE = re.compile(r'^(\d+)\s*(?:\(([^)]*)\))?')
_EXIT_INFO_REASON_NAME_FIRST_RE = re.compile(
    r'^([A-Za-z_][A-Za-z0-9_]*)\s*(?:\((\d+)\))?')
_LOGCAT_LMK_RE = re.compile(r'(?i:(?:lowmemorykiller|lmkd)\b.*' +
                            re.escape(_TEST_PROCESS_NAME) +
                            r'(?![\w:])|(?:ActivityManager|am_kill)\b.*' +
                            re.escape(_TEST_PROCESS_NAME) +
                            r'(?![\w:]).*\b(?:low[ _-]?memory|lmk)\b)')

ALLOWED_CELL_KEYS = frozenset({
    'name',
    'iterations',
    'video',
    'audio',
    'gap_ms',
    'seeks',
    'playback_ms',
    'output_mode',
    'color_mode',
    'experimental_features',
    'runner_timeout',
    'repeat',
    'pair',
    'arm',
    'run_if_any_failed',
    'run_if_any_stalled',
    'logcat_mode',
    'feed_first_write_delay_ms',
    'feed_samples_per_write',
    'feed_write_interval_ms',
    'max_video_resolution',
    'abort_phase',
    'abort_delay_ms',
    'abort_every',
    'present_timeout_ms',
    'abandon_retries',
    'seek_zero_every',
    'memory_ballast_mb',
    'cpu_load_threads',
    'cpu_duty_pct',
    'switch_videos',
    'switch_every_ms',
    'concurrent_mode',
    'holder_video',
    'holder_recreate_every',
    'overlap_ms',
    'min_presented_ratio',
    'start_trigger',
    'trigger_every',
    'trigger_timeout_ms',
    'screen_group',
    'screen_arm',
    'screen_baseline',
})


def _is_strict_int(value: Any) -> bool:
  return isinstance(value, int) and not isinstance(value, bool)


def _validate_earlier_refs(
    *,
    cell_name: str,
    index: int,
    key_name: str,
    refs: Any,
    seen_names: Dict[str, int],
    raw_matrix: Sequence[Any],
) -> None:
  """Validates a `run_if_any_*` list of earlier cell names."""
  if not isinstance(refs, list) or not refs:
    raise ValueError(
        f'Cell {cell_name!r}: "{key_name}" must be a non-empty list of earlier '
        'cell names.')
  for ref in refs:
    if not isinstance(ref, str) or not ref.strip():
      raise ValueError(
          f'Cell {cell_name!r}: "{key_name}" entries must be non-empty '
          'strings.')
    if ref not in seen_names or seen_names[ref] >= index:
      later_names = {
          c.get('name') for c in raw_matrix[index + 1:] if isinstance(c, dict)
      }
      if ref == cell_name or ref in later_names:
        raise ValueError(
            f'Cell {cell_name!r}: "{key_name}" references {ref!r}, which does '
            'not appear earlier in the matrix.')
      raise ValueError(
          f'Cell {cell_name!r}: "{key_name}" references unknown cell {ref!r}.')


def _validate_experimental_features_str(
    cell_name: str,
    features_str: str,
) -> None:
  """Validates Key=<int>(,Key=<int>)* syntax matching C++ flag parsing."""
  if not features_str:
    return
  seen_keys = set()
  for entry in features_str.split(','):
    if '=' not in entry or any(ch.isspace() for ch in entry):
      raise ValueError(
          f'Cell {cell_name!r}: malformed "experimental_features" entry '
          f'{entry!r} (expected Key=<integer>).')
    key, raw_val = entry.split('=', 1)
    if not key or not re.fullmatch(r'[+-]?\d+', raw_val):
      raise ValueError(
          f'Cell {cell_name!r}: malformed "experimental_features" entry '
          f'{entry!r} (expected Key=<integer>).')
    int_val = int(raw_val)
    if int_val < -(1 << 63) or int_val > (1 << 63) - 1:
      raise ValueError(
          f'Cell {cell_name!r}: "experimental_features" value out of int64 '
          f'range in {entry!r}.')
    if key in seen_keys:
      raise ValueError(
          f'Cell {cell_name!r}: duplicate "experimental_features" key {key!r}.')
    seen_keys.add(key)


def validate_matrix(raw_matrix: Any) -> List[Dict[str, Any]]:
  """Validates the parsed matrix JSON list and returns normalized cell dicts."""
  if not isinstance(raw_matrix, list) or not raw_matrix:
    raise ValueError('Matrix JSON must be a non-empty list of cell objects.')

  seen_names: Dict[str, int] = {}
  pairs: Dict[str, List[Tuple[str, str]]] = {}
  # Screen group -> (arm, cell name, is baseline) of its cells.
  screens: Dict[str, List[Tuple[str, str, bool]]] = {}
  validated: List[Dict[str, Any]] = []

  for index, raw_cell in enumerate(raw_matrix):
    if not isinstance(raw_cell, dict):
      raise ValueError(f'Cell at index {index} must be a JSON object.')

    unknown_keys = sorted(set(raw_cell.keys()) - ALLOWED_CELL_KEYS)
    if unknown_keys:
      cell_label = raw_cell.get('name', f'index {index}')
      joined_unknown = ', '.join(unknown_keys)
      raise ValueError(
          f'Cell {cell_label!r} has unknown key(s): {joined_unknown}')

    name = raw_cell.get('name')
    if not isinstance(name, str) or not name.strip() or name != name.strip():
      raise ValueError(
          f'Cell at index {index} must have a non-empty string "name" without '
          'leading or trailing whitespace.')
    if name in _RESERVED_NAMES or not _CELL_NAME_RE.match(name):
      raise ValueError(
          f'Cell name {name!r} is invalid; use alphanumeric, ".", "_", or "-".')
    if name in seen_names:
      raise ValueError(
          f'Duplicate cell name {name!r} at indices {seen_names[name]} and '
          f'{index}.')
    seen_names[name] = index

    if 'iterations' in raw_cell:
      iters = raw_cell['iterations']
      if not _is_strict_int(iters) or iters < 1:
        raise ValueError(
            f'Cell {name!r}: "iterations" must be an integer >= 1.')

    for non_neg_key in (
        'gap_ms',
        'seeks',
        'playback_ms',
        'runner_timeout',
        'feed_first_write_delay_ms',
        'feed_samples_per_write',
        'feed_write_interval_ms',
        'seek_zero_every',
        'switch_every_ms',
        'holder_recreate_every',
        'trigger_every',
    ):
      if non_neg_key in raw_cell:
        val = raw_cell[non_neg_key]
        if not _is_strict_int(val) or val < 0:
          raise ValueError(
              f'Cell {name!r}: "{non_neg_key}" must be an integer >= 0.')

    if 'abort_phase' in raw_cell:
      aphase = raw_cell['abort_phase']
      if not isinstance(aphase, str) or aphase not in _VALID_ABORT_PHASES:
        raise ValueError(f'Cell {name!r}: "abort_phase" must be one of '
                         f'{sorted(_VALID_ABORT_PHASES)}.')
    if 'abort_every' in raw_cell:
      aevery = raw_cell['abort_every']
      if not _is_strict_int(aevery) or aevery < 1:
        raise ValueError(
            f'Cell {name!r}: "abort_every" must be an integer >= 1.')
    for bounded_key, low, high in (
        ('abort_delay_ms', 0, 5000),
        ('present_timeout_ms', 0, 30000),
        ('abandon_retries', 0, 5),
        ('memory_ballast_mb', 0, 2048),
        ('cpu_load_threads', 0, 8),
        ('cpu_duty_pct', 1, 100),
    ):
      if bounded_key in raw_cell:
        bval = raw_cell[bounded_key]
        if not _is_strict_int(bval) or not low <= bval <= high:
          raise ValueError(
              f'Cell {name!r}: "{bounded_key}" must be an integer from '
              f'{low} to {high}.')

    if 'video' in raw_cell:
      video = raw_cell['video']
      if not isinstance(video, str) or not video.strip():
        raise ValueError(f'Cell {name!r}: "video" must be a non-empty string.')
      for part in video.split(','):
        if not part or any(ch.isspace() for ch in part):
          raise ValueError(
              f'Cell {name!r}: "video" has empty or whitespace clip entry in '
              f'{video!r}.')

    switch_videos = raw_cell.get('switch_videos', '')
    if 'switch_videos' in raw_cell:
      if not isinstance(switch_videos, str):
        raise ValueError(f'Cell {name!r}: "switch_videos" must be a string.')
      if switch_videos:
        for part in switch_videos.split(','):
          if not part or any(ch.isspace() for ch in part):
            raise ValueError(
                f'Cell {name!r}: "switch_videos" has empty or whitespace clip '
                f'entry in {switch_videos!r}.')
    switch_every_ms = raw_cell.get('switch_every_ms', 0)
    if switch_videos and switch_every_ms <= 0:
      raise ValueError(
          f'Cell {name!r}: "switch_every_ms" must be > 0 when "switch_videos" '
          'is set.')
    if switch_every_ms > 0 and not switch_videos:
      raise ValueError(
          f'Cell {name!r}: "switch_videos" must be set when "switch_every_ms" '
          '> 0.')

    concurrent_mode = raw_cell.get('concurrent_mode', 'none')
    if 'concurrent_mode' in raw_cell:
      if (not isinstance(concurrent_mode, str) or
          concurrent_mode not in _VALID_CONCURRENT_MODES):
        raise ValueError(f'Cell {name!r}: "concurrent_mode" must be one of '
                         f'{sorted(_VALID_CONCURRENT_MODES)}.')
    holder_video = raw_cell.get('holder_video', '')
    if 'holder_video' in raw_cell:
      if not isinstance(holder_video, str):
        raise ValueError(f'Cell {name!r}: "holder_video" must be a string.')
      if holder_video and (',' in holder_video or
                           any(ch.isspace() for ch in holder_video)):
        raise ValueError(
            f'Cell {name!r}: "holder_video" must be a single .dmp filename '
            f'without commas or whitespace: {holder_video!r}.')
    holder_recreate_every = raw_cell.get('holder_recreate_every', 0)
    overlap_ms = raw_cell.get('overlap_ms', 0)
    if 'overlap_ms' in raw_cell:
      if not _is_strict_int(overlap_ms) or not -5000 <= overlap_ms <= 30000:
        raise ValueError(
            f'Cell {name!r}: "overlap_ms" must be an integer from -5000 to '
            '30000.')
    if holder_video and concurrent_mode != 'holder':
      raise ValueError(f'Cell {name!r}: "holder_video" requires '
                       '"concurrent_mode": "holder".')
    if holder_recreate_every > 0 and concurrent_mode != 'holder':
      raise ValueError(f'Cell {name!r}: "holder_recreate_every" requires '
                       '"concurrent_mode": "holder".')
    if overlap_ms != 0 and concurrent_mode != 'overlap':
      raise ValueError(f'Cell {name!r}: "overlap_ms" requires '
                       '"concurrent_mode": "overlap".')
    if (concurrent_mode == 'overlap' and
        raw_cell.get('color_mode', 'default') == 'hdr10'):
      raise ValueError(
          f'Cell {name!r}: "color_mode": "hdr10" is not supported with '
          '"concurrent_mode": "overlap".')

    if 'min_presented_ratio' in raw_cell:
      min_ratio = raw_cell['min_presented_ratio']
      if (isinstance(min_ratio, bool) or not isinstance(min_ratio,
                                                        (int, float)) or
          not math.isfinite(min_ratio) or not 0.0 <= float(min_ratio) <= 1.0):
        raise ValueError(
            f'Cell {name!r}: "min_presented_ratio" must be a finite number in '
            '[0, 1].')

    start_trigger = raw_cell.get('start_trigger', 'none')
    if 'start_trigger' in raw_cell:
      if not isinstance(start_trigger, str):
        raise ValueError(f'Cell {name!r}: "start_trigger" must be a string.')
      if start_trigger not in ('none', 'surface'):
        if not start_trigger.startswith('file:'):
          raise ValueError(
              f'Cell {name!r}: "start_trigger" must be "none", "surface", or '
              '"file:<absolute_path>".')
        tpath = start_trigger[len('file:'):]
        if not tpath or not tpath.startswith('/') or any(
            ch.isspace() for ch in tpath):
          raise ValueError(
              f'Cell {name!r}: "start_trigger" file path must be an absolute '
              f'path without whitespace: {start_trigger!r}.')
    trigger_every = raw_cell.get('trigger_every', 0)
    if 'trigger_timeout_ms' in raw_cell:
      ttimeout = raw_cell['trigger_timeout_ms']
      if not _is_strict_int(ttimeout) or not 1 <= ttimeout <= 3600000:
        raise ValueError(
            f'Cell {name!r}: "trigger_timeout_ms" must be an integer from 1 to '
            '3600000.')
      if start_trigger == 'none' and ttimeout != _DEFAULT_TRIGGER_TIMEOUT_MS:
        raise ValueError(
            f'Cell {name!r}: "trigger_timeout_ms" requires "start_trigger".')
    if trigger_every > 0 and start_trigger == 'none':
      raise ValueError(
          f'Cell {name!r}: "trigger_every" requires "start_trigger".')

    if 'audio' in raw_cell:
      audio = raw_cell['audio']
      if not isinstance(audio, str) or any(ch.isspace() for ch in audio):
        raise ValueError(
            f'Cell {name!r}: "audio" must be a string without whitespace.')

    if 'output_mode' in raw_cell:
      mode = raw_cell['output_mode']
      if not isinstance(mode, str) or mode not in _VALID_OUTPUT_MODES:
        raise ValueError(f'Cell {name!r}: "output_mode" must be one of '
                         f'{sorted(_VALID_OUTPUT_MODES)}.')

    if 'color_mode' in raw_cell:
      cmode = raw_cell['color_mode']
      if not isinstance(cmode, str) or cmode not in _VALID_COLOR_MODES:
        raise ValueError(f'Cell {name!r}: "color_mode" must be one of '
                         f'{sorted(_VALID_COLOR_MODES)}.')

    if 'experimental_features' in raw_cell:
      exp_features = raw_cell['experimental_features']
      if not isinstance(exp_features, str):
        raise ValueError(
            f'Cell {name!r}: "experimental_features" must be a string.')
      _validate_experimental_features_str(name, exp_features)

    if 'repeat' in raw_cell:
      repeat_val = raw_cell['repeat']
      if not _is_strict_int(repeat_val) or repeat_val < 1:
        raise ValueError(f'Cell {name!r}: "repeat" must be an integer >= 1.')

    has_pair = 'pair' in raw_cell and raw_cell['pair'] is not None
    has_arm = 'arm' in raw_cell and raw_cell['arm'] is not None
    if has_pair != has_arm:
      raise ValueError(
          f'Cell {name!r}: "pair" and "arm" must be specified together.')
    if has_pair:
      pair_name = raw_cell['pair']
      arm_name = raw_cell['arm']
      if (not isinstance(pair_name, str) or not pair_name.strip() or
          pair_name != pair_name.strip() or not _CELL_NAME_RE.match(pair_name)):
        raise ValueError(
            f'Cell {name!r}: "pair" must be a valid identifier using '
            'alphanumeric, ".", "_", or "-".')
      if not isinstance(arm_name, str) or arm_name not in _VALID_ARMS:
        raise ValueError(
            f'Cell {name!r}: "arm" must be "off" or "on", got {arm_name!r}.')
      if 'repeat' in raw_cell:
        raise ValueError(f'Cell {name!r}: cannot combine "pair" with "repeat".')
      pairs.setdefault(pair_name, []).append((arm_name, name))

    if 'max_video_resolution' in raw_cell:
      resolution = raw_cell['max_video_resolution']
      if not isinstance(resolution, str) or not re.fullmatch(
          r'[1-9]\d*x[1-9]\d*', resolution):
        raise ValueError(
            f'Cell {name!r}: "max_video_resolution" must be a string like '
            '"1920x1920".')

    if 'logcat_mode' in raw_cell:
      if raw_cell['logcat_mode'] not in _VALID_LOGCAT_MODES:
        raise ValueError(f'Cell {name!r}: "logcat_mode" must be one of '
                         f'{sorted(_VALID_LOGCAT_MODES)}.')

    has_group = raw_cell.get('screen_group') is not None
    if has_group != (raw_cell.get('screen_arm') is not None):
      raise ValueError(
          f'Cell {name!r}: "screen_group" and "screen_arm" must be specified '
          'together.')
    if 'screen_baseline' in raw_cell and (
        not has_group or not isinstance(raw_cell['screen_baseline'], bool)):
      raise ValueError(
          f'Cell {name!r}: "screen_baseline" must be true or false, in a cell '
          'with "screen_group".')
    if has_group:
      for screen_key in ('screen_group', 'screen_arm'):
        value = raw_cell[screen_key]
        if not isinstance(value, str) or not _CELL_NAME_RE.match(value):
          raise ValueError(
              f'Cell {name!r}: "{screen_key}" must be a valid identifier '
              'using alphanumeric, ".", "_", or "-".')
      if has_pair or 'repeat' in raw_cell:
        raise ValueError(
            f'Cell {name!r}: cannot combine "screen_group" with "pair" or '
            '"repeat".')
      screens.setdefault(raw_cell['screen_group'], []).append(
          (raw_cell['screen_arm'], name, bool(raw_cell.get('screen_baseline'))))

    for cond_key in ('run_if_any_failed', 'run_if_any_stalled'):
      if cond_key in raw_cell:
        _validate_earlier_refs(
            cell_name=name,
            index=index,
            key_name=cond_key,
            refs=raw_cell[cond_key],
            seen_names=seen_names,
            raw_matrix=raw_matrix,
        )

    validated.append(dict(raw_cell))

  for pair_name, members in pairs.items():
    arms = [arm for arm, _ in members]
    if len(members) != 2 or sorted(arms) != ['off', 'on']:
      member_desc = ', '.join(
          f'{cell_name}({arm})' for arm, cell_name in members)
      raise ValueError(
          f'Pair {pair_name!r} must have exactly one "off" cell and one "on" '
          f'cell; got: {member_desc}.')

  for group_name, members in screens.items():
    arms = [arm for arm, _, _ in members]
    baselines = [cell_name for _, cell_name, baseline in members if baseline]
    if len(members) < 2 or len(set(arms)) != len(arms) or len(baselines) != 1:
      raise ValueError(
          f'Screen group {group_name!r} must have at least two cells with '
          'distinct "screen_arm" values, exactly one of them with '
          f'"screen_baseline": true; got arms {arms} and baselines '
          f'{baselines}.')

  return validated


def percentile_nearest_rank(values: Sequence[float], pct: float) -> float:
  """Nearest-rank percentile matching the C++ endurance harness."""
  if not values:
    return float('nan')
  ordered = sorted(values)
  idx = max(0,
            min(len(ordered) - 1,
                math.ceil((pct / 100.0) * len(ordered)) - 1))
  return ordered[idx]


def percentile_linear_interp(values: Sequence[float], pct: float) -> float:
  """Linearly interpolated percentile (matching numpy linear method)."""
  if not values:
    return float('nan')
  ordered = sorted(values)
  if len(ordered) == 1:
    return ordered[0]
  pos = (pct / 100.0) * (len(ordered) - 1)
  lo = int(math.floor(pos))
  hi = min(len(ordered) - 1, lo + 1)
  return ordered[lo] + (pos - lo) * (ordered[hi] - ordered[lo])


def load_authoritative_csv_rows(
    csv_path: str,) -> Tuple[int, List[Dict[str, Any]]]:
  """Returns `(raw_row_count, deduplicated_rows_by_iteration)`."""
  if not os.path.isfile(csv_path):
    return 0, []
  with open(csv_path, 'r', encoding='utf-8', errors='replace') as csv_file:
    data_lines = [
        line.strip()
        for line in csv_file
        if line.strip() and not line.strip().startswith('#')
    ]
  if not data_lines:
    return 0, []

  raw_count = 0
  by_iter: Dict[int, Dict[str, Any]] = {}
  for raw in csv.DictReader(data_lines):
    raw_count += 1
    try:
      iter_idx = int((raw.get('iteration') or '').strip())
    except ValueError:
      continue
    parsed: Dict[str, Any] = dict(raw)
    parsed['iter_int'] = iter_idx
    try:
      parsed['seeks_completed_int'] = int(
          (raw.get('seeks_completed') or '0').strip() or '0')
    except ValueError:
      parsed['seeks_completed_int'] = 0
    for col in ALL_METRICS + ('create_to_initialized_ms',):
      val_str = (raw.get(col) or '').strip()
      parsed[col] = float(val_str) if val_str != '' else None
    for col in RESOURCE_COLUMNS + (
        'start_epoch_ms', 'end_epoch_ms', 'playback_written_video_frames',
        'playback_steady_media_ms', 'playback_steady_wall_ms',
        'playback_steady_spans', 'playback_early_dropped_video_frames',
        'playback_steady_rate', 'playback_steady_max_residual_ms'):
      try:
        parsed[col] = float((raw.get(col) or '').strip())
      except ValueError:
        parsed[col] = None
    by_iter[iter_idx] = parsed
  return raw_count, [by_iter[k] for k in sorted(by_iter)]


def summarize_metric(
    rows: Sequence[Dict[str, Any]],
    col: str,
) -> Dict[str, Optional[float]]:
  """Computes summary statistics over `status == 'ok'` rows for `col`."""
  return summarize_values([
      r[col] for r in rows if r.get('status') == 'ok' and r.get(col) is not None
  ])


def summarize_values(
    vals: Sequence[float],
    digits: int = 3,
) -> Dict[str, Any]:
  """Computes summary statistics over `vals`, rounded to `digits` decimals.

  With fewer than SMALL_N values, percentiles say little (the median of three
  values of which one is an outlier can be that outlier's neighbour), so
  `values` then lists them, for reports to show instead.
  """
  if not vals:
    return {
        'n': 0,
        'mean': None,
        'median': None,
        'p90_nearest': None,
        'p90_interp': None,
        'p95': None,
        'p99': None,
        'sd': None,
        'min': None,
        'max': None,
        'values': None,
    }
  return {
      'n':
          len(vals),
      'mean':
          round(statistics.mean(vals), digits),
      'median':
          round(statistics.median(vals), digits),
      'p90_nearest':
          round(percentile_nearest_rank(vals, 90.0), digits),
      'p90_interp':
          round(percentile_linear_interp(vals, 90.0), digits),
      'p95':
          round(percentile_nearest_rank(vals, 95.0), digits),
      'p99':
          round(percentile_nearest_rank(vals, 99.0), digits),
      'sd':
          round(statistics.stdev(vals), digits) if len(vals) >= 2 else 0.0,
      'min':
          round(min(vals), digits),
      'max':
          round(max(vals), digits),
      'values': ([round(v, digits) for v in sorted(vals)]
                 if len(vals) < SMALL_N else None),
  }


def wilson_interval(
    successes: int,
    total: int,
    z: float = 1.959964,
) -> Tuple[Optional[float], Optional[float]]:
  """Returns the Wilson score interval (95% by default) of a proportion."""
  if total <= 0:
    return None, None
  p = successes / total
  denominator = 1.0 + z * z / total
  centre = (p + z * z / (2.0 * total)) / denominator
  margin = (
      z * math.sqrt(p * (1.0 - p) / total + z * z / (4.0 * total * total)) /
      denominator)
  return max(0.0, centre - margin), min(1.0, centre + margin)


def fisher_exact_p(
    a_hits: int,
    a_total: int,
    b_hits: int,
    b_total: int,
) -> Optional[float]:
  """Returns the two-sided Fisher exact p for two proportions.

  The probability, if both groups had the same underlying rate, of a split of
  the hits between them at least as unlikely as the one observed.
  """
  if a_total <= 0 or b_total <= 0:
    return None
  hits = a_hits + b_hits
  total = a_total + b_total

  def _log_probability(a: int) -> float:
    # Hypergeometric: `a` of the hits fall in group A.
    return (_log_comb(a_total, a) + _log_comb(b_total, hits - a) -
            _log_comb(total, hits))

  observed = _log_probability(a_hits)
  p_value = 0.0
  for a in range(max(0, hits - b_total), min(hits, a_total) + 1):
    log_p = _log_probability(a)
    if log_p <= observed + 1e-9:
      p_value += math.exp(log_p)
  return min(1.0, p_value)


def _log_comb(n: int, k: int) -> float:
  return math.lgamma(n + 1) - math.lgamma(k + 1) - math.lgamma(n - k + 1)


def _proportion(successes: int, total: int) -> Dict[str, Any]:
  low, high = wilson_interval(successes, total)
  return {
      'count': successes,
      'total': total,
      'rate': successes / total if total else None,
      'wilson_low': low,
      'wilson_high': high,
  }


_SLOW_KINDS = (
    ('create', 'create_to_presenting_ms'),
    ('seek', 'seek_max_ms'),
    ('destroy', 'destroy_ms'),
)


def compute_slow_rows(
    rows: Sequence[Dict[str, Any]],
    stall_ms: float,
) -> Dict[str, Any]:
  """Finds the `ok` rows that took at least `stall_ms`, by what was slow.

  For each of create (`create_to_presenting_ms`), seek (`seek_max_ms`) and
  destroy (`destroy_ms`), and for `any` of them: the iterations, how many
  there are among all rows, and how many among the steady rows `1..N-1` that
  the latency statistics use.
  """
  ok_rows = [r for r in rows if r.get('status') == 'ok']
  result: Dict[str, Any] = {
      'ok_row_count': len(ok_rows),
      'steady_ok_row_count': sum(1 for r in ok_rows if r['iter_int'] >= 1),
  }
  slow_any: Set[int] = set()
  for kind, column in _SLOW_KINDS:
    if kind == 'destroy':
      iterations = [
          r['iter_int']
          for r in ok_rows
          if ((r.get('destroy_ms') is not None and r['destroy_ms'] >= stall_ms
              ) or (r.get('prev_overlap_destroy_ms') is not None and
                    r['prev_overlap_destroy_ms'] >= stall_ms))
      ]
    else:
      iterations = [
          r['iter_int']
          for r in ok_rows
          if r.get(column) is not None and r[column] >= stall_ms
      ]
    slow_any.update(iterations)
    result[kind] = {
        'all_rows': len(iterations),
        'steady_rows': sum(1 for i in iterations if i >= 1),
        'iterations': iterations,
    }
  result['any'] = {
      'all_rows': len(slow_any),
      'steady_rows': sum(1 for i in slow_any if i >= 1),
      'iterations': sorted(slow_any),
  }
  return result


_RATE_KINDS = ('create', 'seek', 'destroy', 'any', 'failed')


def _rate_counts(bundle: Dict[str, Any], kind: str) -> Tuple[int, int]:
  """Returns `(count, out of)` for a kind of bad row of an analyzed bundle.

  Slow rows are counted among the steady `ok` rows; failed rows among all
  rows.
  """
  if kind == 'failed':
    return bundle['failed_count'], bundle['row_count']
  slow = bundle['slow_rows']
  return slow[kind]['steady_rows'], slow['steady_ok_row_count']


_MEMINFO_PROC_HEADER_RE = re.compile(
    r'\*\* MEMINFO in pid (\d+) \[([^\]]+)\] \*\*')


def _parse_pss_from_section(section: str) -> Optional[int]:
  match = re.search(r'TOTAL PSS:\s+(\d+)', section)
  if match:
    return int(match.group(1))
  match_table = re.search(r'^\s*TOTAL\s+(\d+)\s+', section, flags=re.MULTILINE)
  if match_table:
    return int(match_table.group(1))
  return None


def _parse_meminfo_snapshot(path: str) -> Optional[Tuple[str, int, int]]:
  """Returns `(process_name, pid, total_pss_kb)` from a meminfo snapshot."""
  if not os.path.isfile(path):
    return None
  with open(path, 'r', encoding='utf-8', errors='replace') as mem_file:
    text = mem_file.read()

  headers = list(_MEMINFO_PROC_HEADER_RE.finditer(text))
  if not headers:
    pss_kb = _parse_pss_from_section(text)
    return ('', 0, pss_kb) if pss_kb is not None else None

  blocks: List[Tuple[str, int, int]] = []
  for idx, hdr in enumerate(headers):
    start = hdr.end()
    end = headers[idx + 1].start() if idx + 1 < len(headers) else len(text)
    pss_kb = _parse_pss_from_section(text[start:end])
    if pss_kb is not None:
      blocks.append((hdr.group(2), int(hdr.group(1)), pss_kb))

  if not blocks:
    return None
  for proc_name, pid, pss_kb in blocks:
    if proc_name.endswith(':test_process'):
      return proc_name, pid, pss_kb
  return blocks[0]


def parse_meminfo_pss_kb(path: str) -> Optional[int]:
  """Extracts TOTAL PSS in KB from an `adb shell dumpsys meminfo` snapshot."""
  parsed = _parse_meminfo_snapshot(path)
  return parsed[2] if parsed is not None else None


def extract_periodic_pss(bundle_dir: str) -> Dict[str, Any]:
  """Extracts first-vs-last periodic PSS snapshot within the test process."""
  dumpsys_dir = os.path.join(bundle_dir, 'dumpsys')
  raw_candidates: List[Tuple[int, str, int, int]] = []
  if os.path.isdir(dumpsys_dir):
    pattern = os.path.join(dumpsys_dir, 'iter_*_meminfo_pkg.txt')
    for path in glob.glob(pattern):
      match = re.search(r'iter_(\d+)_meminfo_pkg\.txt$', os.path.basename(path))
      if not match:
        continue
      snap = _parse_meminfo_snapshot(path)
      if snap is not None:
        proc_name, pid, pss_kb = snap
        raw_candidates.append((int(match.group(1)), proc_name, pid, pss_kb))

  raw_candidates.sort(key=lambda item: item[0])
  if any(proc.endswith(':test_process') for _, proc, _, _ in raw_candidates):
    raw_candidates = [
        item for item in raw_candidates if item[1].endswith(':test_process')
    ]

  if raw_candidates:
    _, target_proc, target_pid, _ = raw_candidates[-1]
    candidates = [(it, pss_kb)
                  for it, proc, pid, pss_kb in raw_candidates
                  if proc == target_proc and pid == target_pid]
  else:
    candidates = []

  if not candidates:
    return {
        'start_iter': None,
        'start_kb': None,
        'start_mb': None,
        'end_iter': None,
        'end_kb': None,
        'end_mb': None,
        'delta_kb': None,
        'delta_mb': None,
    }

  start_iter, start_kb = candidates[0]
  if len(candidates) < 2:
    return {
        'start_iter': start_iter,
        'start_kb': start_kb,
        'start_mb': round(start_kb / 1024.0, 2),
        'end_iter': None,
        'end_kb': None,
        'end_mb': None,
        'delta_kb': None,
        'delta_mb': None,
    }

  end_iter, end_kb = candidates[-1]
  delta_kb = end_kb - start_kb
  return {
      'start_iter': start_iter,
      'start_kb': start_kb,
      'start_mb': round(start_kb / 1024.0, 2),
      'end_iter': end_iter,
      'end_kb': end_kb,
      'end_mb': round(end_kb / 1024.0, 2),
      'delta_kb': delta_kb,
      'delta_mb': round(delta_kb / 1024.0, 2),
  }


def steady_rate_of_row(row: Dict[str, Any]) -> Optional[float]:
  """The clock rate of a row: the fitted slope, else the span-end quotient."""
  if row.get('playback_steady_rate') is not None:
    return row['playback_steady_rate']
  if (row.get('playback_steady_media_ms') is None or
      (row.get('playback_steady_wall_ms') or 0) <= 0):
    return None
  return row['playback_steady_media_ms'] / row['playback_steady_wall_ms']


def compute_resource_metrics(rows: Sequence[Dict[str, Any]],) -> Dict[str, Any]:
  """Computes CPU load, memory and dropped-frame metrics of the test process.

  Startup metrics use `status == 'ok'` rows `1..N-1` like the latencies.
  Playback metrics use all `ok` rows, so that a soak cell with one long
  iteration still reports them, and memory uses every row that has a value.
  """
  ok_rows = [r for r in rows if r.get('status') == 'ok']
  steady_ok_rows = [r for r in ok_rows if r['iter_int'] >= 1]

  def _ratios(
      source: Sequence[Dict[str, Any]],
      numerator: str,
      denominator: str,
  ) -> List[float]:
    return [
        r[numerator] / r[denominator]
        for r in source
        if r.get(numerator) is not None and (r.get(denominator) or 0) > 0
    ]

  def _total(source: Sequence[Dict[str, Any]], col: str) -> Optional[float]:
    vals = [r[col] for r in source if r.get(col) is not None]
    return sum(vals) if vals else None

  seek_rows = [r for r in ok_rows if (r.get('seek_wall_ms') or 0) > 0]
  steady_seek_rows = [
      r for r in steady_ok_rows if (r.get('seek_wall_ms') or 0) > 0
  ]
  seek_wall_total = _total(seek_rows, 'seek_wall_ms')
  steady_seek_wall_total = _total(steady_seek_rows, 'seek_wall_ms')

  playback_rows = [r for r in ok_rows if r.get('playback_wall_ms') is not None]
  steady_playback_rows = [
      r for r in steady_ok_rows if r.get('playback_wall_ms') is not None
  ]
  playback_wall_total = _total(playback_rows, 'playback_wall_ms')
  playback_cpu_total = _total(playback_rows, 'playback_cpu_ms')
  steady_playback_wall_total = _total(steady_playback_rows, 'playback_wall_ms')
  steady_playback_cpu_total = _total(steady_playback_rows, 'playback_cpu_ms')
  frame_rows = [
      r for r in playback_rows
      if r.get('playback_total_video_frames') is not None and
      r.get('playback_dropped_video_frames') is not None
  ]
  total_frames = _total(frame_rows, 'playback_total_video_frames')
  dropped_frames = _total(frame_rows, 'playback_dropped_video_frames')
  written_frames = _total(playback_rows, 'playback_written_video_frames')
  loops_total = _total(playback_rows, 'playback_loops')
  video_switches_total = _total(rows, 'playback_video_switches')
  # Rows of a test that measures steady spans, and that found at least one.
  steady_span_rows = [
      r for r in playback_rows
      if (r.get('playback_steady_wall_ms') or 0) > 0 and
      r.get('playback_steady_media_ms') is not None
  ]
  steady_media_total = _total(steady_span_rows, 'playback_steady_media_ms')
  steady_wall_total = _total(steady_span_rows, 'playback_steady_wall_ms')
  steady_spans_total = _total(playback_rows, 'playback_steady_spans')
  early_drop_rows = [
      r for r in playback_rows
      if r.get('playback_early_dropped_video_frames') is not None
  ]
  steady_early_drop_rows = [
      r for r in steady_playback_rows
      if r.get('playback_early_dropped_video_frames') is not None
  ]

  rss_rows = [r for r in rows if r.get('rss_kb') is not None]
  rss_first = rss_rows[0]['rss_kb'] if rss_rows else None
  rss_end = rss_rows[-1]['rss_kb'] if rss_rows else None
  peak_vals = [r['rss_peak_kb'] for r in rows if r.get('rss_peak_kb')]
  steady_rss_vals = [
      r['rss_kb'] for r in steady_ok_rows if r.get('rss_kb') is not None
  ]
  steady_peak_vals = [
      r['rss_peak_kb'] for r in steady_ok_rows if r.get('rss_peak_kb')
  ]
  mem_avail_vals = [
      r['mem_available_kb']
      for r in rows
      if r.get('mem_available_kb') is not None
  ]
  concurrent_alive_vals = [
      r['concurrent_alive']
      for r in rows
      if r.get('concurrent_alive') is not None
  ]
  concurrent_overlap_vals = [
      r['concurrent_overlap_ms']
      for r in rows
      if r.get('concurrent_overlap_ms') is not None
  ]
  prev_overlap_destroy_vals = [
      r['prev_overlap_destroy_ms']
      for r in rows
      if r.get('prev_overlap_destroy_ms') is not None
  ]
  video_stalled_rows = sum(
      1 for r in rows
      if (r.get('status') or '').strip() == 'playback_video_stalled')
  video_progress_rows = [
      r for r in rows if r.get('playback_video_frames_due') is not None and
      r.get('playback_video_frames_presented') is not None
  ]
  video_due_total = _total(video_progress_rows, 'playback_video_frames_due')
  video_presented_total = _total(video_progress_rows,
                                 'playback_video_frames_presented')
  video_presented_ratios = [
      r['playback_video_frames_presented'] / r['playback_video_frames_due']
      for r in video_progress_rows
      if r['playback_video_frames_due'] > 0
  ]
  video_presented_ratio_summary: Optional[Dict[str, Any]] = None
  if video_presented_ratios:
    video_presented_ratio_summary = summarize_values(
        video_presented_ratios, digits=4)
    video_presented_ratio_summary['p05'] = round(
        percentile_nearest_rank(video_presented_ratios, 5.0), 4)
    video_presented_ratio_summary['p10'] = round(
        percentile_nearest_rank(video_presented_ratios, 10.0), 4)
  first_frame_only_rows = [
      r for r in rows if r.get('playback_video_first_frame_only') is not None
  ]
  video_samples_written_total = _total(rows, 'playback_video_samples_written')
  video_samples_consumed_total = _total(rows, 'playback_video_samples_consumed')
  video_samples_consumed_preroll_total = _total(
      rows, 'playback_video_samples_consumed_preroll')
  video_rendered_total = _total(rows, 'playback_video_frames_rendered')
  video_released_total = _total(rows, 'playback_video_frames_released')
  video_dropped_codec_total = _total(rows,
                                     'playback_video_frames_dropped_codec')
  video_output_latency_n_total = _total(rows, 'playback_video_output_latency_n')
  video_output_latency_unknown_total = _total(
      rows, 'playback_video_output_latency_unknown')
  video_output_rows = [
      r for r in rows if r.get('playback_video_frames_due') is not None and
      r.get('playback_video_output_frames') is not None
  ]
  video_output_frames_total = _total(video_output_rows,
                                     'playback_video_output_frames')
  video_output_due_total = _total(video_output_rows,
                                  'playback_video_frames_due')
  video_output_ratios = [
      r['playback_video_output_frames'] / r['playback_video_frames_due']
      for r in video_output_rows
      if r['playback_video_frames_due'] > 0
  ]
  video_output_ratio_summary: Optional[Dict[str, Any]] = None
  if video_output_ratios:
    video_output_ratio_summary = summarize_values(video_output_ratios, digits=4)
    video_output_ratio_summary['p05'] = round(
        percentile_nearest_rank(video_output_ratios, 5.0), 4)
    video_output_ratio_summary['p10'] = round(
        percentile_nearest_rank(video_output_ratios, 10.0), 4)
  video_output_source_counts: Dict[str, int] = {}
  for r in rows:
    src = (r.get('playback_video_output_source') or '').strip()
    if src:
      video_output_source_counts[src] = (
          video_output_source_counts.get(src, 0) + 1)
  surface_lost_rows = sum(
      1 for r in rows if (r.get('status') or '').strip() == 'surface_lost')
  trigger_wait_vals = [
      r['trigger_wait_ms'] for r in rows if r.get('trigger_wait_ms') is not None
  ]
  trigger_to_create_vals = [
      r['trigger_to_create_ms']
      for r in rows
      if r.get('trigger_to_create_ms') is not None
  ]
  trigger_to_initialized_vals = [
      r['trigger_to_initialized_ms']
      for r in rows
      if r.get('trigger_to_initialized_ms') is not None
  ]
  trigger_to_presenting_vals = [
      r['trigger_to_presenting_ms']
      for r in rows
      if r.get('trigger_to_presenting_ms') is not None
  ]
  all_starts = [r['start_epoch_ms'] for r in rows if r.get('start_epoch_ms')]
  steady_starts = [
      r['start_epoch_ms']
      for r in rows
      if r['iter_int'] >= 1 and r.get('start_epoch_ms')
  ]
  all_ends = [r['end_epoch_ms'] for r in rows if r.get('end_epoch_ms')]

  return {
      'startup_cpu_ms':
          summarize_values([
              r['startup_cpu_ms']
              for r in steady_ok_rows
              if r.get('startup_cpu_ms') is not None
          ]),
      'startup_cpu_load':
          summarize_values(
              _ratios(steady_ok_rows, 'startup_cpu_ms', 'startup_wall_ms'),
              digits=6),
      'seek_row_count':
          len(seek_rows),
      'steady_seek_row_count':
          len(steady_seek_rows),
      'seek_wall_ms_total':
          (round(seek_wall_total, 3) if seek_wall_total is not None else None),
      'steady_seek_wall_ms_total':
          (round(steady_seek_wall_total, 3)
           if steady_seek_wall_total is not None else None),
      'seek_wall_ms':
          summarize_values([r['seek_wall_ms'] for r in steady_seek_rows]),
      'seek_cpu_ms':
          summarize_values([
              r['seek_cpu_ms']
              for r in steady_seek_rows
              if r.get('seek_cpu_ms') is not None
          ]),
      'seek_cpu_load':
          summarize_values(
              _ratios(steady_ok_rows, 'seek_cpu_ms', 'seek_wall_ms'), digits=6),
      'playback_row_count':
          len(playback_rows),
      'steady_playback_row_count':
          len(steady_playback_rows),
      'playback_wall_ms_total': (round(playback_wall_total, 3)
                                 if playback_wall_total is not None else None),
      'steady_playback_wall_ms_total':
          (round(steady_playback_wall_total, 3)
           if steady_playback_wall_total is not None else None),
      'playback_cpu_load':
          summarize_values(
              _ratios(playback_rows, 'playback_cpu_ms', 'playback_wall_ms'),
              digits=6),
      'steady_playback_cpu_ms':
          summarize_values([
              r['playback_cpu_ms']
              for r in steady_playback_rows
              if r.get('playback_cpu_ms') is not None
          ]),
      'steady_playback_cpu_load':
          summarize_values(
              _ratios(steady_ok_rows, 'playback_cpu_ms', 'playback_wall_ms'),
              digits=6),
      'playback_cpu_load_overall':
          (round(playback_cpu_total / playback_wall_total, 6) if
           (playback_cpu_total is not None and playback_wall_total) else None),
      'steady_playback_cpu_load_overall':
          (round(steady_playback_cpu_total / steady_playback_wall_total, 6) if
           (steady_playback_cpu_total is not None and
            steady_playback_wall_total) else None),
      'playback_media_rate':
          summarize_values(
              _ratios(playback_rows, 'playback_media_ms', 'playback_wall_ms'),
              digits=6),
      # The rate of the player's clock: media time over wall time within
      # spans of uninterrupted playback. None in bundles of a test from
      # before the spans were measured.
      'playback_steady_rate':
          summarize_values([steady_rate_of_row(r) for r in steady_span_rows],
                           digits=6),
      # `fit` if the rows have the slope of all reads of the spans, `ends`
      # if only the quotient of the span ends (a test from before the slope).
      'playback_steady_rate_basis':
          (None if not steady_span_rows else ('fit' if all(
              r.get('playback_steady_rate') is not None
              for r in steady_span_rows) else 'ends')),
      # Largest distance of a read from the line of its span, per row: small
      # for a clock that runs evenly, large for a stall in mid-playback.
      'playback_steady_max_residual_ms':
          summarize_values([
              r['playback_steady_max_residual_ms']
              for r in steady_span_rows
              if r.get('playback_steady_max_residual_ms') is not None
          ]),
      'playback_steady_rate_overall':
          (round(steady_media_total /
                 steady_wall_total, 6) if steady_wall_total else None),
      'playback_steady_wall_ms_total':
          (round(steady_wall_total, 3) if steady_wall_total else None),
      'playback_steady_spans_total':
          (int(steady_spans_total) if steady_spans_total is not None else None),
      'playback_rows_without_steady_span':
          (len(playback_rows) -
           len(steady_span_rows) if steady_spans_total is not None else None),
      # Frames dropped in the first second of the playback phase; None in
      # bundles of a test from before that was recorded.
      'early_dropped_video_frames_total':
          (int(_total(early_drop_rows, 'playback_early_dropped_video_frames'))
           if early_drop_rows else None),
      'rows_with_early_drops':
          (sum(1 for r in early_drop_rows
               if r['playback_early_dropped_video_frames'] > 0)
           if early_drop_rows else None),
      'early_drop_row_count':
          len(early_drop_rows),
      'steady_early_dropped_video_frames_total': (int(
          _total(steady_early_drop_rows, 'playback_early_dropped_video_frames'))
                                                  if steady_early_drop_rows else
                                                  None),
      'steady_rows_with_early_drops':
          (sum(1 for r in steady_early_drop_rows
               if r['playback_early_dropped_video_frames'] > 0)
           if steady_early_drop_rows else None),
      'playback_loops_total':
          int(loops_total) if loops_total is not None else None,
      'playback_video_switches_total':
          int(video_switches_total)
          if video_switches_total is not None else None,
      'concurrent_alive_rows': (sum(1 for v in concurrent_alive_vals if v > 0)
                                if concurrent_alive_vals else None),
      'concurrent_overlap_ms':
          (summarize_values(concurrent_overlap_vals, digits=3)
           if concurrent_overlap_vals else None),
      'prev_overlap_destroy_ms':
          (summarize_values(prev_overlap_destroy_vals, digits=3)
           if prev_overlap_destroy_vals else None),
      'playback_video_stalled_rows':
          video_stalled_rows,
      'playback_video_first_frame_only_rows':
          (sum(1 for r in first_frame_only_rows
               if r['playback_video_first_frame_only'] > 0)
           if first_frame_only_rows else None),
      'playback_video_frames_due_total':
          (int(video_due_total) if video_due_total is not None else None),
      'playback_video_frames_presented_total':
          (int(video_presented_total)
           if video_presented_total is not None else None),
      'playback_video_presented_ratio':
          video_presented_ratio_summary,
      'playback_video_samples_written_total':
          (int(video_samples_written_total)
           if video_samples_written_total is not None else None),
      'playback_video_samples_consumed_total':
          (int(video_samples_consumed_total)
           if video_samples_consumed_total is not None else None),
      'playback_video_samples_consumed_preroll_total':
          (int(video_samples_consumed_preroll_total)
           if video_samples_consumed_preroll_total is not None else None),
      'playback_video_frames_rendered_total':
          (int(video_rendered_total)
           if video_rendered_total is not None else None),
      'playback_video_frames_released_total':
          (int(video_released_total)
           if video_released_total is not None else None),
      'playback_video_frames_dropped_codec_total':
          (int(video_dropped_codec_total)
           if video_dropped_codec_total is not None else None),
      'playback_video_output_latency_n_total':
          (int(video_output_latency_n_total)
           if video_output_latency_n_total is not None else None),
      'playback_video_output_latency_unknown_total':
          (int(video_output_latency_unknown_total)
           if video_output_latency_unknown_total is not None else None),
      'playback_video_output_frames_total':
          (int(video_output_frames_total)
           if video_output_frames_total is not None else None),
      'playback_video_output_due_total':
          (int(video_output_due_total)
           if video_output_due_total is not None else None),
      'playback_video_output_ratio':
          video_output_ratio_summary,
      'playback_video_output_source_counts': (video_output_source_counts or
                                              None),
      'surface_lost_rows':
          surface_lost_rows,
      'trigger_wait_ms': (summarize_values(trigger_wait_vals, digits=3)
                          if trigger_wait_vals else None),
      'trigger_to_create_ms':
          (summarize_values(trigger_to_create_vals, digits=3)
           if trigger_to_create_vals else None),
      'trigger_to_initialized_ms':
          (summarize_values(trigger_to_initialized_vals, digits=3)
           if trigger_to_initialized_vals else None),
      'trigger_to_presenting_ms':
          (summarize_values(trigger_to_presenting_vals, digits=3)
           if trigger_to_presenting_vals else None),
      'video_frames_total':
          int(total_frames) if total_frames is not None else None,
      'dropped_video_frames_total':
          int(dropped_frames) if dropped_frames is not None else None,
      'dropped_frame_rate_pct':
          (round(100.0 * dropped_frames / total_frames, 6) if
           (dropped_frames is not None and total_frames) else None),
      # What `video_frames_total` counts: the frames due in the media time
      # played, or, in bundles of a test from before that was recorded
      # separately, the samples written to the player during the phase.
      'video_frames_basis':
          (None if total_frames is None else
           ('due' if written_frames is not None else 'written')),
      'written_video_frames_total':
          int(written_frames) if written_frames is not None else None,
      'rss_first_kb':
          int(rss_first) if rss_first is not None else None,
      'rss_end_kb':
          int(rss_end) if rss_end is not None else None,
      'rss_growth_kb':
          (int(rss_end - rss_first) if
           (rss_first is not None and len(rss_rows) >= 2) else None),
      'rss_peak_kb':
          int(max(peak_vals)) if peak_vals else None,
      'steady_rss_kb':
          summarize_values(steady_rss_vals, digits=1),
      'steady_rss_peak_kb':
          summarize_values(steady_peak_vals, digits=1),
      'steady_rss_peak_median_kb':
          (round(statistics.median(steady_peak_vals), 1)
           if steady_peak_vals else None),
      'steady_rss_peak_max_kb':
          int(max(steady_peak_vals)) if steady_peak_vals else None,
      'csv_mem_available_min_kb':
          int(min(mem_avail_vals)) if mem_avail_vals else None,
      'csv_mem_available_end_kb':
          int(mem_avail_vals[-1]) if mem_avail_vals else None,
      'csv_mem_available_kb':
          summarize_values(mem_avail_vals, digits=1),
      'first_start_epoch_ms':
          int(min(all_starts)) if all_starts else None,
      'first_steady_start_epoch_ms':
          int(min(steady_starts)) if steady_starts else None,
      'last_end_epoch_ms':
          int(max(all_ends)) if all_ends else None,
  }


def _local_playback_intervals(
    rows: Sequence[Dict[str,
                        Any]],) -> Tuple[List[Tuple[float, float]], Set[int]]:
  """Returns each row's playback phase in logcat's terms, and the years seen.

  logcat prints local time without a year. Each CSV row has its start both as
  local time and as epoch milliseconds; the difference turns the row's
  playback phase into local time, here as seconds since the epoch of that
  local time read as if it were UTC. Using each row's own difference keeps
  this right across a change of the device clock or time zone during the run,
  and the years are needed to give the log lines one.
  """
  intervals: List[Tuple[float, float]] = []
  years: Set[int] = set()
  to_local: Optional[float] = None
  for row in rows:
    try:
      local = datetime.datetime.strptime((row.get('start_time') or '').strip(),
                                         '%Y-%m-%d %H:%M:%S.%f')
    except ValueError:
      local = None
    if local is not None and row.get('start_epoch_ms'):
      to_local = (
          local.replace(tzinfo=datetime.timezone.utc).timestamp() -
          row['start_epoch_ms'] / 1000.0)
      # A phase that starts on Dec 31 can end on Jan 1.
      years.update((local.year, local.year + 1))
    playback_ms = row.get('playback_wall_ms')
    if not playback_ms or not row.get('start_epoch_ms') or to_local is None:
      continue
    if row.get('end_epoch_ms') and row.get('destroy_ms') is not None:
      end = (row['end_epoch_ms'] - row['destroy_ms']) / 1000.0
      start = end - playback_ms / 1000.0
    else:
      seek_ms = (
          row['seek_wall_ms'] if (row.get('seek_wall_ms') or 0) > 0 else
          row.get('seeks_completed_int', 0) *
          (row.get('seek_median_ms') or 0.0))
      start = (row['start_epoch_ms'] +
               (row.get('startup_wall_ms') or
                row.get('create_to_presenting_ms') or 0.0) + seek_ms) / 1000.0
      end = start + playback_ms / 1000.0
    intervals.append((start + to_local, end + to_local))
  return intervals, years


def split_creations_by_phase(
    creation_times: Dict[str, List[str]],
    rows: Sequence[Dict[str, Any]],
) -> Dict[str, Any]:
  """Splits codec creation log lines into playback phase and the rest.

  A player that recreates its decoders on a seek creates codecs at every
  restart of the playback phase, which makes looped playback a different
  workload from one device or configuration to the next. `creation_times`
  maps each creation pattern to the logcat timestamps of its lines.
  """
  intervals, years = _local_playback_intervals(rows)
  intervals.sort()
  interval_starts = [start for start, _ in intervals]
  loops = sum(int(r.get('playback_loops') or 0) for r in rows)
  result: Dict[str, Any] = {
      'available': bool(intervals),
      'playback_row_count': len(intervals),
      'playback_loops': loops,
      'patterns': {},
  }
  if not result['available']:
    return result

  def _in_playback(stamp: str) -> bool:
    # The line has no year: it is in a playback phase if it is with any of
    # the years the rows span (they are a year apart, so at most one fits).
    for year in years:
      try:
        local = datetime.datetime.strptime(f'{year}-{stamp}',
                                           '%Y-%m-%d %H:%M:%S.%f')
      except ValueError:
        continue  # Feb 29 in a year that has none.
      seconds = local.replace(tzinfo=datetime.timezone.utc).timestamp()
      index = bisect.bisect_right(interval_starts, seconds) - 1
      if index >= 0 and seconds <= intervals[index][1]:
        return True
    return False

  for key, stamps in creation_times.items():
    in_playback = sum(1 for stamp in stamps if _in_playback(stamp))
    outside = len(stamps) - in_playback
    result['patterns'][key] = {
        'in_playback':
            in_playback,
        'outside_playback':
            outside,
        'outside_playback_per_row':
            round(outside / len(rows), 3),
        'in_playback_per_loop':
            (round(in_playback / loops, 3) if loops else None),
    }
  return result


def _stamp_seconds(stamp: str) -> Optional[float]:
  """Returns a logcat `MM-DD HH:MM:SS.mmm` time as seconds into a year."""
  try:
    local = datetime.datetime.strptime(f'2000-{stamp}', '%Y-%m-%d %H:%M:%S.%f')
  except ValueError:
    return None
  return (local - datetime.datetime(2000, 1, 1)).total_seconds()


def _row_starts(rows: Sequence[Dict[str, Any]]) -> List[Tuple[float, int]]:
  """Returns `(seconds into the year, iteration)` of each row's local start."""
  starts: List[Tuple[float, int]] = []
  for row in rows:
    seconds = _stamp_seconds((row.get('start_time') or '').strip()[5:])
    if seconds is not None:
      starts.append((seconds, row['iter_int']))
  return sorted(starts)


def _iteration_at(
    row_starts: Sequence[Tuple[float, int]],
    seconds: float,
) -> Optional[int]:
  """Returns the iteration that was running at a log time, if any."""
  index = bisect.bisect_right(row_starts, (seconds, float('inf'))) - 1
  return row_starts[index][1] if index >= 0 else None


def count_episodes(times: Sequence[float], gap_sec: float) -> int:
  """Counts groups of times in which neighbours are at most `gap_sec` apart."""
  episodes = 0
  previous: Optional[float] = None
  for seconds in sorted(times):
    if previous is None or seconds - previous > gap_sec:
      episodes += 1
    previous = seconds
  return episodes


def summarize_blocking_reclaims(
    reclaims: Sequence[Tuple[float, Optional[float]]],
    row_starts: Sequence[Tuple[float, int]],
) -> Dict[str, Any]:
  """Summarizes how long `MediaCodec::reclaim` calls blocked their thread.

  `reclaims` has, for each `MediaCodec::reclaim(` line, its time and the time
  in ms until the next log line of the same thread, which is when the call
  had returned at the latest (None if the thread logged nothing more). A
  reclaim that returns at once is routine; one that takes long holds up the
  thread that is tearing the codec down.
  """
  durations = [duration for _, duration in reclaims if duration is not None]
  result: Dict[str, Any] = {
      'measured':
          len(durations),
      'unfinished':
          len(reclaims) - len(durations),
      'median_ms':
          round(statistics.median(durations), 3) if durations else None,
      'max_ms':
          round(max(durations), 3) if durations else None,
  }
  for threshold in _BLOCKING_RECLAIM_THRESHOLDS_MS:
    slow = [(seconds, duration)
            for seconds, duration in reclaims
            if duration is not None and duration >= threshold]
    result[f'ge_{threshold}_ms'] = len(slow)
    result[f'iterations_ge_{threshold}_ms'] = sorted({
        iteration for iteration in (
            _iteration_at(row_starts, seconds) for seconds, _ in slow)
        if iteration is not None
    })
  return result


def summarize_tagged_lines(
    tagged: TaggedLine,
    messages: Sequence[Tuple[str, str]],
) -> Dict[str, Any]:
  """Counts the `(tag, message)` lines of one TAGGED_LINES row."""
  tags: Dict[str, Dict[str, Any]] = {}
  numbers: Dict[str, List[float]] = {
      field: [] for field in tagged.numeric_fields
  }
  for tag, message in messages:
    entry = tags.setdefault(tag, {'count': 0})
    entry['count'] += 1
    if tagged.breakdown_field:
      found = re.search(rf'\b{tagged.breakdown_field}=(\S+)', message)
      if found:
        breakdown = entry.setdefault(f'by_{tagged.breakdown_field}', {})
        breakdown[found.group(1)] = breakdown.get(found.group(1), 0) + 1
    for field in tagged.numeric_fields:
      found = re.search(rf'\b{field}=(-?\d+(?:\.\d+)?)', message)
      if found and float(found.group(1)) >= 0:
        numbers[field].append(float(found.group(1)))
  return {
      'total': len(messages),
      'tags': {
          tag: tags[tag] for tag in sorted(tags)
      },
      'numeric': {
          field: {
              'n': len(values),
              'median': statistics.median(values) if values else None,
              'p95':
                  (percentile_nearest_rank(values, 95.0) if values else None),
              'max': max(values) if values else None,
          } for field, values in numbers.items()
      },
  }


def count_log_events(
    logcat_path: str,
    csv_row_count: int,
    rows: Sequence[Dict[str, Any]] = (),
) -> Dict[str, Any]:
  """Counts the LOG_PATTERNS and TAGGED_LINES events in a bundle's logcat.txt.

  The test process is identified by the `Start proc` lines of ActivityManager,
  or failing that by the pids that logged from player_endurance_test.cc. If
  neither is found, `pid_filter` is 'none' and the test_process_only patterns
  count lines of any process.
  """
  result: Dict[str, Any] = {
      'available': False,
      'pid_filter': 'none',
      'test_process_pids': [],
      'counts': {
          pattern.key: None for pattern in LOG_PATTERNS
      },
      'episodes': {
          key: None for key in _EPISODE_PATTERN_KEYS
      },
      'blocking_reclaims': None,
      'tagged': {},
      'dropped_lines': {
          'chatty_lines': None,
          'chatty_dropped_line_total': None,
          'iteration_lines_expected': csv_row_count,
          'iteration_lines_missing': None,
      },
      'codec_creations_by_phase': {
          'available': False,
          'playback_row_count': 0,
          'playback_loops': 0,
          'patterns': {},
      },
  }
  if not os.path.isfile(logcat_path):
    return result

  compiled = [(pattern, re.compile(pattern.regex)) for pattern in LOG_PATTERNS]
  compiled_tagged = [re.compile(tagged.regex) for tagged in TAGGED_LINES]
  start_proc_pids: List[int] = []
  test_log_pids: List[int] = []
  # Matches as (pattern index, pid, timestamp), filtered by pid once the pids
  # are known.
  matches: List[Tuple[int, int, str]] = []
  # Likewise, as (TAGGED_LINES index, pid, tag, message).
  tagged_matches: List[Tuple[int, int, str, str]] = []
  # Threads that logged `MediaCodec::reclaim(` and nothing since, with the
  # time of that line; and the finished ones as (pid, time, duration in ms).
  reclaiming: Dict[Tuple[int, int], float] = {}
  reclaims: List[Tuple[int, float, Optional[float]]] = []
  chatty_dropped = 0
  with open(logcat_path, 'r', encoding='utf-8', errors='replace') as log_file:
    for line in log_file:
      if reclaiming:
        head = _THREADTIME_HEAD_RE.match(line)
        thread = (int(head.group(2)), int(head.group(3))) if head else None
        if thread in reclaiming:
          started_at = reclaiming.pop(thread)
          now = _stamp_seconds(head.group(1))
          reclaims.append((thread[0], started_at, (now - started_at) * 1000.0 if
                           (now is not None and now >= started_at) else None))
      if not _LOG_PREFILTER_RE.search(line):
        continue
      parsed = _THREADTIME_RE.match(line.rstrip('\n'))
      if not parsed:
        continue
      pid = int(parsed.group(2))
      message = parsed.group(4)
      started = _START_PROC_RE.search(message)
      if started:
        start_proc_pids.append(int(started.group(1)))
      if 'player_endurance_test.cc' in message and pid not in test_log_pids:
        test_log_pids.append(pid)
      for index, (pattern, regex) in enumerate(compiled):
        if regex.search(message):
          matches.append((index, pid, parsed.group(1)))
          if pattern.key == 'logd_chatty':
            chatty_dropped += sum(
                int(count) for count in _CHATTY_EXPIRE_RE.findall(message))
          elif pattern.key == 'mediacodec_reclaim':
            seconds = _stamp_seconds(parsed.group(1))
            if seconds is not None:
              reclaiming[(pid, int(parsed.group(3)))] = seconds
      for index, regex in enumerate(compiled_tagged):
        found = regex.search(message)
        if found:
          tagged_matches.append((index, pid, found.group('tag'), message))
  reclaims.extend((thread[0], started_at, None)
                  for thread, started_at in reclaiming.items())

  if start_proc_pids:
    test_pids = set(start_proc_pids) | set(test_log_pids)
    result['pid_filter'] = 'start_proc'
  elif test_log_pids:
    test_pids = set(test_log_pids)
    result['pid_filter'] = 'test_log_lines'
  else:
    test_pids = set()

  counts = {pattern.key: 0 for pattern in LOG_PATTERNS}
  creation_times: Dict[str, List[str]] = {
      key: [] for key in _CREATION_PATTERN_KEYS
  }
  episode_times: Dict[str, List[float]] = {
      key: [] for key in _EPISODE_PATTERN_KEYS
  }
  for index, pid, stamp in matches:
    pattern = LOG_PATTERNS[index]
    if pattern.test_process_only and test_pids and pid not in test_pids:
      continue
    counts[pattern.key] += 1
    if pattern.key in creation_times:
      creation_times[pattern.key].append(stamp)
    if pattern.key in episode_times:
      seconds = _stamp_seconds(stamp)
      if seconds is not None:
        episode_times[pattern.key].append(seconds)

  result['available'] = True
  result['test_process_pids'] = sorted(test_pids)
  result['counts'] = counts
  result['episodes'] = {
      key: count_episodes(times, _EPISODE_GAP_SEC)
      for key, times in episode_times.items()
  }
  result['blocking_reclaims'] = summarize_blocking_reclaims(
      [(started_at, duration)
       for pid, started_at, duration in reclaims
       if not test_pids or pid in test_pids], _row_starts(rows))
  result['tagged'] = {
      tagged.key:
          summarize_tagged_lines(tagged, [
              (tag, message)
              for tagged_index, pid, tag, message in tagged_matches
              if tagged_index == index and (not test_pids or pid in test_pids)
          ]) for index, tagged in enumerate(TAGGED_LINES)
  }
  result['dropped_lines'] = {
      'chatty_lines':
          counts['logd_chatty'],
      'chatty_dropped_line_total':
          chatty_dropped,
      'iteration_lines_expected':
          csv_row_count,
      'iteration_lines_missing':
          max(0, csv_row_count - counts['endurance_iteration']),
  }
  if rows:
    result['codec_creations_by_phase'] = split_creations_by_phase(
        creation_times, rows)
  return result


def _read_sample_csv(path: str) -> List[Dict[str, Any]]:
  """Reads a proc_samples.csv or sys_samples.csv, numbers as floats."""
  if not os.path.isfile(path):
    return []
  rows: List[Dict[str, Any]] = []
  with open(path, 'r', encoding='utf-8', errors='replace', newline='') as f:
    for raw in csv.DictReader(f):
      row: Dict[str, Any] = {}
      for key, value in raw.items():
        if key in ('role', 'name'):
          row[key] = value or ''
          continue
        try:
          row[key] = float(value)
        except (TypeError, ValueError):
          row[key] = None
      rows.append(row)
  return rows


def sample_clock_offset(sys_rows: Sequence[Dict[str, Any]]) -> Optional[float]:
  """Returns device wall clock minus device uptime, from the sys samples.

  Each sample has both; the uptime has a resolution of 10 ms. Where the wall
  clock was only available in whole seconds it was rounded down, so the
  largest difference is the closest to the truth; otherwise the median is
  used.
  """
  pairs = [(r['device_epoch_s'], r['device_epoch_s'] - r['device_uptime_s'])
           for r in sys_rows
           if r.get('device_epoch_s') is not None and
           r.get('device_uptime_s') is not None]
  if not pairs:
    return None
  if all(float(epoch).is_integer() for epoch, _ in pairs):
    return max(diff for _, diff in pairs)
  return statistics.median(diff for _, diff in pairs)


def _empty_active_daemon_stats() -> Dict[str, Any]:
  return {
      'sample_count': 0,
      'pid_count': 0,
      'cpu_delta_ms': None,
      'steady_cpu_delta_ms': None,
      'cores_test_wall': None,
      'cores_steady_wall': None,
      'cores_bracket': None,
      'cores_steady_bracket': None,
      'cores_active_intervals': None,
      'rss_max_kb': None,
  }


def _compute_active_span_codec_cores(
    proc_rows: Sequence[Dict[str, Any]],
    rows: Sequence[Dict[str, Any]],
    clock_offset: Optional[float],
) -> Dict[str, Any]:
  """Computes active-span codec daemon CPU cores over the cell's epoch span."""
  starts = [r['start_epoch_ms'] for r in rows if r.get('start_epoch_ms')]
  steady_starts = [
      r['start_epoch_ms']
      for r in rows
      if r['iter_int'] >= 1 and r.get('start_epoch_ms')
  ]
  ends = [r['end_epoch_ms'] for r in rows if r.get('end_epoch_ms')]
  first_start_ms = float(min(starts)) if starts else None
  first_steady_start_ms = float(min(steady_starts)) if steady_starts else None
  last_end_ms: Optional[float] = float(max(ends)) if ends else None
  if last_end_ms is None and rows and starts and rows[-1].get('status') == 'ok':
    last_row = rows[-1]
    seek_ms = (
        last_row['seek_wall_ms'] if (last_row.get('seek_wall_ms') or 0) > 0 else
        last_row.get('seeks_completed_int', 0) *
        (last_row.get('seek_median_ms') or 0.0))
    last_row_ms = ((last_row.get('startup_wall_ms') or
                    last_row.get('create_to_presenting_ms') or 0.0) + seek_ms +
                   (last_row.get('playback_wall_ms') or 0.0) +
                   (last_row.get('destroy_ms') or 0.0))
    last_end_ms = float(max(starts) + last_row_ms)

  test_wall_ms = (
      last_end_ms - first_start_ms if
      (first_start_ms is not None and last_end_ms is not None and
       last_end_ms > first_start_ms) else None)
  steady_wall_ms = (
      last_end_ms - first_steady_start_ms if
      (first_steady_start_ms is not None and last_end_ms is not None and
       last_end_ms > first_steady_start_ms) else None)

  def _sample_epoch_ms(sample: Dict[str, Any]) -> Optional[float]:
    uptime = sample.get('device_uptime_s')
    if uptime is not None and clock_offset is not None:
      return (uptime + clock_offset) * 1000.0
    if sample.get('device_epoch_s') is not None:
      return sample['device_epoch_s'] * 1000.0
    if sample.get('host_epoch_ms') is not None:
      return float(sample['host_epoch_ms'])
    return None

  def _summarize_daemon(match_fn) -> Dict[str, Any]:
    stats = _empty_active_daemon_stats()
    by_pid: Dict[int, List[Dict[str, Any]]] = {}
    for row in proc_rows:
      if (row.get('pid') is None or row.get('device_uptime_s') is None or
          row.get('cpu_ms') is None):
        continue
      if match_fn(row.get('name') or ''):
        by_pid.setdefault(int(row['pid']), []).append(row)
    if not by_pid:
      return stats

    stats['pid_count'] = len(by_pid)
    all_rss: List[float] = []
    total_cpu_delta = 0.0
    total_steady_cpu_delta = 0.0
    any_measured = False
    any_steady_measured = False

    for _, pid_samples in sorted(by_pid.items()):
      pts = sorted(pid_samples, key=lambda r: r['device_uptime_s'])
      stats['sample_count'] += len(pts)
      all_rss.extend(r['rss_kb'] for r in pts if r.get('rss_kb') is not None)
      start_uptime = pts[0].get('start_uptime_s')
      started_in_cell = (
          start_uptime is not None and clock_offset is not None and
          first_start_ms is not None and (start_uptime + clock_offset) * 1000.0
          >= first_start_ms - _WINDOW_START_SLACK_SEC * 1000.0)

      after_end = [
          p for p in pts if last_end_ms is not None and
          (_sample_epoch_ms(p) or 0.0) >= last_end_ms
      ]
      p1 = after_end[0] if after_end else pts[-1]

      if started_in_cell:
        cpu_delta = p1['cpu_ms']
        total_cpu_delta += cpu_delta
        any_measured = True
        if len(by_pid) == 1 and start_uptime is not None:
          b_ms = (p1['device_uptime_s'] - start_uptime) * 1000.0
          if b_ms > 0:
            stats['cores_bracket'] = round(cpu_delta / b_ms, 6)
        if first_steady_start_ms is not None:
          started_in_steady = (
              clock_offset is not None and
              (start_uptime + clock_offset) * 1000.0 >= first_steady_start_ms)
          if started_in_steady:
            steady_delta = p1['cpu_ms']
            total_steady_cpu_delta += steady_delta
            any_steady_measured = True
            if len(by_pid) == 1:
              sb_ms = (p1['device_uptime_s'] - start_uptime) * 1000.0
              if sb_ms > 0:
                stats['cores_steady_bracket'] = round(steady_delta / sb_ms, 6)
          elif len(pts) >= 2:
            before_steady = [
                p for p in pts if (_sample_epoch_ms(p) or float('inf')
                                  ) <= first_steady_start_ms
            ]
            p0_s = before_steady[-1] if before_steady else pts[0]
            steady_delta = p1['cpu_ms'] - p0_s['cpu_ms']
            total_steady_cpu_delta += steady_delta
            any_steady_measured = True
            if len(by_pid) == 1:
              sb_ms = (p1['device_uptime_s'] - p0_s['device_uptime_s']) * 1000.0
              if sb_ms > 0:
                stats['cores_steady_bracket'] = round(steady_delta / sb_ms, 6)
      elif len(pts) >= 2:
        before_start = [
            p for p in pts if first_start_ms is not None and
            (_sample_epoch_ms(p) or float('inf')) <= first_start_ms
        ]
        p0 = before_start[-1] if before_start else pts[0]
        cpu_delta = p1['cpu_ms'] - p0['cpu_ms']
        total_cpu_delta += cpu_delta
        any_measured = True
        if len(by_pid) == 1:
          b_ms = (p1['device_uptime_s'] - p0['device_uptime_s']) * 1000.0
          if b_ms > 0:
            stats['cores_bracket'] = round(cpu_delta / b_ms, 6)
          if pts[-1]['cpu_ms'] > pts[0]['cpu_ms']:
            first_cpu = pts[0]['cpu_ms']
            last_cpu = pts[-1]['cpu_ms']
            i0 = 0
            for idx, pt in enumerate(pts):
              if pt['cpu_ms'] == first_cpu:
                i0 = idx
              else:
                break
            i1 = len(pts) - 1
            for idx, pt in enumerate(pts):
              if pt['cpu_ms'] == last_cpu:
                i1 = idx
                break
            act_ms = (pts[i1]['device_uptime_s'] -
                      pts[i0]['device_uptime_s']) * 1000.0
            if act_ms > 0:
              stats['cores_active_intervals'] = round(
                  (pts[i1]['cpu_ms'] - pts[i0]['cpu_ms']) / act_ms, 6)
        if first_steady_start_ms is not None:
          before_steady = [
              p for p in pts
              if (_sample_epoch_ms(p) or float('inf')) <= first_steady_start_ms
          ]
          p0_s = before_steady[-1] if before_steady else pts[0]
          steady_delta = p1['cpu_ms'] - p0_s['cpu_ms']
          total_steady_cpu_delta += steady_delta
          any_steady_measured = True
          if len(by_pid) == 1:
            sb_ms = (p1['device_uptime_s'] - p0_s['device_uptime_s']) * 1000.0
            if sb_ms > 0:
              stats['cores_steady_bracket'] = round(steady_delta / sb_ms, 6)

    if all_rss:
      stats['rss_max_kb'] = int(max(all_rss))
    if any_measured:
      stats['cpu_delta_ms'] = round(total_cpu_delta, 3)
      if test_wall_ms and test_wall_ms > 0:
        stats['cores_test_wall'] = round(total_cpu_delta / test_wall_ms, 6)
    if any_steady_measured:
      stats['steady_cpu_delta_ms'] = round(total_steady_cpu_delta, 3)
      if steady_wall_ms and steady_wall_ms > 0:
        stats['cores_steady_wall'] = round(
            total_steady_cpu_delta / steady_wall_ms, 6)
    return stats

  return {
      'first_start_epoch_ms':
          int(first_start_ms) if first_start_ms is not None else None,
      'first_steady_start_epoch_ms':
          (int(first_steady_start_ms)
           if first_steady_start_ms is not None else None),
      'last_end_epoch_ms':
          int(last_end_ms) if last_end_ms is not None else None,
      'test_wall_ms':
          round(test_wall_ms, 3) if test_wall_ms is not None else None,
      'steady_wall_ms':
          round(steady_wall_ms, 3) if steady_wall_ms is not None else None,
      'media.swcodec':
          _summarize_daemon(lambda name: name == 'media.swcodec' or 'swcodec' in
                            name.lower()),
      'media.codec':
          _summarize_daemon(
              lambda name: (name == 'media.codec' or 'mediacodec' in name.lower(
              ) or 'media.omx' in name.lower() or 'omx@' in name.lower())),
      'hw_c2':
          _summarize_daemon(lambda name: ('swcodec' not in name.lower() and (
              '.c2@' in name.lower() or 'media.c2' in name.lower()))),
  }


def summarize_out_of_process(
    bundle_dir: str,
    manifest: Dict[str, Any],
    rows: Sequence[Dict[str, Any]],
) -> Dict[str, Any]:
  """Summarizes proc_samples.csv and sys_samples.csv over the test's rows.

  Only samples taken while the test ran are used, so that installing the test
  and collecting the bundle do not count: from _WINDOW_START_SLACK_SEC before
  the start of the first CSV row to _WINDOW_END_SLACK_SEC after the end of the
  last one (the sample requested when the last row arrives is taken shortly
  after that end). Sample times are the device uptime moved onto the device
  wall clock that the CSV rows use. CPU loads are in cores. The load of all
  codec processes is their CPU time divided by the time between the first and
  last sample used; the load of one process is its CPU time divided by the
  time it was observed for. A process that started after the first sample
  used is counted from its start, with all the CPU time it has consumed.
  """
  sampling = manifest.get('out_of_process_sampling')
  result: Dict[str, Any] = {
      'manifest': sampling if isinstance(sampling, dict) else None,
      'window_sample_count': 0,
      'window_sec': None,
      'test_duration_sec': None,
      'codec_cpu_load': None,
      'codec_cpu_ms': None,
      'codec_rss_max_kb': None,
      'codec_process_count': 0,
      'processes': [],
      'system_cpu_busy_pct': None,
      'mem_available_first_kb': None,
      'mem_available_last_kb': None,
      'mem_available_min_kb': None,
      'active_span': _compute_active_span_codec_cores((), rows, None),
      'unavailable_reason': None,
  }
  proc_rows = _read_sample_csv(os.path.join(bundle_dir, 'proc_samples.csv'))
  sys_rows = _read_sample_csv(os.path.join(bundle_dir, 'sys_samples.csv'))
  if not sys_rows and not proc_rows:
    if isinstance(sampling, dict) and sampling.get('enabled') is False:
      result['unavailable_reason'] = sampling.get('reason') or 'disabled'
    else:
      result['unavailable_reason'] = 'no sample files in the bundle'
    return result

  starts = [r['start_epoch_ms'] for r in rows if r.get('start_epoch_ms')]
  if not starts:
    result['unavailable_reason'] = 'no CSV rows to place the samples against'
    return result
  clock_offset = sample_clock_offset(sys_rows or proc_rows)
  result['active_span'] = _compute_active_span_codec_cores(
      proc_rows, rows, clock_offset)
  if clock_offset is None:
    result['unavailable_reason'] = 'the samples have no device time'
    return result
  last_row = rows[-1]
  test_start = min(starts) / 1000.0
  if last_row.get('end_epoch_ms'):
    test_end = last_row['end_epoch_ms'] / 1000.0
  elif last_row.get('status') == 'ok':
    # Written by a test that did not record when its iterations ended.
    seek_ms = (
        last_row['seek_wall_ms'] if (last_row.get('seek_wall_ms') or 0) > 0 else
        last_row.get('seeks_completed_int', 0) *
        (last_row.get('seek_median_ms') or 0.0))
    last_row_ms = ((last_row.get('startup_wall_ms') or
                    last_row.get('create_to_presenting_ms') or 0.0) + seek_ms +
                   (last_row.get('playback_wall_ms') or 0.0) +
                   (last_row.get('destroy_ms') or 0.0))
    test_end = (max(starts) + last_row_ms) / 1000.0
  else:
    # A failed or hung row of such a test does not say how long it took; the
    # sampler stops when the test exits, so take every sample after the start.
    test_end = float('inf')
  if math.isfinite(test_end):
    result['test_duration_sec'] = round(test_end - test_start, 3)
  window_start = test_start - _WINDOW_START_SLACK_SEC
  window_end = test_end + _WINDOW_END_SLACK_SEC

  def _in_window(row: Dict[str, Any]) -> bool:
    uptime = row.get('device_uptime_s')
    return (uptime is not None and
            window_start <= uptime + clock_offset <= window_end)

  sys_window = sorted((r for r in sys_rows if _in_window(r)),
                      key=lambda r: r['device_uptime_s'])
  result['window_sample_count'] = len(sys_window)
  if len(sys_window) < 2:
    result['unavailable_reason'] = (
        f'{len(sys_window)} sample(s) while the test ran; at least 2 are '
        'needed (run longer or lower --proc-sample-interval-sec)')
    return result
  first_uptime = sys_window[0]['device_uptime_s']
  window_sec = sys_window[-1]['device_uptime_s'] - first_uptime
  result['window_sec'] = round(window_sec, 3)

  first_sys, last_sys = sys_window[0], sys_window[-1]
  if all(
      sample.get(column) is not None
      for sample in (first_sys, last_sys)
      for column in ('cpu_total_ticks', 'cpu_idle_ticks')):
    total_delta = last_sys['cpu_total_ticks'] - first_sys['cpu_total_ticks']
    idle_delta = last_sys['cpu_idle_ticks'] - first_sys['cpu_idle_ticks']
    if total_delta > 0:
      result['system_cpu_busy_pct'] = round(
          100.0 * (1.0 - idle_delta / total_delta), 6)
  available = [
      r['mem_available_kb']
      for r in sys_window
      if r.get('mem_available_kb') is not None
  ]
  if available:
    result['mem_available_first_kb'] = int(available[0])
    result['mem_available_last_kb'] = int(available[-1])
    result['mem_available_min_kb'] = int(min(available))

  by_pid: Dict[int, List[Dict[str, Any]]] = {}
  for row in proc_rows:
    if _in_window(row) and row.get('pid') is not None and row.get(
        'cpu_ms') is not None:
      by_pid.setdefault(int(row['pid']), []).append(row)
  codec_cpu_ms = 0.0
  codec_rss: List[float] = []
  for pid, samples in sorted(by_pid.items()):
    samples.sort(key=lambda r: r['device_uptime_s'])
    rss = [r['rss_kb'] for r in samples if r.get('rss_kb') is not None]
    role = samples[0]['role']
    last_uptime = samples[-1]['device_uptime_s']
    start_uptime = samples[0].get('start_uptime_s')
    cpu_ms: Optional[float] = None
    span_sec: Optional[float] = None
    # The window starts at |window_start|, which may be before its first
    # sample: a process that started in between is still new to the window.
    started_in_window = (
        start_uptime is not None and
        start_uptime >= window_start - clock_offset)
    if started_in_window:
      # Everything this process has consumed, it consumed in the window.
      cpu_ms = samples[-1]['cpu_ms']
      span_sec = last_uptime - start_uptime
    elif len(samples) >= 2:
      cpu_ms = samples[-1]['cpu_ms'] - samples[0]['cpu_ms']
      span_sec = last_uptime - samples[0]['device_uptime_s']
    # Otherwise it was sampled once and started before the window: one sample
    # gives no CPU time difference, so it is listed without a load.
    result['processes'].append({
        'pid': pid,
        'role': role,
        'name': samples[0]['name'],
        'sample_count': len(samples),
        'started_in_window': started_in_window,
        'observed_sec': round(span_sec, 3) if span_sec is not None else None,
        'cpu_ms': round(cpu_ms, 3) if cpu_ms is not None else None,
        'cpu_load':
            (round(cpu_ms / (span_sec * 1000.0), 6) if
             (cpu_ms is not None and span_sec and span_sec > 0) else None),
        'rss_max_kb': int(max(rss)) if rss else None,
    })
    if role == 'codec' and cpu_ms is not None:
      result['codec_process_count'] += 1
      codec_cpu_ms += cpu_ms
      codec_rss.extend(rss)
  if result['codec_process_count'] > 0 and window_sec > 0:
    result['codec_cpu_ms'] = round(codec_cpu_ms, 3)
    result['codec_cpu_load'] = round(codec_cpu_ms / (window_sec * 1000.0), 6)
    result['codec_rss_max_kb'] = int(max(codec_rss)) if codec_rss else None
  else:
    codec_info = (sampling or {}).get('codec_process_cpu') if isinstance(
        sampling, dict) else None
    result['unavailable_reason'] = (
        (codec_info or {}).get('reason') or
        'fewer than 2 samples of a codec service process while the test ran')
  return result


def analyze_bundle(
    bundle_dir: str,
    display_name: str,
    cell_spec: Dict[str, Any],
    stall_ms: float = DEFAULT_STALL_MS,
) -> Dict[str, Any]:
  """Analyzes a single endurance bundle directory."""
  manifest_path = os.path.join(bundle_dir, 'manifest.json')
  manifest: Dict[str, Any] = {}
  valid_manifest = False
  if os.path.isfile(manifest_path):
    try:
      with open(manifest_path, 'r', encoding='utf-8') as manifest_file:
        loaded = json.load(manifest_file)
      if isinstance(loaded, dict):
        manifest = loaded
        valid_manifest = True
    except (OSError, ValueError, json.JSONDecodeError):
      manifest = {}

  manifest_args = manifest.get('args') or {}
  expected_iters = int(cell_spec.get('iterations', 1000))
  seeks_per_iter = int(
      cell_spec.get('seeks') if 'seeks' in cell_spec else (
          manifest_args.get('seeks') or 0))
  requested_gap_ms = int(
      cell_spec.get('gap_ms') if 'gap_ms' in cell_spec else (
          manifest_args.get('gap_ms') or 0))
  playback_ms = int(
      cell_spec.get('playback_ms') if 'playback_ms' in cell_spec else (
          manifest_args.get('playback_ms') or 0))

  raw_count, rows = load_authoritative_csv_rows(
      os.path.join(bundle_dir, 'results.csv'))
  row_count = len(rows)
  startup_phases = attach_startup_phases(bundle_dir, rows)
  status_counts: Dict[str, int] = {}
  error_breakdown: Dict[str, int] = {}
  total_seeks_completed = 0
  stall_count = 0
  max_ok_ctp_ms: Optional[float] = None
  max_ok_destroy_ms: Optional[float] = None
  max_ok_seek_ms: Optional[float] = None

  for row in rows:
    status = (row.get('status') or 'unknown').strip() or 'unknown'
    status_counts[status] = status_counts.get(status, 0) + 1
    total_seeks_completed += int(row.get('seeks_completed_int', 0))
    if status == 'ok':
      ctp = row.get('create_to_presenting_ms')
      dst = row.get('destroy_ms')
      prev_dst = row.get('prev_overlap_destroy_ms')
      sk_max = row.get('seek_max_ms')
      if ctp is not None:
        max_ok_ctp_ms = ctp if max_ok_ctp_ms is None else max(
            max_ok_ctp_ms, ctp)
      for d_val in (dst, prev_dst):
        if d_val is not None:
          max_ok_destroy_ms = d_val if max_ok_destroy_ms is None else max(
              max_ok_destroy_ms, d_val)
      if sk_max is not None:
        max_ok_seek_ms = sk_max if max_ok_seek_ms is None else max(
            max_ok_seek_ms, sk_max)
      if ((ctp is not None and ctp >= stall_ms) or
          (dst is not None and dst >= stall_ms) or
          (prev_dst is not None and prev_dst >= stall_ms) or
          (sk_max is not None and sk_max >= stall_ms)):
        stall_count += 1
    elif status not in EXPECTED_STRESS_STATUSES:
      ecode = (row.get('error_code') or '').strip()
      key = f'{status}:{ecode}' if ecode else status
      error_breakdown[key] = error_breakdown.get(key, 0) + 1

  ok_count = status_counts.get('ok', 0)
  expected_stress_count = sum(
      v for k, v in status_counts.items() if k in EXPECTED_STRESS_STATUSES)
  failed_count = row_count - ok_count - expected_stress_count

  cold_row = next((r for r in rows if r['iter_int'] == 0), None)
  cold_ctp_ms = (
      round(cold_row['create_to_presenting_ms'], 3) if
      (cold_row and
       cold_row.get('create_to_presenting_ms') is not None) else None)
  cold_status = cold_row.get('status') if cold_row else None

  steady_rows = [r for r in rows if r['iter_int'] >= 1]
  metrics_to_compute = (
      ALL_METRICS if
      (seeks_per_iter > 0 or total_seeks_completed > 0) else BASE_METRICS)
  steady_metrics = {
      metric: summarize_metric(steady_rows, metric)
      for metric in metrics_to_compute
  }

  steady_ok_rows = [r for r in steady_rows if r.get('status') == 'ok']
  steady_expected_stress_count = sum(
      1 for r in steady_rows
      if (r.get('status') or 'unknown').strip() in EXPECTED_STRESS_STATUSES)
  steady_failed_count = (
      len(steady_rows) - len(steady_ok_rows) - steady_expected_stress_count)

  def _drift_for(col: str) -> Dict[str, Optional[float]]:
    if len(steady_ok_rows) < 200:
      return {
          'first100_n': 0,
          'first100_median_ms': None,
          'last100_start_iter': None,
          'last100_n': 0,
          'last100_median_ms': None,
          'delta_ms': None,
          'delta_pct': None,
      }
    first_rows = steady_ok_rows[:100]
    last_rows = steady_ok_rows[-100:]
    first_vals = [r[col] for r in first_rows if r.get(col) is not None]
    last_vals = [r[col] for r in last_rows if r.get(col) is not None]
    if not first_vals or not last_vals:
      return {
          'first100_n': len(first_vals),
          'first100_median_ms':
              (round(statistics.median(first_vals), 3) if first_vals else None),
          'last100_start_iter': last_rows[0]['iter_int'] if last_vals else None,
          'last100_n': len(last_vals),
          'last100_median_ms':
              (round(statistics.median(last_vals), 3) if last_vals else None),
          'delta_ms': None,
          'delta_pct': None,
      }
    raw_first = statistics.median(first_vals)
    raw_last = statistics.median(last_vals)
    raw_delta = raw_last - raw_first
    raw_pct = (100.0 * raw_delta / raw_first) if raw_first > 0 else None
    return {
        'first100_n': len(first_vals),
        'first100_median_ms': round(raw_first, 3),
        'last100_start_iter': last_rows[0]['iter_int'],
        'last100_n': len(last_vals),
        'last100_median_ms': round(raw_last, 3),
        'delta_ms': round(raw_delta, 3),
        'delta_pct': round(raw_pct, 2) if raw_pct is not None else None,
    }

  drift = {
      'create_to_presenting_ms': _drift_for('create_to_presenting_ms'),
      'destroy_ms': _drift_for('destroy_ms'),
  }
  pss = extract_periodic_pss(bundle_dir)

  setup_error = manifest.get('setup_error')
  runner_timed_out = manifest.get('runner_timed_out')
  host_exit_code = manifest.get('host_exit_code')
  runner_exit_code = manifest.get('runner_exit_code')
  manifest_csv = manifest.get('csv') or {}
  ordered_iters = [r['iter_int'] for r in rows]
  is_contiguous = ordered_iters == list(range(row_count))
  last_status = (rows[-1].get('status') or '').strip() if rows else ''
  hung_stop = bool(rows and is_contiguous and last_status.endswith('_hung'))
  iterations_fell_short = (row_count < expected_iters and not hung_stop)
  process_exit_info = load_process_exit_info(
      bundle_dir, manifest, iterations_fell_short=iterations_fell_short)
  lmk_killed = bool(process_exit_info and process_exit_info.get('lmk_killed'))
  field_signature_errors = load_field_signature_errors(bundle_dir, manifest)
  signal_interrupted = (
      isinstance(host_exit_code, int) and host_exit_code >= 128 and
      not lmk_killed)

  base_manifest_ok = (
      os.path.isdir(bundle_dir) and valid_manifest and setup_error is None and
      not signal_interrupted and
      manifest_args.get('iterations') == expected_iters and
      bool(manifest_csv.get('csv_present')))
  is_valid_hung_stop = (
      base_manifest_ok and hung_stop and 0 < row_count <= expected_iters and
      manifest_csv.get('row_count') == row_count and
      runner_exit_code is not None)
  is_full_complete = (
      base_manifest_ok and runner_timed_out is False and
      runner_exit_code is not None and
      manifest_csv.get('row_count') == expected_iters and
      row_count == expected_iters)
  is_complete = is_full_complete or is_valid_hung_stop
  incomplete_reason: Optional[str] = None
  if lmk_killed and not is_valid_hung_stop and not is_full_complete:
    is_complete = False
    incomplete_reason = 'lmk_killed'
  manifest_wakefulness = manifest.get('wakefulness')
  if (is_complete and isinstance(manifest_wakefulness, dict) and
      manifest_wakefulness.get('device_not_awake') and failed_count > 0):
    # As in the matrix runner: without a video surface the test's failures
    # are not results, so the bundle must not feed comparisons.
    is_complete = False
    incomplete_reason = 'device_not_awake_during_run'
  bundle_status = 'complete' if is_complete else (
      'missing' if not os.path.exists(bundle_dir) else 'incomplete')
  res_metrics = compute_resource_metrics(rows)
  oop_metrics = summarize_out_of_process(bundle_dir, manifest, rows)

  return {
      'name':
          display_name,
      'bundle_dir':
          bundle_dir,
      'status':
          bundle_status,
      'incomplete_reason':
          incomplete_reason,
      'setup_error':
          setup_error,
      'runner_timed_out':
          runner_timed_out,
      'host_exit_code':
          manifest.get('host_exit_code'),
      'runner_exit_code':
          manifest.get('runner_exit_code'),
      'wall_duration_sec':
          manifest.get('wall_duration_sec'),
      'seconds_per_iteration_wall':
          manifest.get('seconds_per_iteration_wall'),
      'expected_iterations':
          expected_iters,
      'seeks_per_iteration':
          seeks_per_iter,
      'requested_gap_ms':
          requested_gap_ms,
      'playback_ms':
          playback_ms,
      'video':
          cell_spec.get('video') or manifest_args.get('video'),
      'color_mode': (cell_spec.get('color_mode') if 'color_mode' in cell_spec
                     else manifest_args.get('color_mode')),
      'experimental_features':
          (cell_spec.get('experimental_features') if 'experimental_features'
           in cell_spec else manifest_args.get('experimental_features')),
      'raw_csv_row_count':
          raw_count,
      'row_count':
          row_count,
      'ok_count':
          ok_count,
      'expected_stress_count':
          expected_stress_count,
      'failed_count':
          failed_count,
      'stall_count':
          stall_count,
      'field_error_count':
          field_signature_errors['field_error_count'],
      'field_signature_errors':
          field_signature_errors,
      'lmk_killed':
          lmk_killed,
      'process_exit_info':
          process_exit_info,
      'max_ok_ctp_ms':
          (round(max_ok_ctp_ms, 3) if max_ok_ctp_ms is not None else None),
      'max_ok_destroy_ms': (
          round(max_ok_destroy_ms, 3) if max_ok_destroy_ms is not None else None
      ),
      'max_ok_seek_ms':
          (round(max_ok_seek_ms, 3) if max_ok_seek_ms is not None else None),
      'total_seeks_completed':
          total_seeks_completed,
      'status_counts':
          status_counts,
      'error_breakdown':
          error_breakdown,
      'cold_row0': {
          'status': cold_status,
          'create_to_presenting_ms': cold_ctp_ms,
      },
      'steady_metrics':
          steady_metrics,
      'steady_ok_count':
          len(steady_ok_rows),
      'slow_rows':
          compute_slow_rows(rows, stall_ms),
      'drift':
          drift,
      'package_pss':
          pss,
      'resource_metrics':
          res_metrics,
      'out_of_process':
          oop_metrics,
      'steady_only': {
          'steady_ok_count':
              len(steady_ok_rows),
          'expected_stress_count':
              expected_stress_count,
          'steady_expected_stress_count':
              steady_expected_stress_count,
          'failed_count':
              failed_count,
          'steady_failed_count':
              steady_failed_count,
          'first_start_epoch_ms':
              res_metrics['first_start_epoch_ms'],
          'first_steady_start_epoch_ms':
              res_metrics['first_steady_start_epoch_ms'],
          'last_end_epoch_ms':
              res_metrics['last_end_epoch_ms'],
          'create_to_presenting_ms':
              steady_metrics['create_to_presenting_ms'],
          'destroy_ms':
              steady_metrics['destroy_ms'],
          'seek_median_ms':
              steady_metrics.get('seek_median_ms'),
          'seek_max_ms':
              steady_metrics.get('seek_max_ms'),
          'startup_cpu_load':
              res_metrics['startup_cpu_load'],
          'seek_wall_ms':
              res_metrics['seek_wall_ms'],
          'seek_cpu_ms':
              res_metrics['seek_cpu_ms'],
          'seek_cpu_load':
              res_metrics['seek_cpu_load'],
          'playback_cpu_ms':
              res_metrics['steady_playback_cpu_ms'],
          'playback_cpu_load':
              res_metrics['steady_playback_cpu_load'],
          'rss_kb':
              res_metrics['steady_rss_kb'],
          'rss_peak_kb':
              res_metrics['steady_rss_peak_kb'],
          'rss_peak_median_kb':
              res_metrics['steady_rss_peak_median_kb'],
          'rss_peak_max_kb':
              res_metrics['steady_rss_peak_max_kb'],
          'early_dropped_video_frames_total':
              res_metrics['steady_early_dropped_video_frames_total'],
          'rows_with_early_drops':
              res_metrics['steady_rows_with_early_drops'],
          'media_swcodec':
              oop_metrics['active_span']['media.swcodec'],
          'media_codec':
              oop_metrics['active_span']['media.codec'],
          'hw_c2':
              oop_metrics['active_span']['hw_c2'],
      },
      'log_events':
          count_log_events(
              os.path.join(bundle_dir, 'logcat.txt'), row_count, rows),
      'wakefulness': (manifest.get('wakefulness') if isinstance(
          manifest.get('wakefulness'), dict) else None),
      'audio_sink':
          load_audio_sink_facts(bundle_dir, manifest),
      'device_state': (manifest.get('device_state') if isinstance(
          manifest.get('device_state'), dict) else None),
      'apk': (
          manifest.get('apk') if isinstance(manifest.get('apk'), dict) else None
      ),
      'logcat_capture': (manifest.get('logcat') if isinstance(
          manifest.get('logcat'), dict) else None),
      'screen_stats':
          compute_screen_stats(rows),
      'startup_phases':
          startup_phases,
  }


def load_audio_sink_facts(
    bundle_dir: str,
    manifest: Dict[str, Any],
) -> Optional[Dict[str, Any]]:
  """Returns the audio sink facts of a bundle, or None if there are none.

  Recomputed from logcat.txt, so that bundles written before the runner
  recorded them have them and all bundles are read by the same code; the
  runner's copy in the manifest is the fallback.
  """
  if endurance_audio_facts is not None:
    try:
      return endurance_audio_facts.extract_from_file(
          os.path.join(bundle_dir, 'logcat.txt'))
    except Exception:  # pylint: disable=broad-except
      pass
  recorded = manifest.get('audio_sink')
  if isinstance(recorded, dict) and recorded.get('available'):
    return recorded
  return None


def count_field_signature_errors(logcat_path: str) -> Dict[str, Any]:
  """Counts logcat lines matching field MediaCodec / OMX failure signatures."""
  by_signature = {name: 0 for name, _, _ in FIELD_SIGNATURE_PATTERNS}
  if not os.path.isfile(logcat_path):
    return {
        'available': False,
        'field_error_count': 0,
        'by_signature': by_signature,
    }

  start_proc_pids: Set[int] = set()
  test_log_pids: Set[int] = set()
  candidates: List[Tuple[Optional[int], str]] = []
  try:
    with open(logcat_path, 'r', encoding='utf-8', errors='replace') as log_file:
      for raw_line in log_file:
        line = raw_line.rstrip('\r\n')
        if not line:
          continue
        parsed = _THREADTIME_RE.match(line)
        if parsed:
          pid: Optional[int] = int(parsed.group(2))
          message = parsed.group(4)
          if message.startswith('endurance_runner:'):
            continue
          started = _START_PROC_RE.search(message)
          if started:
            start_proc_pids.add(int(started.group(1)))
          if 'player_endurance_test.cc' in message:
            test_log_pids.add(pid)
        else:
          pid = None
          message = line
        if any(
            regex.search(message) for _, regex, _ in FIELD_SIGNATURE_PATTERNS):
          candidates.append((pid, message))
  except OSError:
    return {
        'available': False,
        'field_error_count': 0,
        'by_signature': by_signature,
    }

  test_pids = start_proc_pids | test_log_pids
  field_error_count = 0
  for pid, message in candidates:
    in_test_proc = (not test_pids) or (pid is None) or (pid in test_pids)
    matched_line = False
    for name, regex, scope in FIELD_SIGNATURE_PATTERNS:
      if scope == 'test' and not in_test_proc:
        continue
      if (scope == 'codec_or_test' and not in_test_proc and
          not _CODEC_CONTEXT_RE.search(message)):
        continue
      if scope == 'hex_error' and (_MEM_ADDRESS_LINE_RE.search(message) or
                                   not _HEX_ERROR_CONTEXT_RE.search(message) or
                                   not _ERROR_WORD_RE.search(message)):
        continue
      if regex.search(message):
        by_signature[name] += 1
        matched_line = True
    if matched_line:
      field_error_count += 1

  return {
      'available': True,
      'field_error_count': field_error_count,
      'by_signature': by_signature,
  }


def load_field_signature_errors(
    bundle_dir: str,
    manifest: Dict[str, Any],
) -> Dict[str, Any]:
  """Returns field-signature logcat error counts (recomputed, or manifest)."""
  recomputed = count_field_signature_errors(
      os.path.join(bundle_dir, 'logcat.txt'))
  if recomputed['available']:
    return recomputed
  recorded = manifest.get('field_signature_errors')
  if isinstance(recorded, dict) and recorded.get('available'):
    return recorded
  if isinstance(manifest.get('field_error_count'), int):
    return {
        'available': True,
        'field_error_count': int(manifest['field_error_count']),
        'by_signature': recomputed['by_signature'],
    }
  return recomputed


def _parse_exit_info_text(text: str) -> List[Dict[str, Any]]:
  """Parses `dumpsys activity exit-info` blocks (newest first as dumped)."""
  if not text:
    return []
  headers = list(_EXIT_INFO_BLOCK_RE.finditer(text))
  entries: List[Dict[str, Any]] = []
  for idx, match in enumerate(headers):
    start = match.end()
    end = headers[idx + 1].start() if idx + 1 < len(headers) else len(text)
    block = text[start:end]
    fields: Dict[str, str] = {}
    for raw_line in block.splitlines():
      kv = _EXIT_INFO_KV_RE.match(raw_line)
      if kv:
        fields[kv.group(1)] = kv.group(2).strip()
    proc_name = fields.get('process', '')
    if proc_name and not (proc_name == 'org.chromium.native_test' or
                          proc_name.startswith('org.chromium.native_test:')):
      continue
    pid_val: Optional[int] = None
    if 'pid' in fields:
      try:
        pid_val = int(fields['pid'])
      except ValueError:
        pid_val = None
    reason_raw = fields.get('reason', '')
    reason_code: Optional[int] = None
    reason_name = ''
    code_first = _EXIT_INFO_REASON_CODE_FIRST_RE.match(reason_raw)
    if code_first:
      reason_code = int(code_first.group(1))
      reason_name = (code_first.group(2) or '').strip()
    else:
      name_first = _EXIT_INFO_REASON_NAME_FIRST_RE.match(reason_raw)
      if name_first:
        reason_name = name_first.group(1).strip()
        if name_first.group(2):
          reason_code = int(name_first.group(2))
    is_lmk = (
        reason_code == 3 or 'LOW_MEMORY' in reason_name.upper() or
        'LOW_MEMORY' in reason_raw.upper())
    entries.append({
        'index': int(match.group(1)),
        'timestamp': fields.get('timestamp') or None,
        'pid': pid_val,
        'process': proc_name or None,
        'reason_raw': reason_raw or None,
        'reason_code': reason_code,
        'reason_name': reason_name or None,
        'is_lmk': is_lmk,
    })
  return entries


def _extract_lmk_line_pid(line: str, proc_name: str) -> Optional[int]:
  """Extracts the killed PID from an lmkd / ActivityManager / am_kill line."""
  escaped = re.escape(proc_name)
  for pat in (
      r'(\d+):' + escaped + r'(?![\w:])',
      escaped + r"""['"]?\s*\((\d+)\)""",
      r'\[\d+,(\d+),' + escaped + r'(?![\w:])',
  ):
    m = re.search(pat, line)
    if m:
      try:
        return int(m.group(1))
      except ValueError:
        return None
  return None


def load_process_exit_info(
    bundle_dir: str,
    manifest: Dict[str, Any],
    *,
    iterations_fell_short: bool = True,
) -> Optional[Dict[str, Any]]:
  """Loads `:test_process` exit / LMK classification from manifest or files."""
  recorded = manifest.get('process_exit_info')
  if isinstance(recorded, dict) and 'lmk_killed' in recorded:
    latest_rec = recorded.get('latest_exit')
    valid_proc = (not isinstance(latest_rec, dict) or
                  latest_rec.get('process') in (None, _TEST_PROCESS_NAME) or
                  bool(recorded.get('logcat_lmk')))
    out = dict(recorded)
    out['lmk_killed'] = bool(recorded['lmk_killed'] and valid_proc and
                             iterations_fell_short)
    return out

  exit_path = os.path.join(bundle_dir, 'exit_info.txt')
  logcat_path = os.path.join(bundle_dir, 'logcat.txt')
  exit_text = ''
  has_exit_file = os.path.isfile(exit_path)
  if has_exit_file:
    try:
      with open(exit_path, 'r', encoding='utf-8', errors='replace') as f:
        exit_text = f.read()
    except OSError:
      exit_text = ''

  test_pids: Set[int] = set()
  lmk_lines: List[str] = []
  if os.path.isfile(logcat_path):
    try:
      with open(logcat_path, 'r', encoding='utf-8', errors='replace') as f:
        for raw_line in f:
          started = _START_PROC_RE.search(raw_line)
          if started:
            test_pids.add(int(started.group(1)))
          elif 'player_endurance_test.cc' in raw_line:
            parsed = _THREADTIME_RE.match(raw_line.rstrip('\r\n'))
            if parsed:
              test_pids.add(int(parsed.group(2)))
          if _LOGCAT_LMK_RE.search(raw_line):
            lmk_lines.append(raw_line)
    except OSError:
      pass

  logcat_lmk = False
  for lmk_line in lmk_lines:
    line_pid = _extract_lmk_line_pid(lmk_line, _TEST_PROCESS_NAME)
    if test_pids and line_pid is not None and line_pid not in test_pids:
      continue
    logcat_lmk = True
    break

  if not has_exit_file and not logcat_lmk:
    return None

  entries = _parse_exit_info_text(exit_text)
  proc_entries = [e for e in entries if e.get('process') == _TEST_PROCESS_NAME]
  if test_pids:
    matched = [e for e in proc_entries if e.get('pid') in test_pids]
  else:
    matched = proc_entries
  latest = matched[0] if matched else None
  return {
      'available':
          bool(entries or has_exit_file),
      'lmk_killed':
          bool(
              iterations_fell_short and
              ((latest and latest.get('is_lmk')) or logcat_lmk)),
      'logcat_lmk':
          logcat_lmk,
      'latest_exit':
          latest,
  }


def attach_startup_phases(
    bundle_dir: str,
    rows: Sequence[Dict[str, Any]],
) -> Optional[Dict[str, Any]]:
  """Reads the startup phases of a bundle's logcat.txt.

  Stores in each row, under `phases`, the durations of the player of its
  iteration (see endurance_startup_phases.DERIVED), and returns the summary
  over the `ok` rows 1..N-1. None if the log has no player; an error dict if
  extraction raised an unexpected exception.
  """
  if endurance_startup_phases is None:
    return None
  try:
    players = endurance_startup_phases.extract_from_file(
        os.path.join(bundle_dir, 'logcat.txt'))
    if not players:
      return None
    by_iteration = {
        player['iteration']: player
        for player in players
        if player['iteration'] is not None
    }
    for row in rows:
      player = by_iteration.get(row['iter_int'])
      if player is not None:
        row['phases'] = endurance_startup_phases.derived_durations(player)
    return endurance_startup_phases.summarize_players(
        players, [r['iter_int'] for r in rows if r.get('status') == 'ok'])
  except OSError:
    return None
  except Exception as exc:  # pylint: disable=broad-except
    err_str = f'{type(exc).__name__}: {exc}'
    return {
        'available': False,
        'reason': f'startup phase extraction failed: {err_str}',
        'error': err_str,
    }


def _row_phase(key: str):
  return lambda row: (row.get('phases') or {}).get(key)


def _row_ratio(numerator: str, denominator: str):

  def _value(row: Dict[str, Any]) -> Optional[float]:
    if row.get(numerator) is None or (row.get(denominator) or 0) <= 0:
      return None
    return row[numerator] / row[denominator]

  return _value


ScreenMetric = collections.namedtuple(
    'ScreenMetric', ['key', 'label', 'unit', 'digits', 'value'])

# The per-row quantities compared between the arms of a screen group. To
# compare something new, add a row: `value` maps a parsed CSV row to a number
# or None.
SCREEN_METRICS = (
    ScreenMetric('create_to_presenting_ms', '`create_to_presenting_ms`', 'ms',
                 1, lambda r: r.get('create_to_presenting_ms')),
    ScreenMetric('seek_median_ms', '`seek_median_ms`', 'ms', 1,
                 lambda r: r.get('seek_median_ms')),
    ScreenMetric('destroy_ms', '`destroy_ms`', 'ms', 1,
                 lambda r: r.get('destroy_ms')),
    ScreenMetric('startup_cpu_load', 'Startup CPU load', 'cores', 3,
                 _row_ratio('startup_cpu_ms', 'startup_wall_ms')),
    ScreenMetric('seek_cpu_load', 'Seek CPU load', 'cores', 3,
                 _row_ratio('seek_cpu_ms', 'seek_wall_ms')),
    ScreenMetric('playback_cpu_load', 'Playback CPU load', 'cores', 3,
                 _row_ratio('playback_cpu_ms', 'playback_wall_ms')),
    ScreenMetric('playback_steady_rate', 'Clock rate, steady spans', '', 4,
                 steady_rate_of_row),
    # Startup phases, from the log lines of each row's player.
    ScreenMetric('audio_codec_create_ms', 'Phase: audio codec creation', 'ms',
                 1, _row_phase('audio_codec_create_ms')),
    ScreenMetric('create_to_video_codec_start_ms',
                 'Phase: create -> video codec creation starts', 'ms', 1,
                 _row_phase('create_to_video_codec_start_ms')),
    ScreenMetric('video_codec_create_ms', 'Phase: video codec creation', 'ms',
                 1, _row_phase('video_codec_create_ms')),
    ScreenMetric('create_to_video_first_output_ms',
                 'Phase: create -> first video output', 'ms', 1,
                 _row_phase('create_to_video_first_output_ms')),
    ScreenMetric('video_first_input_to_output_ms',
                 'Phase: first video input -> first output', 'ms', 1,
                 _row_phase('video_first_input_to_output_ms')),
    ScreenMetric('video_codec_to_prerolled_ms',
                 'Phase: video codec ready -> video prerolled', 'ms', 1,
                 _row_phase('video_codec_to_prerolled_ms')),
    ScreenMetric('create_to_audio_prerolled_ms',
                 'Phase: create -> audio prerolled', 'ms', 1,
                 _row_phase('create_to_audio_prerolled_ms')),
)

# Standard error of a median of n values, as a multiple of IQR / sqrt(n), for
# values that are roughly normal: 1.2533 * sigma / sqrt(n) with sigma =
# IQR / 1.349.
_MEDIAN_SE_PER_IQR = 1.2533 / 1.349
# A difference between two arms is a candidate if it exceeds this many times
# the noise estimated within the cells.
_SCREEN_NOISE_FACTOR = 2.0


def spread_stats(values: Sequence[float]) -> Dict[str, Any]:
  """Describes how `values` (in row order) scatter within one cell.

  `iqr` is the interquartile range and `half_split_diff` the difference
  between the medians of the second and the first half of the rows, which
  shows a drift within the cell that the IQR hides. `median_se` estimates the
  standard error of the median from the IQR. With fewer than two values there
  is no spread to report.
  """
  n = len(values)
  result: Dict[str, Any] = {
      'n': n,
      'median': None,
      'p25': None,
      'p75': None,
      'iqr': None,
      'half_split_diff': None,
      'median_se': None,
  }
  if n == 0:
    return result
  result['median'] = round(statistics.median(values), 6)
  if n < 2:
    return result
  quartiles = statistics.quantiles(values, n=4, method='inclusive')
  iqr = quartiles[2] - quartiles[0]
  result['p25'] = round(quartiles[0], 6)
  result['p75'] = round(quartiles[2], 6)
  result['iqr'] = round(iqr, 6)
  result['median_se'] = round(_MEDIAN_SE_PER_IQR * iqr / math.sqrt(n), 6)
  if n >= 4:
    half = n // 2
    result['half_split_diff'] = round(
        statistics.median(values[n - half:]) - statistics.median(values[:half]),
        6)
  return result


def compute_screen_stats(rows: Sequence[Dict[str, Any]]) -> Dict[str, Any]:
  """spread_stats() of every screen metric over the ok rows 1..N-1."""
  steady_ok_rows = [
      r for r in rows if r.get('status') == 'ok' and r['iter_int'] >= 1
  ]
  stats: Dict[str, Any] = {}
  for metric in SCREEN_METRICS:
    values = [metric.value(r) for r in steady_ok_rows]
    stats[metric.key] = spread_stats([v for v in values if v is not None])
  return stats


def screen_verdict(
    baseline: Dict[str, Any],
    arm: Dict[str, Any],
    control_delta: Optional[float] = None,
) -> Dict[str, Any]:
  """Compares one metric of an arm with the baseline of its screen group.

  Both are spread_stats() of cells that ran once. The verdict is:
    no_data        one of the cells has no value.
    too_few_rows   one of the cells has fewer than SMALL_N values: a median
                   of so few rows moves with single rows, so no difference
                   is called, whatever the delta.
    within_noise   |delta| is at most `threshold`.
    no_spread      the cells differ but every row of each repeats one value,
                   so the threshold would be 0: not called.
    candidate      |delta| exceeds `threshold`. One pass cannot show that a
                   difference repeats, so this is a reason to run more passes
                   and not a result.
  `threshold` is _SCREEN_NOISE_FACTOR times the largest of: the standard
  error of the difference of the two medians (from the IQRs), the baseline's
  half-split difference, and, if the group has a control arm that runs what
  the baseline runs, the control's own |delta|.
  """
  result: Dict[str, Any] = {
      'n': arm['n'],
      'median': arm['median'],
      'iqr': arm['iqr'],
      'delta': None,
      'threshold': None,
      'verdict': 'no_data',
  }
  if not baseline['n'] or not arm['n']:
    return result
  result['delta'] = round(arm['median'] - baseline['median'], 6)
  if baseline['n'] < SMALL_N or arm['n'] < SMALL_N:
    result['verdict'] = 'too_few_rows'
    return result
  noise = max(
      math.hypot(baseline['median_se'], arm['median_se']),
      abs(baseline['half_split_diff'] or 0.0), abs(control_delta or 0.0))
  result['threshold'] = round(_SCREEN_NOISE_FACTOR * noise, 6)
  if result['threshold'] <= 0 and result['delta'] != 0:
    # Both cells repeat one value each (a quantized metric): there is no
    # scatter to measure the difference against.
    result['verdict'] = 'no_spread'
    return result
  result['verdict'] = ('candidate' if abs(result['delta']) > result['threshold']
                       else 'within_noise')
  return result


def _comparable_xruns_of_facts(
    facts: Optional[Dict[str, Any]],) -> Dict[str, Any]:
  """Returns the comparable per-stream xrun/underrun dict for `facts`."""
  if facts and isinstance(facts.get('comparable_xruns'), dict):
    return facts['comparable_xruns']
  if endurance_audio_facts is not None:
    return endurance_audio_facts.comparable_stream_xruns(facts)
  return {
      'sink': facts.get('sink') if facts else None,
      'logged': False,
      'reason': 'not_logged' if facts else 'no_facts',
      'streams_closed': None,
      'streams_with_xruns': None,
      'xruns_per_stream': None,
  }


def _summarize_screen_audio_sink(
    facts: Optional[Dict[str, Any]],) -> Optional[Dict[str, Any]]:
  """Summarizes per-cell audio sink parameters & xruns for screening JSON."""
  if not facts:
    return None
  audiotrack = facts.get('audiotrack') or {}
  aaudio = facts.get('aaudio') or {}
  mmap = facts.get('mmap') or {}
  fallback = facts.get('fallback') or {}
  return {
      'sink': facts.get('sink'),
      'comparable_xruns': _comparable_xruns_of_facts(facts),
      'audiotrack': {
          'player_sinks_created': audiotrack.get('player_sinks_created', 0),
          'streams_closed': audiotrack.get('streams_closed', 0),
          'xruns_logged': bool(audiotrack.get('xruns_logged')),
          'xrun_count_unreadable': audiotrack.get('xrun_count_unreadable', 0),
          'streams_with_xruns': audiotrack.get('streams_with_xruns'),
          'xruns_per_stream': audiotrack.get('xruns_per_stream'),
      },
      'aaudio': {
          'pull_sinks_requested': aaudio.get('pull_sinks_requested', 0),
          'pull_sinks_created': aaudio.get('pull_sinks_created', 0),
          'streams_closed': aaudio.get('streams_closed', 0),
          'burst_frames': aaudio.get('burst_frames') or {},
          'requested_buffer_sizes': aaudio.get('requested_buffer_sizes') or {},
          'perf_modes': aaudio.get('perf_modes') or {},
          'sharing_modes': aaudio.get('sharing_modes') or {},
          'capacity_frames': aaudio.get('capacity_frames') or {},
          'buffer_size_frames': aaudio.get('buffer_size_frames') or {},
          'deferred_starts': aaudio.get('deferred_starts'),
          'open_ms': aaudio.get('open_ms'),
          'start_ms': aaudio.get('start_ms'),
          'deferred_start_ms': aaudio.get('deferred_start_ms'),
          'effective_start_ms': aaudio.get('effective_start_ms'),
          'close_ms': aaudio.get('close_ms'),
          'xruns_logged': bool(aaudio.get('xruns_logged')),
          'xrun_count_unreadable': aaudio.get('xrun_count_unreadable', 0),
          'streams_with_xruns': aaudio.get('streams_with_xruns', 0),
          'xruns_per_stream': aaudio.get('xruns_per_stream'),
          'startup_xruns_logged': bool(aaudio.get('startup_xruns_logged')),
          'streams_with_startup_xruns':
              (aaudio.get('streams_with_startup_xruns')),
          'startup_xruns_per_stream': aaudio.get('startup_xruns_per_stream'),
          'steady_xruns_logged': bool(aaudio.get('steady_xruns_logged')),
          'streams_with_steady_xruns': aaudio.get('streams_with_steady_xruns'),
          'steady_xruns_per_stream': aaudio.get('steady_xruns_per_stream'),
      },
      'mmap_path': mmap.get('path'),
      'fallback_total': fallback.get('total', 0),
  }


def compute_screen_comparisons(
    cells: Sequence[Dict[str, Any]],
    analyzed_cells: Dict[str, Dict[str, Any]],
) -> List[Dict[str, Any]]:
  """Compares the arms of every screen group with the group's baseline.

  Only complete bundles are compared. An arm that runs exactly what the
  baseline runs (same workload and features) is a control: its deltas are
  noise by construction, and widen the thresholds of the other arms.
  """
  groups: Dict[str, List[Dict[str, Any]]] = {}
  for cell in cells:
    if cell.get('screen_group') is not None:
      groups.setdefault(cell['screen_group'], []).append(cell)

  def _stats(cell: Dict[str, Any]) -> Optional[Dict[str, Any]]:
    bundle = analyzed_cells.get(cell['name'])
    if not bundle or bundle['status'] != 'complete':
      return None
    return bundle['screen_stats']

  def _same_run(cell: Dict[str, Any], other: Dict[str, Any]) -> bool:
    return (_workload_signature(cell) == _workload_signature(other) and
            cell.get('logcat_mode') == other.get('logcat_mode'))

  # Harness keys that are treatments (not a change of workload) when comparing
  # screening arms against a group baseline.
  treatment_keys = frozenset(
      {'experimental_features', 'max_video_resolution', 'iterations'})

  results: List[Dict[str, Any]] = []
  for group_name, members in groups.items():
    baseline_cell = next(c for c in members if c.get('screen_baseline'))
    baseline_stats = _stats(baseline_cell)
    arms: List[Dict[str, Any]] = []
    for cell in members:
      bundle = analyzed_cells.get(cell['name'])
      workload_diffs = [
          f'{key}={cell.get(key, default)}'
          for key, default in _WORKLOAD_DEFAULTS
          if key not in treatment_keys and
          cell.get(key, default) != baseline_cell.get(key, default)
      ]
      arms.append({
          'arm':
              cell['screen_arm'],
          'cell':
              cell['name'],
          'baseline':
              cell is baseline_cell,
          'control': (cell is not baseline_cell and
                      _same_run(cell, baseline_cell)),
          'workload_differs': (cell is not baseline_cell and
                               bool(workload_diffs)),
          'workload_options':
              ', '.join(workload_diffs),
          'experimental_features':
              cell.get('experimental_features', ''),
          'logcat_mode':
              cell.get('logcat_mode'),
          # What the cell runs differently from the baseline besides the
          # features: an arm can be a harness option.
          'options':
              ', '.join(
                  f'{key}={cell.get(key, default)}'
                  for key, default in _WORKLOAD_DEFAULTS
                  if key != 'experimental_features' and
                  cell.get(key, default) != baseline_cell.get(key, default)),
          'status':
              bundle['status'] if bundle else 'missing',
          'steady_ok_count':
              bundle['steady_ok_count'] if bundle else 0,
          'failed_count':
              bundle['failed_count'] if bundle else 0,
          'stall_count':
              bundle['stall_count'] if bundle else 0,
          'preroll': ((bundle.get('startup_phases') or {}).get('preroll')
                      if bundle else None),
          'teardown': ((bundle.get('startup_phases') or {}).get('teardown')
                       if bundle else None),
          'audio_backpressure': (
              (bundle.get('startup_phases') or {}).get('audio_backpressure')
              if bundle else None),
          'audio_sink': (_summarize_screen_audio_sink(bundle.get('audio_sink'))
                         if bundle else None),
      })
    metrics: List[Dict[str, Any]] = []
    for metric in SCREEN_METRICS:
      if baseline_stats is None or not baseline_stats[metric.key]['n']:
        continue
      baseline = baseline_stats[metric.key]
      control_deltas = []
      for cell, arm in zip(members, arms):
        stats = _stats(cell)
        if arm['control'] and stats and stats[metric.key]['n']:
          control_deltas.append(
              abs(stats[metric.key]['median'] - baseline['median']))
      control_delta = max(control_deltas) if control_deltas else None
      comparisons: List[Dict[str, Any]] = []
      for cell, arm in zip(members, arms):
        if arm['baseline']:
          continue
        stats = _stats(cell)
        comparison = (
            screen_verdict(baseline, stats[metric.key], None
                           if arm['control'] else control_delta) if stats else {
                               'n': 0,
                               'median': None,
                               'iqr': None,
                               'delta': None,
                               'threshold': None,
                               'verdict': 'no_data'
                           })
        if arm['workload_differs'] and comparison['verdict'] != 'no_data':
          comparison['verdict'] = 'workload_differs'
        comparison['arm'] = arm['arm']
        comparisons.append(comparison)
      metrics.append({
          'key': metric.key,
          'baseline': baseline,
          'control_delta': control_delta,
          'arms': comparisons,
      })
    results.append({
        'group':
            group_name,
        'baseline_arm':
            baseline_cell['screen_arm'],
        'baseline_status':
            next(arm['status'] for arm in arms if arm['baseline']),
        'arms':
            arms,
        'metrics':
            metrics,
    })
  return results


def _steady_stat(metric: str, stat: str):
  return lambda b: (b['steady_metrics'].get(metric) or {}).get(stat)


def _resource_stat(metric: str, stat: Optional[str] = None):
  if stat is None:
    return lambda b: b['resource_metrics'].get(metric)
  return lambda b: (b['resource_metrics'].get(metric) or {}).get(stat)


def _log_count(key: str):
  # A bundle without rows has a logcat.txt too, with nothing of the test in it.
  return lambda b: (
      b['log_events']['counts'].get(key) if b['row_count'] else None)


def _audio_comparable_xrun_median(bundle: Dict[str, Any]) -> Optional[float]:
  if not bundle.get('row_count') or not bundle.get('audio_sink'):
    return None
  comp = _comparable_xruns_of_facts(bundle['audio_sink'])
  stats = comp.get('xruns_per_stream') if comp.get('logged') else None
  return stats.get('median') if isinstance(stats, dict) else None


def _aaudio_steady_xrun_median(bundle: Dict[str, Any]) -> Optional[float]:
  if not bundle.get('row_count') or not bundle.get('audio_sink'):
    return None
  aaudio = bundle['audio_sink'].get('aaudio') or {}
  stats = (
      aaudio.get('steady_xruns_per_stream')
      if aaudio.get('steady_xruns_logged') else None)
  return stats.get('median') if isinstance(stats, dict) else None


HeadlineMetric = collections.namedtuple(
    'HeadlineMetric', ['key', 'label', 'unit', 'digits', 'getter'])

# Metrics that are themselves differences and can be near zero or negative: a
# change of them as a percentage of their value means nothing.
_NO_PERCENT_METRICS = frozenset({
    'rss_growth_kb',
    'audio_xruns_per_stream_median',
    'aaudio_steady_xruns_per_stream_median',
})

# Metrics that are a median or percentile over the rows of a run. With fewer
# than SMALL_N rows they move with single rows.
_ROW_STATISTIC_METRICS = frozenset({
    'ctp_median_ms', 'ctp_p95_ms', 'seek_median_ms', 'destroy_median_ms',
    'startup_cpu_load', 'seek_cpu_load', 'playback_cpu_load',
    'playback_media_rate', 'playback_steady_rate'
})

# The metrics compared between the arms of a pair and across the runs of a
# `repeat` cell. CPU loads are in cores (1.0 is one core fully busy).
HEADLINE_METRICS = (
    HeadlineMetric('ctp_median_ms', 'Steady `create_to_presenting_ms` median',
                   'ms', 2, _steady_stat('create_to_presenting_ms', 'median')),
    HeadlineMetric('ctp_p95_ms', 'Steady `create_to_presenting_ms` p95', 'ms',
                   2, _steady_stat('create_to_presenting_ms', 'p95')),
    HeadlineMetric('seek_median_ms', 'Steady `seek_median_ms` median', 'ms', 2,
                   _steady_stat('seek_median_ms', 'median')),
    HeadlineMetric('destroy_median_ms', 'Steady `destroy_ms` median', 'ms', 2,
                   _steady_stat('destroy_ms', 'median')),
    HeadlineMetric('failed_count', 'Failed iterations', '', 0,
                   lambda b: b['failed_count'] if b['row_count'] else None),
    HeadlineMetric('startup_cpu_load',
                   'Startup CPU load, test process (median)', 'cores', 3,
                   _resource_stat('startup_cpu_load', 'median')),
    HeadlineMetric('seek_cpu_load', 'Seek CPU load, test process (median)',
                   'cores', 3, _resource_stat('seek_cpu_load', 'median')),
    HeadlineMetric('playback_cpu_load',
                   'Playback CPU load, test process (median)', 'cores', 3,
                   _resource_stat('playback_cpu_load', 'median')),
    HeadlineMetric('codec_cpu_load', 'CPU load, codec service processes',
                   'cores', 3, lambda b: b['out_of_process']['codec_cpu_load']),
    HeadlineMetric('system_cpu_busy_pct', 'System CPU busy', '%', 2,
                   lambda b: b['out_of_process']['system_cpu_busy_pct']),
    HeadlineMetric('rss_end_kb', 'Test process RSS, last row', 'kB', 0,
                   _resource_stat('rss_end_kb')),
    HeadlineMetric('rss_peak_kb', 'Test process RSS, peak', 'kB', 0,
                   _resource_stat('rss_peak_kb')),
    HeadlineMetric('rss_growth_kb', 'Test process RSS, last row - first row',
                   'kB', 0, _resource_stat('rss_growth_kb')),
    HeadlineMetric('mem_available_min_kb', 'System `MemAvailable`, minimum',
                   'kB', 0,
                   lambda b: b['out_of_process']['mem_available_min_kb']),
    HeadlineMetric('dropped_frame_rate_pct', 'Dropped video frames', '%', 3,
                   _resource_stat('dropped_frame_rate_pct')),
    HeadlineMetric('playback_media_rate',
                   'Media time / wall time in playback (median)', '', 3,
                   _resource_stat('playback_media_rate', 'median')),
    HeadlineMetric('playback_steady_rate',
                   'Clock rate over steady playback spans (median)', '', 4,
                   _resource_stat('playback_steady_rate', 'median')),
    HeadlineMetric('audio_xruns_per_stream_median',
                   'Audio xruns / underruns per stream (median)', '', 2,
                   _audio_comparable_xrun_median),
    HeadlineMetric('aaudio_steady_xruns_per_stream_median',
                   'AAudio steady xruns per stream (median)', '', 2,
                   _aaudio_steady_xrun_median),
    HeadlineMetric('log_video_codec_create_cpp', 'Log: video codec creations '
                   '(C++)', '', 0, _log_count('video_codec_create_cpp')),
    HeadlineMetric('log_hw_decoder_create_java',
                   'Log: hardware decoder creations (Java)', '', 0,
                   _log_count('hw_decoder_create_java')),
    HeadlineMetric('log_ndk_codec_create',
                   'Log: codec creations through the NDK', '', 0,
                   _log_count('ndk_codec_create')),
    HeadlineMetric('log_codec_reinit', 'Log: codec re-initializations', '', 0,
                   _log_count('codec_reinit')),
    HeadlineMetric('log_mediacodec_reclaim', 'Log: `MediaCodec::reclaim`', '',
                   0, _log_count('mediacodec_reclaim')),
    HeadlineMetric('log_resource_reclaim', 'Log: resource reclaim lines', '', 0,
                   _log_count('resource_reclaim')),
    HeadlineMetric('log_codec_create_retry', 'Log: codec creation retries', '',
                   0, _log_count('codec_create_retry')),
    HeadlineMetric('log_codec_error', 'Log: codec error lines', '', 0,
                   _log_count('codec_error')),
    HeadlineMetric(
        'field_error_count', 'Log: field-signature codec error lines', '', 0,
        lambda b: (b['field_error_count'] if (b['row_count'] and b[
            'field_signature_errors']['available']) else None)),
    HeadlineMetric('log_codec_release_timeout',
                   'Log: forced codec teardown lines', '', 0,
                   _log_count('codec_release_timeout')),
    HeadlineMetric(
        'log_codec_release_timeout_episodes',
        'Log: forced codec teardown episodes', '', 0, lambda b:
        (b['log_events']['episodes'].get('codec_release_timeout')
         if b['row_count'] else None)),
    HeadlineMetric(
        'log_blocking_reclaims_ge_400_ms',
        'Log: `MediaCodec::reclaim` blocking >= 400 ms', '', 0, lambda b: (
            (b['log_events']['blocking_reclaims'] or {}).get('ge_400_ms')
            if b['row_count'] else None)),
)

_WORKLOAD_DEFAULTS = (
    ('iterations', 1000),
    ('video', 'vertical_1080p_24_fps_399_av1.dmp'),
    ('audio', 'beneath_the_canopy_aac_stereo.dmp'),
    ('gap_ms', 0),
    ('seeks', 0),
    ('playback_ms', 0),
    ('output_mode', 'punch_out'),
    ('color_mode', 'default'),
    ('experimental_features', ''),
    ('feed_first_write_delay_ms', 0),
    ('feed_samples_per_write', 0),
    ('feed_write_interval_ms', 0),
    ('max_video_resolution', ''),
    ('abort_phase', 'none'),
    ('abort_delay_ms', 0),
    ('abort_every', 1),
    ('present_timeout_ms', 0),
    ('abandon_retries', 0),
    ('seek_zero_every', 0),
    ('memory_ballast_mb', 0),
    ('cpu_load_threads', 0),
    ('cpu_duty_pct', 75),
    ('switch_videos', ''),
    ('switch_every_ms', 0),
    ('concurrent_mode', 'none'),
    ('holder_video', ''),
    ('holder_recreate_every', 0),
    ('overlap_ms', 0),
    ('min_presented_ratio', 0.0),
    ('start_trigger', 'none'),
    ('trigger_every', 0),
    ('trigger_timeout_ms', _DEFAULT_TRIGGER_TIMEOUT_MS),
)


def _workload_signature(cell: Dict[str, Any]) -> Tuple[Any, ...]:
  """Returns what a cell runs, to tell whether two cells run the same thing."""
  return tuple(cell.get(key, default) for key, default in _WORKLOAD_DEFAULTS)


def headline_values(bundle: Dict[str, Any]) -> Dict[str, Optional[float]]:
  """Returns the value of every headline metric of an analyzed bundle."""
  return {metric.key: metric.getter(bundle) for metric in HEADLINE_METRICS}


def compute_noise_floor(
    cells: Sequence[Dict[str, Any]],
    cell_entries: Sequence[Dict[str, Any]],
) -> List[Dict[str, Any]]:
  """Computes the spread of each headline metric across `repeat` runs.

  For every `repeat` cell and every headline metric that at least two of its
  complete runs report: min, max, median, and max - min as an absolute value
  and as a percentage of the median.
  """
  specs = {cell['name']: cell for cell in cells}
  results: List[Dict[str, Any]] = []
  for entry in cell_entries:
    if entry.get('repeat') is None or entry['status'] == 'not_triggered':
      continue
    complete_runs = [r for r in entry['runs'] if r['status'] == 'complete']
    per_run = [headline_values(r) for r in complete_runs]
    # Medians of fewer than SMALL_N rows per run move with single rows, so
    # the spread of the _ROW_STATISTIC_METRICS is then not expressed as a
    # percentage.
    min_steady_ok_rows = min((r['steady_ok_count'] for r in complete_runs),
                             default=0)
    small_n = min_steady_ok_rows < SMALL_N
    # Slow and failed rows are rare events: pooled over the runs, with an
    # interval, rather than as a spread of per-run counts.
    rates = []
    for kind in _RATE_KINDS:
      per_run_counts = [_rate_counts(r, kind) for r in complete_runs]
      pooled = _proportion(
          sum(count for count, _ in per_run_counts),
          sum(total for _, total in per_run_counts))
      pooled['kind'] = kind
      pooled['per_run'] = [count for count, _ in per_run_counts]
      rates.append(pooled)
    metrics: List[Dict[str, Any]] = []
    for metric in HEADLINE_METRICS:
      vals = [v[metric.key] for v in per_run if v[metric.key] is not None]
      if len(vals) < 2:
        continue
      median = statistics.median(vals)
      spread = max(vals) - min(vals)
      metrics.append({
          'key':
              metric.key,
          'n':
              len(vals),
          'values':
              vals,
          'min':
              min(vals),
          'max':
              max(vals),
          'median':
              round(median, 6),
          'range':
              round(spread, 6),
          'range_pct_of_median': (
              round(100.0 * spread / abs(median), 2) if
              (median != 0 and metric.key not in _NO_PERCENT_METRICS and
               not (small_n and metric.key in _ROW_STATISTIC_METRICS)) else None
          ),
      })
    results.append({
        'cell': entry['name'],
        'repeat': entry['repeat'],
        'complete_run_count': len(complete_runs),
        'workload_signature': list(_workload_signature(specs[entry['name']])),
        'min_steady_ok_rows': min_steady_ok_rows,
        'small_n': small_n,
        'metrics': metrics,
        'rates': rates,
    })
  return results


def annotate_pairs_with_noise(
    cells: Sequence[Dict[str, Any]],
    pairs: Sequence[Dict[str, Any]],
    noise_floor: Sequence[Dict[str, Any]],
) -> None:
  """Adds to each pair delta the spread of a `repeat` cell of the same workload.

  A `repeat` cell applies to a pair when it runs exactly what the pair's OFF
  cell runs. `exceeds_noise` is then whether |ON - OFF| is larger than the
  max - min spread of that cell's runs.
  """
  specs = {cell['name']: cell for cell in cells}
  for pair in pairs:
    signature = list(_workload_signature(specs[pair['off_cell']]))
    noise = next(
        (n for n in noise_floor if n['workload_signature'] == signature), None)
    pair['noise_cell'] = noise['cell'] if noise else None
    noise_by_key = {m['key']: m for m in noise['metrics']} if noise else {}
    for row in pair['headline']:
      noise_metric = noise_by_key.get(row['key'])
      row['noise_range'] = noise_metric['range'] if noise_metric else None
      row['exceeds_noise'] = (
          abs(row['delta']) > noise_metric['range'] if
          (noise_metric and row['delta'] is not None) else None)


def evaluate_bundle_findings(
    bundle: Dict[str, Any],
    *,
    stall_ms: float,
    pss_growth_mb: float,
    drift_ms: float,
    drift_pct: float,
) -> Dict[str, Any]:
  """Evaluates per-bundle threshold findings (failure, stall, drift, PSS)."""
  if bundle.get('status') == 'missing':
    return {
        'failure': None,
        'stall': None,
        'drift': None,
        'pss_growth': None,
        'device_not_awake': None,
        'lmk_killed': None,
        'flagged': False,
        'summary': 'missing',
    }

  flags: List[str] = []

  failed_cnt = int(bundle['failed_count'])
  row_cnt = int(bundle['row_count'])
  has_failure = failed_cnt > 0
  if has_failure:
    flags.append(f'failure({failed_cnt}/{row_cnt})')

  stall_cnt = int(bundle['stall_count'])
  has_stall = stall_cnt > 0
  if has_stall:
    flags.append(f'stall({stall_cnt} rows >= {stall_ms:g}ms)')

  drift_ctp = bundle['drift']['create_to_presenting_ms']
  drift_delta = drift_ctp['delta_ms']
  drift_delta_pct = drift_ctp['delta_pct']
  if drift_delta is None or drift_delta_pct is None:
    drift_flagged: Optional[bool] = None
  else:
    drift_flagged = (drift_delta > drift_ms) and (drift_delta_pct > drift_pct)
    if drift_flagged:
      flags.append(f'drift({drift_delta:+.2f}ms / {drift_delta_pct:+.2f}% > '
                   f'+{drift_ms:g}ms & +{drift_pct:g}%)')

  pss_delta_mb = bundle['package_pss']['delta_mb']
  if pss_delta_mb is None:
    pss_flagged: Optional[bool] = None
  else:
    pss_flagged = pss_delta_mb > pss_growth_mb
    if pss_flagged:
      flags.append(f'pss_growth({pss_delta_mb:+.2f}MB > +{pss_growth_mb:g}MB)')

  # The run script saw the device asleep or showing its screensaver; the test
  # then has no video surface and its failures are not player failures.
  wakefulness = bundle.get('wakefulness')
  if wakefulness is None or 'device_not_awake' not in wakefulness:
    not_awake: Optional[bool] = None
  else:
    not_awake = bool(wakefulness['device_not_awake'])
    if not_awake:
      at_end = wakefulness.get('at_end')
      seen = len(wakefulness.get('not_awake_during_run') or [])
      flags.append(f'device_not_awake(at_end={at_end}, seen {seen}x during '
                   'the run: failures are suspect)')

  exit_info = bundle.get('process_exit_info')
  if exit_info is None or 'lmk_killed' not in exit_info:
    lmk_flagged: Optional[bool] = None
  else:
    lmk_flagged = bool(exit_info['lmk_killed'])
    if lmk_flagged:
      flags.append('lmk_killed(process killed for low memory; not a codec '
                   'error)')

  return {
      'failure': has_failure,
      'stall': has_stall,
      'drift': drift_flagged,
      'pss_growth': pss_flagged,
      'device_not_awake': not_awake,
      'lmk_killed': lmk_flagged,
      'flagged': bool(flags),
      'summary': ', '.join(flags) if flags else 'none',
  }


def compute_pair_comparisons(
    cells: Sequence[Dict[str, Any]],
    analyzed_single_cells: Dict[str, Dict[str, Any]],
) -> List[Dict[str, Any]]:
  """Computes ON minus OFF steady metrics when pairs are declared."""
  pair_order: List[str] = []
  pair_arms: Dict[str, Dict[str, str]] = {}
  for cell in cells:
    pair_name = cell.get('pair')
    arm_name = cell.get('arm')
    if pair_name and arm_name:
      if pair_name not in pair_arms:
        pair_order.append(pair_name)
        pair_arms[pair_name] = {}
      pair_arms[pair_name][arm_name] = cell['name']

  def _diff_pair(
      on_val: Optional[float],
      off_val: Optional[float],
      comparable: bool,
  ) -> Tuple[Optional[float], Optional[float]]:
    if on_val is None or off_val is None or not comparable:
      return None, None
    delta = round(on_val - off_val, 3)
    pct = round(100.0 * delta / abs(off_val), 2) if off_val != 0 else None
    return delta, pct

  results: List[Dict[str, Any]] = []
  for pair_name in pair_order:
    off_name = pair_arms[pair_name]['off']
    on_name = pair_arms[pair_name]['on']
    b_off = analyzed_single_cells.get(off_name)
    b_on = analyzed_single_cells.get(on_name)
    if b_off is None or b_on is None:
      continue

    # Deltas against an arm that did not run to completion, or ran on a
    # device that was not awake, would compare different things.
    comparable = (
        b_off['status'] == 'complete' and b_on['status'] == 'complete')

    off_ctp = b_off['steady_metrics']['create_to_presenting_ms']
    on_ctp = b_on['steady_metrics']['create_to_presenting_ms']
    off_dst = b_off['steady_metrics']['destroy_ms']
    on_dst = b_on['steady_metrics']['destroy_ms']
    off_cr = b_off['steady_metrics']['create_ms']
    on_cr = b_on['steady_metrics']['create_ms']
    off_sk = b_off['steady_metrics'].get('seek_median_ms') or {}
    on_sk = b_on['steady_metrics'].get('seek_median_ms') or {}

    d_ctp_med, pct_ctp_med = _diff_pair(on_ctp['median'], off_ctp['median'],
                                        comparable)
    d_ctp_p95, pct_ctp_p95 = _diff_pair(on_ctp['p95'], off_ctp['p95'],
                                        comparable)
    d_dst_med, pct_dst_med = _diff_pair(on_dst['median'], off_dst['median'],
                                        comparable)
    d_dst_p95, pct_dst_p95 = _diff_pair(on_dst['p95'], off_dst['p95'],
                                        comparable)
    d_cr_med, pct_cr_med = _diff_pair(on_cr['median'], off_cr['median'],
                                      comparable)
    d_sk_med, pct_sk_med = _diff_pair(
        on_sk.get('median'), off_sk.get('median'), comparable)

    off_headline = headline_values(b_off)
    on_headline = headline_values(b_on)
    headline_rows: List[Dict[str, Any]] = []
    for metric in HEADLINE_METRICS:
      off_val = off_headline[metric.key]
      on_val = on_headline[metric.key]
      if off_val is None and on_val is None:
        continue
      if off_val is None or on_val is None or not comparable:
        h_delta, h_pct = None, None
      else:
        h_delta = round(on_val - off_val, 6)
        h_pct = (
            round(100.0 * h_delta / abs(off_val), 2) if
            (off_val != 0 and metric.key not in _NO_PERCENT_METRICS) else None)
      headline_rows.append({
          'key': metric.key,
          'off': off_val,
          'on': on_val,
          'delta': h_delta,
          'delta_pct': h_pct,
      })

    # Rates of slow and failed rows, the usual question of an A/B run: counts
    # with Wilson 95% intervals, and Fisher's exact test of ON against OFF.
    rates: List[Dict[str, Any]] = []
    if comparable:
      for kind in _RATE_KINDS:
        off_count, off_total = _rate_counts(b_off, kind)
        on_count, on_total = _rate_counts(b_on, kind)
        rates.append({
            'kind':
                kind,
            'off':
                _proportion(off_count, off_total),
            'on':
                _proportion(on_count, on_total),
            'fisher_p':
                fisher_exact_p(off_count, off_total, on_count, on_total),
        })
    # Counts of the tagged product log lines, side by side.
    tagged_rows: List[Dict[str, Any]] = []
    for tagged in TAGGED_LINES:
      off_tags = (b_off['log_events']['tagged'].get(tagged.key) or
                  {}).get('tags', {})
      on_tags = (b_on['log_events']['tagged'].get(tagged.key) or
                 {}).get('tags', {})
      for tag in sorted(set(off_tags) | set(on_tags)):
        tagged_rows.append({
            'line': tagged.key,
            'tag': tag,
            'off': off_tags.get(tag, {}).get('count', 0),
            'on': on_tags.get(tag, {}).get('count', 0),
        })

    off_ok_cnt = b_off['ok_count']
    off_row_cnt = b_off['row_count']
    off_fail_cnt = b_off['failed_count']
    on_ok_cnt = b_on['ok_count']
    on_row_cnt = b_on['row_count']
    on_fail_cnt = b_on['failed_count']

    results.append({
        'pair': pair_name,
        'off_cell': off_name,
        'on_cell': on_name,
        'comparable': comparable,
        'off_status': b_off['status'],
        'on_status': b_on['status'],
        'off_ok': f'{off_ok_cnt}/{off_row_cnt}',
        'on_ok': f'{on_ok_cnt}/{on_row_cnt}',
        'off_ok_count': off_ok_cnt,
        'on_ok_count': on_ok_cnt,
        'off_failed_count': off_fail_cnt,
        'on_failed_count': on_fail_cnt,
        'create_ms_median_delta_ms': d_cr_med,
        'create_ms_median_delta_pct': pct_cr_med,
        'ctp_median_off_ms': off_ctp['median'],
        'ctp_median_on_ms': on_ctp['median'],
        'ctp_median_delta_ms': d_ctp_med,
        'ctp_median_delta_pct': pct_ctp_med,
        'ctp_p95_off_ms': off_ctp['p95'],
        'ctp_p95_on_ms': on_ctp['p95'],
        'ctp_p95_delta_ms': d_ctp_p95,
        'ctp_p95_delta_pct': pct_ctp_p95,
        'seek_median_off_ms': off_sk.get('median'),
        'seek_median_on_ms': on_sk.get('median'),
        'seek_median_delta_ms': d_sk_med,
        'seek_median_delta_pct': pct_sk_med,
        'destroy_median_off_ms': off_dst['median'],
        'destroy_median_on_ms': on_dst['median'],
        'destroy_median_delta_ms': d_dst_med,
        'destroy_median_delta_pct': pct_dst_med,
        'destroy_p95_off_ms': off_dst['p95'],
        'destroy_p95_on_ms': on_dst['p95'],
        'destroy_p95_delta_ms': d_dst_p95,
        'destroy_p95_delta_pct': pct_dst_p95,
        'headline': headline_rows,
        'rates': rates,
        'tagged': tagged_rows,
    })

  return results


def _fmt(
    val: Optional[float],
    digits: int = 2,
    signed: bool = False,
) -> str:
  if val is None or (isinstance(val, float) and math.isnan(val)):
    return 'N/A'
  if signed:
    return f'{val:+.{digits}f}'
  return f'{val:.{digits}f}'


def _fmt_small_n(metric: Dict[str, Any], digits: int) -> Optional[str]:
  """Returns the values themselves if `metric` has fewer than SMALL_N."""
  if metric.get('values') is None:
    return None
  listed = ', '.join(_fmt(value, digits) for value in metric['values'])
  return f"n={metric['n']}: {listed}"


def _fmt_quad(metric: Dict[str, Any]) -> str:
  if not metric or metric.get('n', 0) == 0:
    return 'N/A'
  small = _fmt_small_n(metric, 2)
  if small is not None:
    return small
  med = _fmt(metric['median'])
  p95 = _fmt(metric['p95'])
  p99 = _fmt(metric['p99'])
  max_v = _fmt(metric['max'])
  return f"{med} / {p95} / {p99} / {max_v} (n={metric['n']})"


def _fmt_proportion(proportion: Dict[str, Any]) -> str:
  """Formats a count as `k/n (rate%, 95% interval)`."""
  if not proportion['total']:
    return 'N/A'
  return (f"{proportion['count']}/{proportion['total']} "
          f"({_fmt(100.0 * proportion['rate'], 1)}%, "
          f"{_fmt(100.0 * proportion['wilson_low'], 1)}"
          f"-{_fmt(100.0 * proportion['wilson_high'], 1)}%)")


def _fmt_iterations(iterations: Sequence[int], limit: int = 12) -> str:
  if not iterations:
    return ''
  shown = ', '.join(str(i) for i in iterations[:limit])
  more = f', +{len(iterations) - limit} more' if len(iterations) > limit else ''
  return f' (rows {shown}{more})'


_RATE_LABELS = {
    'create': 'Slow create (`create_to_presenting_ms`), steady `ok` rows',
    'seek': 'Slow seek (`seek_max_ms`), steady `ok` rows',
    'destroy': 'Slow destroy (`destroy_ms`), steady `ok` rows',
    'any': 'Slow in any of the three, steady `ok` rows',
    'failed': 'Failed rows, all rows',
}


def _fmt_delta_cell(
    delta_ms: Optional[float],
    delta_pct: Optional[float],
) -> str:
  if delta_ms is None:
    return 'N/A'
  pct_part = (f' ({_fmt(delta_pct, 2, signed=True)}%)'
              if delta_pct is not None else '')
  return f'{_fmt(delta_ms, 2, signed=True)} ms{pct_part}'


def _fmt_headline(metric: HeadlineMetric, val: Optional[float]) -> str:
  if val is None:
    return 'N/A'
  unit = f' {metric.unit}' if metric.unit else ''
  return f'{_fmt(val, metric.digits)}{unit}'


def _fmt_int(val: Optional[float]) -> str:
  return 'N/A' if val is None else str(int(val))


def _render_resource_tables(flat_bundles: Sequence[Dict[str, Any]],
                            lines: List[str]) -> None:
  """Appends the resource, out-of-process and log-count tables."""
  lines.append('')
  lines.append('### Resource Metrics (test process)')
  lines.append('')
  if not any(b['resource_metrics']['rss_end_kb'] is not None or
             b['resource_metrics']['startup_cpu_load']['n'] > 0 or
             b['resource_metrics']['playback_row_count'] > 0
             for b in flat_bundles):
    lines.append('No bundle has the CPU, memory and playback columns in its '
                 '`results.csv` (collected before they were added).')
  else:
    lines.append(
        '> CPU load is CPU time of the test process divided by wall time, in '
        'cores, as `median / p95 / max` over `ok` rows (startup: rows '
        '`1..N-1`; playback: all rows). Dropped frames are '
        '`playback_dropped_video_frames / playback_total_video_frames` '
        'summed over `ok` rows.')
    lines.append('')
    lines.append('| Cell / Bundle | Startup CPU load | Playback CPU load |'
                 ' Playback wall (s) / loops | Media / wall time (median) |'
                 ' Dropped / total frames (%) |'
                 ' RSS first --> last row (growth) kB | RSS peak kB |')
    lines.append('| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |')
    for b in flat_bundles:
      res = b['resource_metrics']

      def _load(metric: Dict[str, Any]) -> str:
        if not metric.get('n'):
          return 'N/A'
        small = _fmt_small_n(metric, 3)
        if small is not None:
          return small
        return (f"{_fmt(metric['median'], 3)} / {_fmt(metric['p95'], 3)} / "
                f"{_fmt(metric['max'], 3)} (n={metric['n']})")

      if res['playback_row_count']:
        wall_str = (f"{_fmt(res['playback_wall_ms_total'] / 1000.0, 1)} / "
                    f"{_fmt_int(res['playback_loops_total'])}")
        rate_str = _fmt(res['playback_media_rate']['median'], 3)
      else:
        wall_str = 'N/A'
        rate_str = 'N/A'
      if res['video_frames_total']:
        basis = (' of frames written'
                 if res['video_frames_basis'] == 'written' else '')
        drop_str = (f"{res['dropped_video_frames_total']} / "
                    f"{res['video_frames_total']} "
                    f"({_fmt(res['dropped_frame_rate_pct'], 3)}%{basis})")
      else:
        drop_str = 'N/A'
      if res['rss_end_kb'] is not None:
        growth = res['rss_growth_kb']
        growth_str = (f' ({_fmt(growth, 0, signed=True)})'
                      if growth is not None else '')
        rss_str = f"{res['rss_first_kb']} --> {res['rss_end_kb']}{growth_str}"
      else:
        rss_str = 'N/A'
      lines.append(f"| `{b['name']}` | {_load(res['startup_cpu_load'])} |"
                   f" {_load(res['playback_cpu_load'])} | {wall_str} |"
                   f" {rate_str} | {drop_str} | {rss_str} |"
                   f" {_fmt_int(res['rss_peak_kb'])} |")

  if any(
      b['resource_metrics'].get('playback_video_output_ratio') is not None or
      b['resource_metrics'].get('playback_video_presented_ratio') is not None or
      (b['resource_metrics'].get('playback_video_stalled_rows') or 0) > 0 or
      (b['resource_metrics'].get('playback_video_first_frame_only_rows') or 0
      ) > 0 for b in flat_bundles):
    has_output_side = any(
        b['resource_metrics'].get('playback_video_output_ratio') is not None
        for b in flat_bundles)
    lines.append('')
    if has_output_side:
      lines.append('#### Video Playback Progress (output & presented / due)')
      lines.append('')
      lines.append(
          '> Output frames come from `dumpsys media.metrics` '
          '(`frames-rendered` on API 31+ punch-out, or '
          '`latency.n + latency.unknown` minus `SbPlayerInfo` drops on older '
          'APIs / `decode_to_texture`); input-side `Presented / due` comes '
          'from `SbPlayerDeallocateSampleFunc` across preroll + active '
          'playback. Covers all playback rows including '
          '`playback_video_stalled`.')
      lines.append('')
      lines.append('| Cell / Bundle | Output / due frames (`source`) |'
                   ' Output ratio (`min / p05 / p10 / med / p95 / max`) |'
                   ' Input presented / due |'
                   ' Input ratio (`min / p05 / p10 / med / p95 / max`) |'
                   ' First-frame-only rows | Video-stalled rows |'
                   ' Consumed (`preroll / total`) / written |')
      lines.append('| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |')
    else:
      lines.append('#### Video Playback Progress (presented / due)')
      lines.append('')
      lines.append(
          '> Estimated from video samples consumed across preroll and active '
          'playback (`SbPlayerDeallocateSampleFunc`, bounded per pass at due '
          'frames) minus `SbPlayerInfo` dropped video frames, across all '
          'playback rows including `playback_video_stalled`.')
      lines.append('')
      lines.append('| Cell / Bundle | Presented / due frames |'
                   ' Ratio (`min / p05 / p10 / med / p95 / max`) |'
                   ' First-frame-only rows | Video-stalled rows |'
                   ' Consumed (`preroll / total`) / written |')
      lines.append('| :--- | ---: | ---: | ---: | ---: | ---: |')

    def _fmt_ratio_stats(stats: Optional[Dict[str, Any]]) -> str:
      if not stats or not stats.get('n'):
        return 'N/A'
      return (f"{_fmt(stats['min'], 3)} / "
              f"{_fmt(stats.get('p05'), 3)} / "
              f"{_fmt(stats.get('p10'), 3)} / "
              f"{_fmt(stats['median'], 3)} / "
              f"{_fmt(stats['p95'], 3)} / "
              f"{_fmt(stats['max'], 3)} "
              f"(n={stats['n']})")

    for b in flat_bundles:
      res = b['resource_metrics']
      ratio_str = _fmt_ratio_stats(res.get('playback_video_presented_ratio'))
      due_total = res.get('playback_video_frames_due_total')
      pres_total = res.get('playback_video_frames_presented_total')
      if due_total is not None and pres_total is not None:
        frames_str = f'{pres_total} / {due_total}'
      else:
        frames_str = 'N/A'
      ffo_str = _fmt_int(res.get('playback_video_first_frame_only_rows'))
      stalled_str = str(res.get('playback_video_stalled_rows') or 0)
      raw_w = res.get('playback_video_samples_written_total')
      raw_c = res.get('playback_video_samples_consumed_total')
      raw_pre = res.get('playback_video_samples_consumed_preroll_total')
      if raw_w is not None and raw_c is not None and raw_pre is not None:
        raw_str = f'{raw_pre} / {raw_c} / {raw_w}'
      else:
        raw_str = 'N/A'
      if has_output_side:
        out_total = res.get('playback_video_output_frames_total')
        out_due = res.get('playback_video_output_due_total')
        src_counts = res.get('playback_video_output_source_counts') or {}
        if out_total is not None and out_due is not None:
          src_tag = ','.join(f'{k}={v}' for k, v in sorted(src_counts.items())
                             if k != 'input_consumed_fallback')
          out_frames_str = (f'{out_total} / {out_due} ({src_tag})'
                            if src_tag else f'{out_total} / {out_due}')
        else:
          out_frames_str = 'N/A'
        out_ratio_str = _fmt_ratio_stats(res.get('playback_video_output_ratio'))
        lines.append(
            f"| `{b['name']}` | {out_frames_str} | {out_ratio_str} |"
            f" {frames_str} | {ratio_str} | {ffo_str} | {stalled_str} |"
            f" {raw_str} |")
      else:
        lines.append(
            f"| `{b['name']}` | {frames_str} | {ratio_str} | {ffo_str} |"
            f" {stalled_str} | {raw_str} |")

  lines.append('')
  lines.append('### Out-of-Process Samples')
  lines.append('')
  if not any(
      b['out_of_process']['window_sample_count'] >= 2 for b in flat_bundles):
    reasons = sorted(
        {str(b['out_of_process']['unavailable_reason']) for b in flat_bundles})
    lines.append('No bundle has usable out-of-process samples: ' +
                 '; '.join(reasons) + '.')
  else:
    lines.append(
        '> From `proc_samples.csv` and `sys_samples.csv`, over the samples '
        'taken while the test ran. Codec CPU load is the CPU time of the '
        'codec service processes divided by wall time, in cores.')
    lines.append('')
    lines.append('| Cell / Bundle | Samples / their span (s) of test duration'
                 ' (s); the span may exceed it by the 2 s of window slack |'
                 ' Codec CPU load |'
                 ' Codec processes (`name`: load) | Codec RSS max kB |'
                 ' System CPU busy % |'
                 ' `MemAvailable` first --> last (min) kB | Unavailable |')
    lines.append('| :--- | ---: | ---: | :--- | ---: | ---: | ---: | :--- |')
    for b in flat_bundles:
      oop = b['out_of_process']
      codec_desc = ', '.join(f"`{p['name']}`: {_fmt(p['cpu_load'], 3)}"
                             for p in oop['processes']
                             if p['role'] == 'codec') or 'N/A'
      if oop['mem_available_first_kb'] is not None:
        mem_str = (f"{oop['mem_available_first_kb']} --> "
                   f"{oop['mem_available_last_kb']} "
                   f"({oop['mem_available_min_kb']})")
      else:
        mem_str = 'N/A'
      span_str = (f"{oop['window_sample_count']} / {_fmt(oop['window_sec'], 1)}"
                  f" of {_fmt(oop['test_duration_sec'], 1)}"
                  if oop['window_sec'] is not None else str(
                      oop['window_sample_count']))
      lines.append(f"| `{b['name']}` | {span_str} |"
                   f" {_fmt(oop['codec_cpu_load'], 3)} | {codec_desc} |"
                   f" {_fmt_int(oop['codec_rss_max_kb'])} |"
                   f" {_fmt(oop['system_cpu_busy_pct'], 2)} | {mem_str} |"
                   f" {oop['unavailable_reason'] or ''} |")

  steady_bundles = [
      b for b in flat_bundles
      if (b.get('steady_only') or {}).get('steady_ok_count', 0) > 0
  ]
  if steady_bundles:
    lines.append('')
    lines.append('### Steady-Only Summary (`iteration >= 1`, `status == "ok"`)')
    lines.append('')
    lines.append(
        '> Excludes cold `iteration == 0` and non-`ok` rows from every '
        'test-process latency, CPU load, and RSS column. `p90` shows '
        '`nearest / interp`. Active-span codec cores report '
        '`bracket / test_wall (cpu_delta_ms)` from `proc_samples.csv` over '
        '`first_start_epoch_ms --> last_end_epoch_ms`.')
    lines.append('')
    lines.append('| Cell / Bundle | Steady `ok` |'
                 ' `ctp_ms` `med (p90_near / p90_int)` |'
                 ' `destroy_ms` `med (p90_near / p90_int)` |'
                 ' Startup CPU med | Seek CPU med | Playback CPU med |'
                 ' Steady RSS med kB | Steady RSS peak `med / max` kB |'
                 ' `media.swcodec` cores (`bracket / wall`, ms) |'
                 ' `media.codec` cores (`bracket / wall`, ms) |')
    lines.append('| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |'
                 ' ---: | ---: | ---: |')
    for b in steady_bundles:
      st = b['steady_only']
      ctp = st['create_to_presenting_ms']
      dst = st['destroy_ms']
      ctp_s = (f"{_fmt(ctp['median'])} ({_fmt(ctp['p90_nearest'])} / "
               f"{_fmt(ctp['p90_interp'])})" if ctp['n'] else 'N/A')
      dst_s = (f"{_fmt(dst['median'])} ({_fmt(dst['p90_nearest'])} / "
               f"{_fmt(dst['p90_interp'])})" if dst['n'] else 'N/A')
      rss_med_s = _fmt(st['rss_kb']['median'], 0)
      if st['rss_peak_kb']['n']:
        peak_s = (f"{_fmt(st['rss_peak_median_kb'], 0)} / "
                  f"{_fmt_int(st['rss_peak_max_kb'])}")
      else:
        peak_s = 'N/A'

      def _daemon_str(d: Dict[str, Any]) -> str:
        if d.get('cpu_delta_ms') is None:
          return 'N/A'
        return (f"{_fmt(d['cores_bracket'], 3)} / "
                f"{_fmt(d['cores_test_wall'], 3)} "
                f"({_fmt(d['cpu_delta_ms'], 0)} ms)")

      lines.append(
          f"| `{b['name']}` | {st['steady_ok_count']} | {ctp_s} | {dst_s} |"
          f" {_fmt(st['startup_cpu_load']['median'], 3)} |"
          f" {_fmt(st['seek_cpu_load']['median'], 3)} |"
          f" {_fmt(st['playback_cpu_load']['median'], 3)} |"
          f" {rss_med_s} | {peak_s} |"
          f" {_daemon_str(st['media_swcodec'])} |"
          f" {_daemon_str(st['media_codec'])} |")

  lines.append('')
  lines.append('### Log-Derived Counts (`logcat.txt`)')
  lines.append('')
  lines.append(
      '> Counted per pattern of `LOG_PATTERNS`; counts marked as test-process '
      'only use the lines of the test process when its pid is known '
      '(`pid filter`). `Iteration lines missing` is the number of CSV rows '
      'without their `Endurance iteration` log line: above 0, lines were '
      'dropped and every count is a lower bound.')
  lines.append('')
  count_keys = [
      p.key
      for p in LOG_PATTERNS
      if p.key not in ('endurance_iteration', 'logd_chatty')
  ]
  header = ' | '.join(f'`{key}`' for key in count_keys)
  lines.append(f'| Cell / Bundle | {header} | `chatty` lines (dropped) |'
               ' Iteration lines missing | pid filter |')
  lines.append('| :--- |' + ' ---: |' * (len(count_keys) + 2) + ' :--- |')
  for b in flat_bundles:
    events = b['log_events']
    if not events['available']:
      lines.append(f"| `{b['name']}` |" + ' N/A |' * (len(count_keys) + 3))
      continue
    dropped = events['dropped_lines']
    counts_str = ' | '.join(str(events['counts'][key]) for key in count_keys)
    lines.append(f"| `{b['name']}` | {counts_str} |"
                 f" {dropped['chatty_lines']}"
                 f" ({dropped['chatty_dropped_line_total']}) |"
                 f" {dropped['iteration_lines_missing']} |"
                 f" {events['pid_filter']} |")
  lines.append('')
  for pattern in LOG_PATTERNS:
    scope = 'test process' if pattern.test_process_only else 'any process'
    lines.append(f'- `{pattern.key}` ({scope}): {pattern.label}')

  log_bundles = [b for b in flat_bundles if b['log_events']['available']]
  if log_bundles:
    lines.append('')
    lines.append('### Codec Teardown and Reclaim Timing')
    lines.append('')
    lines.append(
        '> Episodes are `codec_release_timeout` lines at most '
        f'{_EPISODE_GAP_SEC:g} s apart (an event logs up to two). A reclaim '
        'is timed from its `MediaCodec::reclaim(` line in the test process to '
        'the next log line of the same thread; most return at once.')
    lines.append('')
    thresholds = ' / '.join(
        f'>= {threshold} ms' for threshold in _BLOCKING_RECLAIM_THRESHOLDS_MS)
    lines.append('| Cell / Bundle | Forced teardown lines / episodes |'
                 f' Reclaims timed (unfinished) | Reclaims {thresholds} |'
                 ' Reclaim median / max ms |'
                 f' Rows with a reclaim >= {_BLOCKING_RECLAIM_THRESHOLDS_MS[1]}'
                 ' ms |')
    lines.append('| :--- | ---: | ---: | ---: | ---: | :--- |')
    for b in log_bundles:
      events = b['log_events']
      reclaim = events['blocking_reclaims']
      counts_str = ' / '.join(
          str(reclaim[f'ge_{threshold}_ms'])
          for threshold in _BLOCKING_RECLAIM_THRESHOLDS_MS)
      slow_rows = reclaim[
          f'iterations_ge_{_BLOCKING_RECLAIM_THRESHOLDS_MS[1]}_ms']
      lines.append(
          f"| `{b['name']}` | {events['counts']['codec_release_timeout']} /"
          f" {events['episodes']['codec_release_timeout']} |"
          f" {reclaim['measured']} ({reclaim['unfinished']}) | {counts_str} |"
          f" {_fmt(reclaim['median_ms'], 1)} / {_fmt(reclaim['max_ms'], 1)} |"
          f" {_fmt_iterations(slow_rows).strip() or 'none'} |")

  tagged_bundles = [
      b for b in log_bundles
      if any(t['total'] for t in b['log_events']['tagged'].values())
  ]
  if tagged_bundles:
    lines.append('')
    lines.append('### Tagged Log Lines')
    lines.append('')
    lines.append('> Lines of the test process matching the `TAGGED_LINES` '
                 'table, counted per tag, with the breakdown and the '
                 '`median / p95 / max` of the numbers they carry.')
    lines.append('')
    lines.append('| Cell / Bundle | Line | Tag | Count | Breakdown | Numbers |')
    lines.append('| :--- | :--- | :--- | ---: | :--- | :--- |')
    for b in tagged_bundles:
      for tagged in TAGGED_LINES:
        summary = b['log_events']['tagged'][tagged.key]
        numbers = '; '.join(
            f"`{field}` {_fmt(stats['median'], 1)} / {_fmt(stats['p95'], 1)}"
            f" / {_fmt(stats['max'], 1)} (n={stats['n']})"
            for field, stats in summary['numeric'].items()
            if stats['n'])
        for index, (tag, entry) in enumerate(summary['tags'].items()):
          breakdown = ', '.join(f'{value}={count}' for value, count in sorted((
              entry.get(f'by_{tagged.breakdown_field}') or {}).items()))
          lines.append(f"| `{b['name']}` | `{tagged.key}` | `{tag}` |"
                       f" {entry['count']} | {breakdown} |"
                       f" {numbers if index == 0 else ''} |")

  phase_bundles = [
      b for b in flat_bundles
      if b['log_events']['codec_creations_by_phase']['available']
  ]
  if phase_bundles:
    lines.append('')
    lines.append('### Codec Creations by Phase')
    lines.append('')
    lines.append(
        '> Creation lines whose log time falls inside the playback phase of a '
        'CSV row, and the rest. A player that recreates its decoders on a '
        'seek creates one set per restart of the clip, so `per loop` near 1 '
        'means that looped playback on this device and configuration also '
        'measures codec creation.')
    lines.append('')
    lines.append('| Cell / Bundle | Rows with playback / loops | Pattern |'
                 ' Outside playback (per row) | In playback (per loop) |')
    lines.append('| :--- | ---: | :--- | ---: | ---: |')
    for b in phase_bundles:
      phases = b['log_events']['codec_creations_by_phase']
      for key in _CREATION_PATTERN_KEYS:
        split = phases['patterns'].get(key)
        if not split or not (split['in_playback'] or split['outside_playback']):
          continue
        per_loop = (f" ({_fmt(split['in_playback_per_loop'], 2)})"
                    if split['in_playback_per_loop'] is not None else '')
        lines.append(f"| `{b['name']}` | {phases['playback_row_count']} /"
                     f" {phases['playback_loops']} | `{key}` |"
                     f" {split['outside_playback']}"
                     f" ({_fmt(split['outside_playback_per_row'], 2)}) |"
                     f" {split['in_playback']}{per_loop} |")


def _fmt_counts(counts: Dict[str, int]) -> str:
  """`value xcount` pairs of a counter, e.g. `882 x99, 192 x1`."""
  return ', '.join(f'{key} x{count}' for key, count in counts.items()) or '-'


def _fmt_xrun_triple(
    stats: Optional[Dict[str, Any]],
    with_xruns: Optional[int] = None,
    closed: Optional[int] = None,
) -> str:
  if stats is None:
    return 'unreadable'
  base = (f"{_fmt(stats['median'], 1)} / {_fmt_int(stats['max'])} / "
          f"{_fmt_int(stats['sum'])}")
  if with_xruns is not None and closed is not None:
    return f'{base} ({with_xruns}/{closed})'
  if with_xruns is not None:
    return f'{base} ({with_xruns})'
  return base


def _fmt_comparable_xruns(facts: Optional[Dict[str, Any]]) -> str:
  if not facts:
    return '-'
  comp = _comparable_xruns_of_facts(facts)
  sink = comp.get('sink')
  if sink in (None, 'none_logged'):
    return '-'
  if sink == 'both':
    return 'mixed sinks'
  if not comp.get('logged'):
    return 'not logged'
  return _fmt_xrun_triple(
      comp.get('xruns_per_stream'),
      comp.get('streams_with_xruns'),
      comp.get('streams_closed'),
  )


def _fmt_audiotrack_xruns(audiotrack: Dict[str, Any]) -> str:
  if (not audiotrack.get('player_sinks_created') and
      not audiotrack.get('streams_closed')):
    return '-'
  if not audiotrack.get('xruns_logged'):
    return 'not logged'
  return _fmt_xrun_triple(
      audiotrack.get('xruns_per_stream'),
      audiotrack.get('streams_with_xruns'),
      audiotrack.get('streams_closed'),
  )


def _fmt_aaudio_split_xruns(
    aaudio: Dict[str, Any],
    kind: str,
    show_streams_gt0: bool = False,
) -> str:
  if not aaudio.get('pull_sinks_created') and not aaudio.get('streams_closed'):
    return '-'
  if not aaudio.get(f'{kind}_xruns_logged'):
    return 'not logged'
  gt0 = aaudio.get(f'streams_with_{kind}_xruns') if show_streams_gt0 else None
  closed = aaudio.get('streams_closed') if gt0 is not None else None
  return _fmt_xrun_triple(aaudio.get(f'{kind}_xruns_per_stream'), gt0, closed)


def _fmt_aaudio_counter(aaudio: Dict[str, Any], key: str) -> str:
  if not aaudio.get('pull_sinks_created'):
    return '-'
  counts = aaudio.get(key) or {}
  if not counts:
    return 'not logged'
  return _fmt_counts(counts)


def _fmt_deferred_starts(aaudio: Dict[str, Any]) -> str:
  if not aaudio.get('pull_sinks_created'):
    return '-'
  deferred = aaudio.get('deferred_starts')
  if deferred is None:
    return 'not logged'
  created = aaudio.get('pull_sinks_created', 0)
  d_ms = aaudio.get('deferred_start_ms')
  if d_ms:
    return f"{deferred} / {created} ({_fmt(d_ms['median'], 1)} ms)"
  return f'{deferred} / {created}'


def _fmt_aaudio_stat_ms(aaudio: Dict[str, Any], key: str) -> str:
  if not aaudio.get('pull_sinks_created') and not aaudio.get('streams_closed'):
    return '-'
  stats = aaudio.get(key)
  if not stats:
    return 'not logged'
  return f"{_fmt(stats['median'], 1)} ms"


def _fmt_aaudio_open_close_ms(aaudio: Dict[str, Any]) -> str:
  if not aaudio.get('pull_sinks_created') and not aaudio.get('streams_closed'):
    return '-'
  open_stats = aaudio.get('open_ms')
  close_stats = aaudio.get('close_ms')
  if not open_stats and not close_stats:
    return 'not logged'
  open_s = _fmt(open_stats['median'], 1) if open_stats else 'not logged'
  close_s = _fmt(close_stats['median'], 1) if close_stats else 'not logged'
  return f'{open_s} / {close_s} ms'


def _render_capture_tables(flat_bundles: Sequence[Dict[str, Any]],
                           lines: List[str]) -> None:
  """Appends the clock rate, audio sink, and logcat and device state tables."""
  rate_bundles = [
      b for b in flat_bundles
      if b['resource_metrics'].get('playback_steady_spans_total') is not None
  ]
  if rate_bundles:
    lines.append('')
    lines.append('### Playback Clock Rate (steady spans)')
    lines.append('')
    lines.append(
        '> Media time over wall time within spans of uninterrupted playback '
        '(no restart, sink start or end of media) over `ok` rows: 1.000 is a '
        'clock at the right rate. `fit` rows give the slope of a line through '
        'all reads of the spans, `ends` rows only the quotient of the span '
        'ends. A stall in mid-playback lowers the rate like a slow clock '
        'does: a slow clock lowers every row and leaves the reads on the '
        'line, a stall lowers single rows (see `min .. max`) and moves the '
        'reads off the line (`Off the line`, the largest distance of a read '
        'from the line of its span, as median / max over the rows). `Media / '
        'wall, whole phase` is the earlier quotient, which includes restarts '
        'and is not a rate.')
    lines.append('')
    lines.append('| Cell / Bundle | Rate, median (rows) | Rate, min .. max |'
                 ' Basis | Off the line (ms) | Span ends pooled | Spans |'
                 ' Span wall time (s) | Rows without a span |'
                 ' Media / wall, whole phase |')
    lines.append('| :--- | ---: | ---: | :--- | ---: | ---: | ---: | ---: |'
                 ' ---: | ---: |')
    for b in rate_bundles:
      res = b['resource_metrics']
      rate = res['playback_steady_rate']
      if rate['n']:
        median_str = f"{_fmt(rate['median'], 4)} ({rate['n']})"
        range_str = f"{_fmt(rate['min'], 4)} .. {_fmt(rate['max'], 4)}"
      else:
        median_str = range_str = 'N/A'
      wall_ms = res['playback_steady_wall_ms_total']
      residual = res['playback_steady_max_residual_ms']
      residual_str = (f"{_fmt(residual['median'], 1)} / "
                      f"{_fmt(residual['max'], 1)}" if residual['n'] else 'N/A')
      lines.append(f"| `{b['name']}` | {median_str} | {range_str} |"
                   f" {res['playback_steady_rate_basis'] or 'N/A'} |"
                   f" {residual_str} |"
                   f" {_fmt(res['playback_steady_rate_overall'], 4)} |"
                   f" {_fmt_int(res['playback_steady_spans_total'])} |"
                   f" {_fmt(wall_ms / 1000.0, 1) if wall_ms else 'N/A'} |"
                   f" {_fmt_int(res['playback_rows_without_steady_span'])} |"
                   f" {_fmt(res['playback_media_rate']['median'], 3)} |")

  early_bundles = [
      b for b in flat_bundles
      if b['resource_metrics'].get('early_drop_row_count')
  ]
  if early_bundles:
    lines.append('')
    lines.append('### First Second of Playback')
    lines.append('')
    lines.append('> `playback_early_dropped_video_frames` over `ok` rows: '
                 'frames the video renderer dropped in the first second of '
                 'the playback phase, which is where a start that presents '
                 'with too few decoded frames pays for it.')
    lines.append('')
    lines.append('| Cell / Bundle | Rows with early drops / rows |'
                 ' Frames dropped in the first second, total |')
    lines.append('| :--- | ---: | ---: |')
    for b in early_bundles:
      res = b['resource_metrics']
      lines.append(f"| `{b['name']}` | {res['rows_with_early_drops']} /"
                   f" {res['early_drop_row_count']} |"
                   f" {res['early_dropped_video_frames_total']} |")

  sink_bundles = [b for b in flat_bundles if b.get('audio_sink')]
  if sink_bundles:
    lines.append('')
    lines.append('### Audio Sink (from `logcat.txt`)')
    lines.append('')
    lines.append(
        '> Counts of log lines; logd can drop a line or two. Builds whose '
        'AudioTrack or AAudio sink does not log underrun / `xrun_count` lines '
        'at close show `not logged`, which is never `0`. `Sink` is `both` when '
        'AAudio was asked for and players still made AudioTrack sinks (a '
        'fallback), even if no AAudio stream was created. `Path` is `mmap` '
        'when audioserver logged a `createMmapBuffer` for every stream and '
        'the client no legacy open, `mostly_mmap` when at least 9 in 10 '
        'streams have one (the rest are lost lines, or legacy streams on a '
        'build that does not print the legacy line: read the count beside it), '
        '`legacy` when it logged none and the client opened an '
        '`AudioStreamTrack`, `unknown` when neither kind of line is there. '
        'Failed `openMmapStream` attempts alone decide nothing.')
    lines.append('')
    lines.append('| Cell / Bundle | Sink | AudioTrack sinks (player) |'
                 ' AAudio pull sinks created / requested | Burst frames |'
                 ' Requested buffer | Streams closed / with xruns |'
                 ' Xruns per stream `median / max / sum` | Reopens |'
                 ' Fallbacks | Path | `createMmapBuffer` |'
                 ' `openMmapStream` status | Legacy opens | FAST denied |')
    lines.append('| :--- | :--- | ---: | ---: | :--- | :--- | ---: | ---: |'
                 ' ---: | ---: | :--- | ---: | :--- | ---: | ---: |')
    for b in sink_bundles:
      facts = b['audio_sink']
      aaudio = facts['aaudio']
      mmap = facts['mmap']
      xruns = aaudio['xruns_per_stream']
      if not aaudio['pull_sinks_created'] and not aaudio['streams_closed']:
        closed_str = xrun_str = '-'
      elif not aaudio['xruns_logged']:
        closed_str = xrun_str = 'not logged'
      else:
        closed_str = (
            f"{aaudio['streams_closed']} / {aaudio['streams_with_xruns']}")
        xrun_str = (f"{_fmt(xruns['median'], 1)} / {_fmt_int(xruns['max'])} / "
                    f"{_fmt_int(xruns['sum'])}" if xruns else 'N/A')
      fallback = facts['fallback']['total']
      lines.append(
          f"| `{b['name']}` | {facts['sink']} |"
          f" {facts['audiotrack']['player_sinks_created']} |"
          f" {aaudio['pull_sinks_created']} / {aaudio['pull_sinks_requested']}"
          f" | {_fmt_counts(aaudio['burst_frames'])} |"
          f" {_fmt_counts(aaudio['requested_buffer_sizes'])} |"
          f" {closed_str} | {xrun_str} | {aaudio['reopen_started']} |"
          f" {'**' + str(fallback) + '**' if fallback else '0'} |"
          f" {mmap['path']} | {mmap['create_mmap_buffer']} |"
          f" {_fmt_counts(mmap['open_mmap_stream_status'])} |"
          f" {mmap['legacy_client_open']} |"
          f" {facts['audiotrack']['fast_track_denied']} |")
    active_sink_bundles = [
        b for b in sink_bundles if b['audio_sink'].get('sink') != 'none_logged'
    ]
    if active_sink_bundles:
      lines.append('')
      lines.append(
          '> Per-stream xruns / underruns and negotiated AAudio stream '
          'parameters. `Comparable xruns/stream` reports player `AudioTrack` '
          '`underrun_count` on `audiotrack` cells and `AAudio` `xrun_count` on '
          '`aaudio_pull` cells (`mixed sinks` on fallback cells; `not logged` '
          'when close lines are absent).')
      lines.append('')
      lines.append(
          '| Cell / Bundle | Sink |'
          ' Comparable xruns/stream `med / max / sum (streams > 0 / closed)` |'
          ' AudioTrack underruns/stream'
          ' `med / max / sum (streams > 0 / closed)` |'
          ' AAudio startup xruns/stream `med / max / sum` |'
          ' AAudio steady xruns/stream'
          ' `med / max / sum (streams > 0 / closed)` |'
          ' Perf modes | Sharing modes | Capacity frames | Buffer size frames |'
          ' Deferred starts (`start_ms` med) | Effective `start_ms` med |')
      lines.append('| :--- | :--- | ---: | ---: | ---: | ---: | :--- | :--- |'
                   ' :--- | :--- | ---: | ---: |')
      for b in active_sink_bundles:
        facts = b['audio_sink']
        audiotrack = facts.get('audiotrack') or {}
        aaudio = facts.get('aaudio') or {}
        lines.append(f"| `{b['name']}` | {facts['sink']} |"
                     f" {_fmt_comparable_xruns(facts)} |"
                     f" {_fmt_audiotrack_xruns(audiotrack)} |"
                     f" {_fmt_aaudio_split_xruns(aaudio, 'startup')} |"
                     f" {_fmt_aaudio_split_xruns(aaudio, 'steady', True)} |"
                     f" {_fmt_aaudio_counter(aaudio, 'perf_modes')} |"
                     f" {_fmt_aaudio_counter(aaudio, 'sharing_modes')} |"
                     f" {_fmt_aaudio_counter(aaudio, 'capacity_frames')} |"
                     f" {_fmt_aaudio_counter(aaudio, 'buffer_size_frames')} |"
                     f" {_fmt_deferred_starts(aaudio)} |"
                     f" {_fmt_aaudio_stat_ms(aaudio, 'effective_start_ms')} |")

  state_bundles = [
      b for b in flat_bundles
      if b.get('device_state') or b.get('logcat_capture')
  ]
  if state_bundles:
    lines.append('')
    lines.append('### Logcat Capture and Device State')
    lines.append('')
    lines.append(
        '> From `manifest.json`. `Covers the test` is `no` when the log lacks '
        'the line of iteration 0 (`head`: in `dump` mode the buffer wrapped) '
        'or of the last iteration or the end marker (`tail`: in `stream` '
        'mode the stream died); every count taken from such a log is too '
        'low. The device state was read before the run; an HDMI sink of '
        '`null` means the device has no EDID of a sink.')
    lines.append('')
    lines.append('| Cell / Bundle | Logcat mode | `main` buffer (MiB) |'
                 ' Covers the test | Log lines | Boot id | Wakefulness |'
                 ' Resumed activity | HDMI sink (display state) |')
    lines.append('| :--- | :--- | ---: | :--- | ---: | :--- | :--- | :--- |'
                 ' :--- |')
    for b in state_bundles:
      capture = b.get('logcat_capture') or {}
      state = b.get('device_state') or {}
      main_size = ((capture.get('buffers_at_start') or {}).get('main') or
                   {}).get('size_bytes')
      if capture.get('complete') is None:
        covers = 'unknown'
      elif capture['complete']:
        covers = 'yes'
      else:
        lost = [
            part for part in ('head', 'tail') if capture.get(f'{part}_lost')
        ]
        covers = f"**no** ({' and '.join(lost)} lost)"
      sink = state.get('hdmi_sink') or {}
      if not sink.get('readable'):
        sink_str = 'unreadable'
      else:
        sink_str = sink.get('name') or sink.get('line') or 'null'
        if sink.get('state'):
          sink_str += f" ({sink['state']})"
      activity = re.search(r'\S+/\S+', state.get('resumed_activity') or '')
      lines.append(
          f"| `{b['name']}` | {capture.get('mode') or 'N/A'} |"
          f" {_fmt(main_size / 1048576.0, 1) if main_size else 'N/A'} |"
          f" {covers} | {_fmt_int(capture.get('lines'))} |"
          f" {(state.get('boot_id') or 'N/A')[:8]} |"
          f" {state.get('wakefulness') or 'N/A'} |"
          f" {'`' + activity.group(0) + '`' if activity else 'N/A'} |"
          f" {sink_str} |")


def _fmt_preroll(preroll: Optional[Dict[str, Any]]) -> str:
  """`timeouts / players whose preroll outcome was logged` (+ path counts)."""
  if not preroll or not preroll['complete'] + preroll['timeout']:
    return 'N/A'
  base = f"{preroll['timeout']} / {preroll['complete'] + preroll['timeout']}"
  paths = preroll.get('paths') or {}
  if paths:
    path_str = ', '.join(f'{key}={count}' for key, count in paths.items())
    return f'{base} ({path_str})'
  return base


def _fmt_teardown(teardown: Optional[Dict[str, Any]]) -> str:
  if not teardown or not teardown['logged']:
    return 'not logged'
  return f"{teardown['decoded_frames_le_1']} / {teardown['logged']}"


def _has_audio_backpressure_data(bp: Optional[Dict[str, Any]]) -> bool:
  if not bp:
    return False
  return bool(
      bp.get('decoder_summary_players') or bp.get('renderer_summary_players') or
      bp.get('audio_decoder_creates_total') or
      bp.get('cell_c2_unknown_frame_index_count') or
      bp.get('cell_aac_prev_gen_discards'))


def _render_audio_backpressure(flat_bundles: Sequence[Dict[str, Any]],
                               lines: List[str]) -> None:
  """Appends the per-cell audio queue & backpressure table when present."""
  bp_bundles = [
      b for b in flat_bundles if _has_audio_backpressure_data((
          b.get('startup_phases') or {}).get('audio_backpressure'))
  ]
  if not bp_bundles:
    return
  lines.append('')
  lines.append('### Audio Queue and Backpressure (from `logcat.txt`)')
  lines.append('')
  lines.append(
      '> Per-player medians and maxes over steady `ok` players (`1..N-1`), '
      'plus cell-wide `SimpleC2Component: unknown frame index` and AAC '
      'previous-generation discard counts.')
  lines.append('')
  lines.append('| Cell / Bundle | Steady players |'
               ' Audio codec creates (`med / total`) |'
               ' Decoder inputs (`med / max`) |'
               ' Peak pending work (`med / max`) |'
               ' Consumed deferred (`med / max`) |'
               ' Pre-first-output samples (`med / max`) |'
               ' C2 unknown frame idx (`steady / cell`, max) |'
               ' AAC prev-gen discards (`steady / cell`) |')
  lines.append('| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |'
               ' ---: |')
  for b in bp_bundles:
    phases = b['startup_phases']
    bp = phases['audio_backpressure']

    def _med_max(prefix: str, bp_dict: Dict[str, Any] = bp) -> str:
      med_val = bp_dict.get(f'{prefix}_median')
      max_val = bp_dict.get(f'{prefix}_max')
      if med_val is None and max_val is None:
        return 'N/A'
      return f'{_fmt(med_val, 1)} / {_fmt_int(max_val)}'

    creates_s = (f"{_fmt(bp.get('audio_decoder_creates_per_player_median'), 1)}"
                 f" / {_fmt_int(bp.get('audio_decoder_creates_total'))}")
    c2_max = bp.get('c2_unknown_frame_index_max')
    cell_c2_max = bp.get('cell_c2_unknown_frame_index_max')
    shown_max = c2_max if c2_max is not None else cell_c2_max
    c2_s = (f"{bp.get('c2_unknown_frame_index_count', 0)} / "
            f"{bp.get('cell_c2_unknown_frame_index_count', 0)} "
            f"(max {_fmt_int(shown_max)})")
    disc_s = (f"{bp.get('aac_prev_gen_discards', 0)} / "
              f"{bp.get('cell_aac_prev_gen_discards', 0)}")
    inputs_s = _med_max('audio_inputs_written')
    peak_s = _med_max('audio_peak_pending_work')
    deferred_s = _med_max('audio_consumed_deferred')
    pre_out_s = _med_max('audio_pre_first_output_samples')
    lines.append(f"| `{b['name']}` | {phases['players_used']} | {creates_s} |"
                 f' {inputs_s} | {peak_s} | {deferred_s} | {pre_out_s} |'
                 f' {c2_s} | {disc_s} |')


def _render_startup_phases(flat_bundles: Sequence[Dict[str, Any]],
                           lines: List[str]) -> None:
  """Appends the startup phase table."""
  phase_bundles = [
      b for b in flat_bundles
      if (b.get('startup_phases') or {}).get('durations')
  ]
  error_bundles = [
      b for b in flat_bundles if (b.get('startup_phases') or {}).get('error')
  ]
  if not phase_bundles and not error_bundles:
    return
  keys = [key for key, _, _, _ in endurance_startup_phases.DERIVED]
  labels = {key: label for key, label, _, _ in endurance_startup_phases.DERIVED}
  # Columns that no bundle has (lines of a later binary) are left out.
  keys = [
      key for key in keys
      if any(b['startup_phases']['durations'][key]['n'] for b in phase_bundles)
  ]
  if keys or error_bundles:
    lines.append('')
    lines.append('### Startup Phases (from `logcat.txt`)')
    for b in error_bundles:
      lines.append('')
      lines.append(f"> Startup phase extraction failed for `{b['name']}`: "
                   f"{b['startup_phases']['error']}")
  if keys:
    lines.append('')
    lines.append(
        '> Medians in ms over the players of `ok` rows `1..N-1`, from the time '
        'stamps of the log lines (1 ms resolution; a line that logd dropped '
        'leaves its player out of that column). `Preroll on timer` counts the '
        'players whose video preroll ended on the timer and not on the frame '
        'count, with the decoded frames they had then as `frames xcount`; '
        '`to prerolled` compares create -> video prerolled of the two groups. '
        '`Frames at presenting` is the median number of frames decoded when '
        'the video prerolled, with the players that had exactly one. `Last '
        'preroll` counts which stream prerolled last, with the median time '
        'between the two. `Teardown <= 1 frame` counts codecs torn down with '
        'at most one frame decoded since the last flush.')
    lines.append('')
    lines.append('| Cell / Bundle | Players | ' +
                 ' | '.join(labels[key] for key in keys) +
                 ' | Preroll on timer / logged | Frames at timer |'
                 ' to prerolled: complete / timer |'
                 ' Frames at presenting: median (exactly 1 / players) |'
                 ' Last preroll: audio / video (ms apart) |'
                 ' Teardown <= 1 frame |')
    lines.append('| :--- | ---: |' + ' ---: |' * len(keys) +
                 ' ---: | :--- | ---: | ---: | ---: | ---: |')
    for b in phase_bundles:
      phases = b['startup_phases']
      preroll = phases['preroll']
      decoded = preroll['decoded_frames']
      last = preroll['last']
      frames = ', '.join(f'{value} x{count}' for value, count in
                         preroll['decoded_frames_at_timeout'].items()) or '-'
      lines.append(
          f"| `{b['name']}` | {phases['players_used']} | " + ' | '.join(
              _fmt(phases['durations'][key]['median'], 0) for key in keys) +
          f" | {_fmt_preroll(preroll)} | {frames} |"
          f" {_fmt(preroll['create_to_video_prerolled_ms_complete'], 0)} /"
          f" {_fmt(preroll['create_to_video_prerolled_ms_timeout'], 0)} |"
          f" {_fmt(decoded['median'], 1)} ({decoded['exactly_1']} /"
          f" {decoded['n']}) | {last['audio']} / {last['video']}"
          f" ({_fmt(last['slack_ms_median'], 0)}) |"
          f" {_fmt_teardown(phases['teardown'])} |")
  _render_audio_backpressure(flat_bundles, lines)


_SCREEN_VERDICT_LABELS = {
    'within_noise': 'within noise',
    'candidate': '**candidate**',
}


def _render_screens(
    summary: Dict[str, Any],
    lines: List[str],
    section: int,
) -> None:
  """Appends the comparison of the arms of each screen group."""
  metrics_by_key = {metric.key: metric for metric in SCREEN_METRICS}
  lines.append('')
  lines.append(f'## {section}. Screening: Arms Against the Baseline, One Pass')
  lines.append('')
  lines.append(
      '> Each arm ran once, so nothing here shows that a difference repeats: '
      'a **candidate** is a reason to run more passes, not a result, and '
      '`within noise` does not show that there is no difference. Values are '
      'medians over `ok` rows `1..N-1`. The baseline column gives its median, '
      'the number of rows, the interquartile range and the difference '
      'between the medians of the second and first half of its rows. An arm '
      'is a candidate when |arm - baseline| exceeds the threshold in '
      f'brackets: {_SCREEN_NOISE_FACTOR:g} x the largest of the standard error '
      'of the difference of the two medians (estimated from the IQRs), the '
      'baseline\'s half-split difference, and the delta of a control arm '
      '(an arm that runs what the baseline runs) if the group has one. '
      f'With fewer than {SMALL_N} rows in either cell no difference is '
      'called and no delta is printed. Drift between cells is not in the '
      'threshold unless there is a control arm.')
  for group in summary['screens']:
    lines.append('')
    lines.append(f"### `{group['group']}` (baseline: arm "
                 f"`{group['baseline_arm']}`)")
    lines.append('')
    lines.append('| Arm | Cell | Experimental features | Status |'
                 ' Steady `ok` rows | Failed rows | Slow rows |'
                 ' Video preroll ended on the timer |'
                 ' Teardowns with <= 1 decoded frame |')
    lines.append('| :--- | :--- | :--- | :--- | ---: | ---: | ---: | ---: |'
                 ' ---: |')
    for arm in group['arms']:
      role = (' (baseline)'
              if arm['baseline'] else ' (control)' if arm['control'] else
              ' (workload differs)' if arm.get('workload_differs') else '')
      features = arm['experimental_features'] or 'none'
      if arm.get('options'):
        features += f"; {arm['options']}"
      if arm.get('logcat_mode'):
        features += f"; logcat {arm['logcat_mode']}"
      lines.append(f"| `{arm['arm']}`{role} | `{arm['cell']}` | {features} |"
                   f" {arm['status']} | {arm['steady_ok_count']} |"
                   f" {arm['failed_count']} | {arm['stall_count']} |"
                   f" {_fmt_preroll(arm.get('preroll'))} |"
                   f" {_fmt_teardown(arm.get('teardown'))} |")
    lines.append('')
    if any(
        (arm.get('audio_sink') or {}).get('sink') not in (None, 'none_logged')
        for arm in group['arms']):
      lines.append(
          '| Arm | Sink (`path`) | Perf modes | Sharing modes |'
          ' Buffer size / capacity (`burst`) frames |'
          ' Deferred starts (`start_ms` med) |'
          ' Comparable xruns/stream `med / max / sum (streams > 0 / closed)` |'
          ' AAudio startup xruns/stream `med / max / sum` |'
          ' AAudio steady xruns/stream'
          ' `med / max / sum (streams > 0 / closed)` |'
          ' AAudio `open / close` med | Fallbacks |')
      lines.append('| :--- | :--- | :--- | :--- | :--- | ---: | ---: | ---: |'
                   ' ---: | ---: | ---: |')
      for arm in group['arms']:
        role = (' (baseline)'
                if arm['baseline'] else ' (control)' if arm['control'] else '')
        sink_info = arm.get('audio_sink')
        if not sink_info:
          lines.append(f"| `{arm['arm']}`{role} | no data | - | - | - | - |"
                       ' - | - | - | - | - |')
          continue
        aaudio = sink_info.get('aaudio') or {}
        sink_name = sink_info.get('sink') or 'none_logged'
        mmap_path = sink_info.get('mmap_path')
        if mmap_path and mmap_path != 'no_aaudio_stream':
          sink_label = f'{sink_name} ({mmap_path})'
        else:
          sink_label = sink_name
        if aaudio.get('pull_sinks_created'):
          buf_cap_str = (
              f"{_fmt_aaudio_counter(aaudio, 'buffer_size_frames')} / "
              f"{_fmt_aaudio_counter(aaudio, 'capacity_frames')} "
              f"({_fmt_aaudio_counter(aaudio, 'burst_frames')})")
        else:
          buf_cap_str = '-'
        fb = sink_info.get('fallback_total', 0)
        lines.append(f"| `{arm['arm']}`{role} | {sink_label} |"
                     f" {_fmt_aaudio_counter(aaudio, 'perf_modes')} |"
                     f" {_fmt_aaudio_counter(aaudio, 'sharing_modes')} |"
                     f" {buf_cap_str} | {_fmt_deferred_starts(aaudio)} |"
                     f" {_fmt_comparable_xruns(sink_info)} |"
                     f" {_fmt_aaudio_split_xruns(aaudio, 'startup')} |"
                     f" {_fmt_aaudio_split_xruns(aaudio, 'steady', True)} |"
                     f" {_fmt_aaudio_open_close_ms(aaudio)} |"
                     f" {'**' + str(fb) + '**' if fb else '0'} |")
      lines.append('')
    if not group['metrics']:
      lines.append(f"The baseline cell is {group['baseline_status']} or has "
                   'no rows to compare with.')
      continue
    if not any(arm['control'] for arm in group['arms']):
      lines.append('No control arm in this group: the thresholds cover the '
                   'scatter within cells only, not the drift between cells.')
      lines.append('')
    diff_arms = [
        f"`{arm['arm']}` ({arm.get('workload_options')})"
        for arm in group['arms']
        if arm.get('workload_differs')
    ]
    if diff_arms:
      lines.append('Workload differs from baseline (no verdict called): ' +
                   ', '.join(diff_arms) + '.')
      lines.append('')
    others = [arm['arm'] for arm in group['arms'] if not arm['baseline']]
    lines.append('| Metric | Baseline `median (n; IQR; half-split)` | ' +
                 ' | '.join(
                     f'`{arm}` - baseline `[threshold]`' for arm in others) +
                 ' |')
    lines.append('| :--- | ---: |' + ' ---: |' * len(others))
    for row in group['metrics']:
      metric = metrics_by_key[row['key']]
      digits = metric.digits
      baseline = row['baseline']
      unit = f' {metric.unit}' if metric.unit else ''
      baseline_str = (
          f"{_fmt(baseline['median'], digits)}{unit} (n={baseline['n']}; "
          f"{_fmt(baseline['iqr'], digits)}; "
          f"{_fmt(baseline['half_split_diff'], digits, signed=True)})")
      cells = []
      for comparison in row['arms']:
        verdict = comparison['verdict']
        if verdict == 'no_data':
          cells.append('no data')
        elif verdict == 'too_few_rows':
          cells.append(f"not called (n={comparison['n']} vs "
                       f"{baseline['n']}, need {SMALL_N})")
        elif verdict == 'no_spread':
          cells.append('not called (no scatter in either cell)')
        elif verdict == 'workload_differs':
          cells.append(f"{_fmt(comparison['delta'], digits, signed=True)} "
                       'not called (workload differs)')
        else:
          cells.append(f"{_fmt(comparison['delta'], digits, signed=True)} "
                       f"[{_fmt(comparison['threshold'], digits)}] "
                       f"{_SCREEN_VERDICT_LABELS[verdict]}")
      lines.append(f"| {metric.label} | {baseline_str} | " + ' | '.join(cells) +
                   ' |')


def _render_pair_headlines(summary: Dict[str, Any], lines: List[str]) -> None:
  """Appends the per-pair table of every headline metric."""
  metrics = {metric.key: metric for metric in HEADLINE_METRICS}
  for pair in summary['pairs']:
    lines.append('')
    lines.append(f"### `{pair['pair']}`: all headline metrics")
    lines.append('')
    if not pair['comparable']:
      lines.append(
          f"> No deltas: the OFF cell is `{pair['off_status']}` and the ON "
          f"cell is `{pair['on_status']}`, and only complete cells are "
          'compared.')
      lines.append('')
    if pair['rates']:
      lines.append('| Rows | `OFF` (95% interval) | `ON` (95% interval) |'
                   ' Fisher exact p |')
      lines.append('| :--- | ---: | ---: | ---: |')
      for rate in pair['rates']:
        lines.append(f"| {_RATE_LABELS[rate['kind']]} |"
                     f" {_fmt_proportion(rate['off'])} |"
                     f" {_fmt_proportion(rate['on'])} |"
                     f" {_fmt(rate['fisher_p'], 4)} |")
      lines.append('')
    if pair['tagged']:
      lines.append('| Tagged log line | Tag | `OFF` | `ON` |')
      lines.append('| :--- | :--- | ---: | ---: |')
      for row in pair['tagged']:
        lines.append(f"| `{row['line']}` | `{row['tag']}` | {row['off']} |"
                     f" {row['on']} |")
      lines.append('')
    if pair['noise_cell']:
      lines.append(
          f"> Noise is the max - min spread across the runs of "
          f"`{pair['noise_cell']}`, which runs the same workload as the OFF "
          'cell. A delta within it is not distinguishable from run-to-run '
          'variation.')
    else:
      lines.append('> No `repeat` cell runs the same workload as the OFF cell, '
                   'so there is no noise floor to compare the deltas with.')
    lines.append('')
    lines.append('| Metric | `OFF` | `ON` | `ON - OFF` | Noise (max - min) |'
                 ' Exceeds noise |')
    lines.append('| :--- | ---: | ---: | ---: | ---: | :--- |')
    for row in pair['headline']:
      metric = metrics[row['key']]
      if row['delta'] is None:
        delta_str = 'N/A'
      else:
        pct = (f" ({_fmt(row['delta_pct'], 2, signed=True)}%)"
               if row['delta_pct'] is not None else '')
        delta_str = f"{_fmt(row['delta'], metric.digits, signed=True)}{pct}"
      if row['exceeds_noise'] is None:
        exceeds_str = 'N/A'
      else:
        exceeds_str = 'YES' if row['exceeds_noise'] else 'no'
      lines.append(f"| {metric.label} | {_fmt_headline(metric, row['off'])} |"
                   f" {_fmt_headline(metric, row['on'])} | {delta_str} |"
                   f" {_fmt_headline(metric, row['noise_range'])} |"
                   f" {exceeds_str} |")


def _render_noise_floor(
    summary: Dict[str, Any],
    lines: List[str],
    section_number: int,
) -> None:
  """Appends the spread of the headline metrics across `repeat` runs."""
  metrics = {metric.key: metric for metric in HEADLINE_METRICS}
  lines.append('')
  lines.append(f'## {section_number}. Noise Floor (`repeat` Cells)')
  lines.append('')
  lines.append(
      '> Spread of each headline metric across the complete runs of a '
      '`repeat` cell, which all run the same thing: a difference between two '
      'configurations smaller than `max - min` here is not distinguishable '
      'from run-to-run variation. Metrics that fewer than two runs report are '
      'omitted.')
  for noise in summary['noise_floor']:
    lines.append('')
    lines.append(f"### `{noise['cell']}` ({noise['complete_run_count']} of "
                 f"{noise['repeat']} runs complete)")
    lines.append('')
    if noise['complete_run_count']:
      lines.append('| Rows, pooled over the runs | Count (95% interval) |'
                   ' Per run |')
      lines.append('| :--- | ---: | :--- |')
      for rate in noise['rates']:
        per_run = ', '.join(str(count) for count in rate['per_run'])
        lines.append(f"| {_RATE_LABELS[rate['kind']]} |"
                     f" {_fmt_proportion(rate)} | {per_run} |")
      lines.append('')
    if not noise['metrics']:
      lines.append('Fewer than two complete runs report any headline metric.')
      continue
    if noise['small_n']:
      lines.append(
          f"> A run here has only {noise['min_steady_ok_rows']} steady `ok` "
          f'row(s). Medians of fewer than {SMALL_N} rows move with single '
          'rows, so the spread of the per-row statistics is given without a '
          'percentage; read the per-run values in section 1 instead.')
      lines.append('')
    lines.append('| Metric | Runs | Min | Median | Max | Max - Min |'
                 ' Max - Min (% of median) |')
    lines.append('| :--- | ---: | ---: | ---: | ---: | ---: | ---: |')
    for row in noise['metrics']:
      metric = metrics[row['key']]
      pct_str = (f"{_fmt(row['range_pct_of_median'], 2)}%"
                 if row['range_pct_of_median'] is not None else 'N/A')
      lines.append(f"| {metric.label} | {row['n']} |"
                   f" {_fmt_headline(metric, row['min'])} |"
                   f" {_fmt_headline(metric, row['median'])} |"
                   f" {_fmt_headline(metric, row['max'])} |"
                   f" {_fmt_headline(metric, row['range'])} | {pct_str} |")


def render_markdown(summary: Dict[str, Any]) -> str:
  """Renders the Markdown report from the computed summary dictionary."""
  lines: List[str] = []
  matrix_path = summary['matrix_path']
  bundles_dir = summary['bundles_dir']
  thresholds = summary['thresholds']
  stall_ms = thresholds['stall_ms']
  pss_growth_mb = thresholds['pss_growth_mb']
  drift_ms = thresholds['drift_ms']
  drift_pct = thresholds['drift_pct']

  lines.append('# SbPlayer Endurance Summary')
  lines.append('')
  if matrix_path:
    lines.append(f'- **Matrix:** `{matrix_path}`')
  else:
    lines.append('- **Matrix:** none; one cell per bundle found in the '
                 'bundles directory, described by its `manifest.json`')
  lines.append(f'- **Bundles directory:** `{bundles_dir}`')
  lines.append('')

  # 1. Per-Cell Table
  lines.append('## 1. Per-Cell Results')
  lines.append('')
  lines.append('> Steady-state metrics cover `status == "ok"` rows `1..N-1` '
               '(excluding cold row `0`) as `median / p95 / p99 / max (n)` in '
               f'ms; with fewer than {SMALL_N} such rows, the values '
               'themselves. `Stalls` counts all `ok` rows, row `0` included; '
               'the Slow Rows table below splits them.')
  lines.append('')
  lines.append(f'| Cell / Bundle | Rows (`ok/total`) & Statuses |'
               f' Stalls (`>={stall_ms:g}ms`) | Cold Row 0 `ctp_ms` |'
               ' Steady `create_ms` (`med / p95 / p99 / max`) |'
               ' Steady `create_to_presenting_ms` (`med / p95 / p99 / max`) |'
               ' Steady `destroy_ms` (`med / p95 / p99 / max`) |'
               ' Steady `gap_ms` (`med / p95 / p99 / max`) |'
               ' Drift `ctp_ms` (`1..100 --> last 100`, delta) |'
               ' Package PSS (`first --> last`, delta MB) | Wall (s) |')
  lines.append('| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: |'
               ' ---: | ---: | ---: |')

  seek_bundles: List[Dict[str, Any]] = []
  flat_bundles: List[Dict[str, Any]] = []

  for cell_entry in summary['cells']:
    if cell_entry['status'] == 'not_triggered':
      c_name = cell_entry['name']
      lines.append(f'| `{c_name}` | `not_triggered` | N/A | N/A | N/A | N/A |'
                   ' N/A | N/A | N/A | N/A | N/A |')
      continue
    bundles = (
        cell_entry['runs']
        if cell_entry.get('repeat') is not None else [cell_entry['bundle']])
    for b in bundles:
      flat_bundles.append(b)
      if b['seeks_per_iteration'] > 0 or b['total_seeks_completed'] > 0:
        seek_bundles.append(b)

      b_name = b['name']
      b_ok = b['ok_count']
      b_rows = b['row_count']
      b_fail = b['failed_count']
      b_stalls = b['stall_count']
      if b['status'] == 'missing' and b_rows == 0:
        status_desc = '`missing`'
        stalls_str = 'N/A'
      else:
        non_ok = {
            k: v for k, v in sorted(b['status_counts'].items()) if k != 'ok'
        }
        status_tail = ('ok only' if not non_ok else ', '.join(
            f'{k}={v}' for k, v in non_ok.items()))
        status_desc = f'`{b_ok}/{b_rows}` (`fail={b_fail}`: {status_tail})'
        if b.get('incomplete_reason') == 'lmk_killed':
          status_desc += ' (`lmk_killed`)'
        stalls_str = str(b_stalls)

      steady = b['steady_metrics']
      drift_ctp = b['drift']['create_to_presenting_ms']
      f100 = drift_ctp['first100_median_ms']
      l100 = drift_ctp['last100_median_ms']
      d_drift = drift_ctp['delta_ms']
      d_pct = drift_ctp['delta_pct']
      if f100 is not None and l100 is not None:
        pct_str = (f', {_fmt(d_pct, 2, signed=True)}%'
                   if d_pct is not None else '')
        drift_str = (f'{_fmt(f100)} --> {_fmt(l100)} '
                     f'({_fmt(d_drift, 2, signed=True)}{pct_str})')
      else:
        drift_str = 'N/A'

      pss = b['package_pss']
      if pss['start_mb'] is not None and pss['end_mb'] is not None:
        p_start = _fmt(pss['start_mb'])
        p_end = _fmt(pss['end_mb'])
        p_s_it = pss['start_iter']
        p_e_it = pss['end_iter']
        p_delta = _fmt(pss['delta_mb'], 2, signed=True)
        pss_str = (
            f'{p_start} --> {p_end} MB (`@{p_s_it}-->@{p_e_it}`, {p_delta})')
      else:
        pss_str = 'N/A'

      cold_ctp = _fmt(b['cold_row0']['create_to_presenting_ms'])
      cr_str = _fmt_quad(steady['create_ms'])
      ctp_str = _fmt_quad(steady['create_to_presenting_ms'])
      dst_str = _fmt_quad(steady['destroy_ms'])
      gap_str = _fmt_quad(steady['gap_ms'])
      wall_str = _fmt(b['wall_duration_sec'], 1)
      lines.append(f'| `{b_name}` | {status_desc} | {stalls_str} | {cold_ctp} |'
                   f' {cr_str} | {ctp_str} | {dst_str} | {gap_str} |'
                   f' {drift_str} | {pss_str} | {wall_str} |')

  slow_bundles = [b for b in flat_bundles if b.get('slow_rows')]
  if slow_bundles:
    lines.append('')
    lines.append(f'### Slow Rows (`ok` rows `>= {stall_ms:g} ms`)')
    lines.append('')
    lines.append('> Per kind: `all rows / steady rows (1..N-1)`, and which '
                 'rows. `ok rows` gives the two totals they are out of.')
    lines.append('')
    lines.append('| Cell / Bundle | `ok` rows (all / steady) |'
                 ' Slow create (`create_to_presenting_ms`) |'
                 ' Slow seek (`seek_max_ms`) | Slow destroy (`destroy_ms`) |')
    lines.append('| :--- | ---: | :--- | :--- | :--- |')
    for b in slow_bundles:
      slow = b['slow_rows']
      cells_str = ' | '.join(
          f"{slow[kind]['all_rows']} / {slow[kind]['steady_rows']}"
          f"{_fmt_iterations(slow[kind]['iterations'])}"
          for kind, _ in _SLOW_KINDS)
      lines.append(f"| `{b['name']}` | {slow['ok_row_count']} /"
                   f" {slow['steady_ok_row_count']} | {cells_str} |")

  if seek_bundles:
    lines.append('')
    lines.append('### Seek Metrics (`seeks > 0`)')
    lines.append('')
    lines.append('| Cell / Bundle | Rows (`ok/total`) | Total Seeks Completed |'
                 ' Steady `seek_median_ms` (`med / p95 / p99 / max`) |'
                 ' Steady `seek_max_ms` (`med / p95 / p99 / max`) |'
                 ' Steady `seek_wall_ms` (`med / p95 / p99 / max`) |'
                 ' Steady `seek_cpu_ms` (`med / p95 / p99 / max`) |'
                 ' Steady `seek_cpu_load` (`med / p95 / max`) |')
    lines.append('| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |')
    for b in seek_bundles:
      steady = b['steady_metrics']
      res = b['resource_metrics']
      b_name = b['name']
      b_ok = b['ok_count']
      b_rows = b['row_count']
      b_seeks = b['total_seeks_completed']
      sm_str = _fmt_quad(steady.get('seek_median_ms', {}))
      sx_str = _fmt_quad(steady.get('seek_max_ms', {}))
      sw_str = _fmt_quad(res.get('seek_wall_ms', {}))
      sc_str = _fmt_quad(res.get('seek_cpu_ms', {}))
      sload = res.get('seek_cpu_load') or {}
      if not sload.get('n'):
        sl_str = 'N/A'
      else:
        small_sl = _fmt_small_n(sload, 3)
        sl_str = (
            small_sl if small_sl is not None else
            f"{_fmt(sload['median'], 3)} / {_fmt(sload['p95'], 3)} / "
            f"{_fmt(sload['max'], 3)} (n={sload['n']})")
      lines.append(f'| `{b_name}` | `{b_ok}/{b_rows}` | {b_seeks} |'
                   f' {sm_str} | {sx_str} | {sw_str} | {sc_str} | {sl_str} |')

  if flat_bundles:
    _render_resource_tables(flat_bundles, lines)
    _render_capture_tables(flat_bundles, lines)
    _render_startup_phases(flat_bundles, lines)

  # 2. Per-Cell Findings Section
  lines.append('')
  lines.append('## 2. Per-Cell Findings')
  lines.append('')
  lines.append('- **Thresholds:**')
  lines.append('  - **Failure:** any non-`ok` iteration (`failed_count > 0`)')
  lines.append(
      f'  - **Stall:** any `ok` iteration with `create_to_presenting_ms >= '
      f'{stall_ms:g} ms`, `seek_max_ms >= {stall_ms:g} ms`, or `destroy_ms >= '
      f'{stall_ms:g} ms`')
  lines.append(
      f'  - **Drift:** steady `create_to_presenting_ms` `last-100 median - '
      f'first-100 median` `> +{drift_ms:g} ms` and `> +{drift_pct:g}%`')
  lines.append(
      f'  - **Memory growth (`pss_growth`):** periodic package PSS delta '
      f'`> +{pss_growth_mb:g} MB`')
  lines.append('')

  flagged_bundles = [
      b for b in flat_bundles if b.get('findings', {}).get('flagged')
  ]
  if not flagged_bundles:
    completed_cnt = sum(1 for b in flat_bundles if b['status'] == 'complete')
    lines.append(
        f'No threshold findings flagged across {completed_cnt} completed '
        'bundle(s).')
  else:
    lines.append('| Cell / Bundle | Failure | Stall | Drift |'
                 ' Memory Growth (PSS) | Summary |')
    lines.append('| :--- | :--- | :--- | :--- | :--- | :--- |')
    for b in flagged_bundles:
      b_name = b['name']
      b_status = b['status']
      b_label = (f'`{b_name}`'
                 if b_status == 'complete' else f'`{b_name}` ({b_status})')
      fnd = b['findings']
      f_fail = 'YES' if fnd['failure'] else 'no'
      f_stall = 'YES' if fnd['stall'] else 'no'
      if fnd['drift'] is None:
        f_drift = 'N/A'
      else:
        f_drift = 'YES' if fnd['drift'] else 'no'
      if fnd['pss_growth'] is None:
        f_pss = 'N/A'
      else:
        f_pss = 'YES' if fnd['pss_growth'] else 'no'
      f_sum = fnd['summary']
      lines.append(f'| {b_label} | {f_fail} | {f_stall} | {f_drift} |'
                   f' {f_pss} | {f_sum} |')

  # 3. Optional Paired ON minus OFF Comparisons (only if pairs exist)
  # Sections 1 and 2 are always there; the others are numbered as they come.
  next_section = 3
  if summary['pairs']:
    lines.append('')
    lines.append(f'## {next_section}. Paired `ON - OFF` Comparisons')
    next_section += 1
    lines.append('')
    lines.append('| Pair | `ok` (`OFF` / `ON`) |'
                 ' `create_to_presenting_ms` Med `ON - OFF` |'
                 ' `create_to_presenting_ms` p95 `ON - OFF` |'
                 ' `seek_median_ms` Med `ON - OFF` |'
                 ' `destroy_ms` Med `ON - OFF` |'
                 ' `destroy_ms` p95 `ON - OFF` |')
    lines.append('| :--- | :--- | ---: | ---: | ---: | ---: | ---: |')
    for pair in summary['pairs']:
      p_name = pair['pair']
      off_ok = pair['off_ok']
      on_ok = pair['on_ok']
      ctp_med_d = _fmt_delta_cell(pair['ctp_median_delta_ms'],
                                  pair['ctp_median_delta_pct'])
      ctp_p95_d = _fmt_delta_cell(pair['ctp_p95_delta_ms'],
                                  pair['ctp_p95_delta_pct'])
      sk_med_d = _fmt_delta_cell(
          pair.get('seek_median_delta_ms'), pair.get('seek_median_delta_pct'))
      dst_med_d = _fmt_delta_cell(pair['destroy_median_delta_ms'],
                                  pair['destroy_median_delta_pct'])
      dst_p95_d = _fmt_delta_cell(pair['destroy_p95_delta_ms'],
                                  pair['destroy_p95_delta_pct'])
      lines.append(f'| `{p_name}` | `{off_ok}` / `{on_ok}` |'
                   f' {ctp_med_d} | {ctp_p95_d} | {sk_med_d} |'
                   f' {dst_med_d} | {dst_p95_d} |')
    _render_pair_headlines(summary, lines)

  # Optional spread across the runs of repeat cells
  if summary['noise_floor']:
    _render_noise_floor(summary, lines, next_section)
    next_section += 1

  if summary.get('screens'):
    _render_screens(summary, lines, next_section)

  lines.append('')
  return '\n'.join(lines)


_MANIFEST_CELL_KEYS = (
    'iterations',
    'video',
    'audio',
    'gap_ms',
    'seeks',
    'playback_ms',
    'output_mode',
    'color_mode',
    'experimental_features',
    'feed_first_write_delay_ms',
    'feed_samples_per_write',
    'feed_write_interval_ms',
    'max_video_resolution',
    'abort_phase',
    'abort_delay_ms',
    'abort_every',
    'present_timeout_ms',
    'abandon_retries',
    'seek_zero_every',
    'memory_ballast_mb',
    'cpu_load_threads',
    'cpu_duty_pct',
    'switch_videos',
    'switch_every_ms',
    'concurrent_mode',
    'holder_video',
    'holder_recreate_every',
    'overlap_ms',
    'min_presented_ratio',
    'start_trigger',
    'trigger_every',
    'trigger_timeout_ms',
)


def discover_cells(bundles_dir: str) -> Tuple[str, List[Dict[str, Any]]]:
  """Describes the bundles under `bundles_dir` as cells, without a matrix.

  Returns `(directory holding the cell directories, cells)`. `bundles_dir` may
  be a single bundle (it has a manifest.json), or hold bundles and `repeat`
  directories (`<name>/run_1` ...). Each cell is described by the arguments in
  its manifest, so there are no pairs and no conditional cells.
  """

  def _is_bundle(path: str) -> bool:
    return os.path.isfile(os.path.join(path, 'manifest.json'))

  def _cell(cell_name: str, bundle_dir: str) -> Dict[str, Any]:
    cell: Dict[str, Any] = {'name': cell_name}
    try:
      with open(
          os.path.join(bundle_dir, 'manifest.json'), 'r',
          encoding='utf-8') as manifest_file:
        manifest_args = json.load(manifest_file).get('args') or {}
    except (OSError, ValueError, AttributeError):
      manifest_args = {}
    for key in _MANIFEST_CELL_KEYS:
      if manifest_args.get(key) is not None:
        cell[key] = manifest_args[key]
    return cell

  bundles_dir = os.path.abspath(bundles_dir)
  if _is_bundle(bundles_dir):
    return os.path.dirname(bundles_dir), [
        _cell(os.path.basename(bundles_dir), bundles_dir)
    ]
  cells: List[Dict[str, Any]] = []
  for entry in sorted(os.listdir(bundles_dir)):
    path = os.path.join(bundles_dir, entry)
    if entry in _RESERVED_NAMES or not os.path.isdir(path):
      continue
    if _is_bundle(path):
      cells.append(_cell(entry, path))
      continue
    run_numbers = sorted(
        int(run[4:]) for run in os.listdir(path) if
        re.fullmatch(r'run_\d+', run) and _is_bundle(os.path.join(path, run)))
    if run_numbers:
      cell = _cell(entry, os.path.join(path, f'run_{run_numbers[0]}'))
      cell['repeat'] = run_numbers[-1]
      cells.append(cell)
  if not cells:
    raise ValueError(f'No bundle (a directory with a manifest.json) found in '
                     f'{bundles_dir}; pass --matrix or a bundle directory.')
  return bundles_dir, cells


def build_summary(
    matrix_path: Optional[str],
    bundles_dir: str,
    *,
    stall_ms: float = DEFAULT_STALL_MS,
    pss_growth_mb: float = DEFAULT_PSS_GROWTH_MB,
    drift_ms: float = DEFAULT_DRIFT_MS,
    drift_pct: float = DEFAULT_DRIFT_PCT,
) -> Dict[str, Any]:
  """Builds the summary dict for `--out-json` and `--out-md`."""
  # What the caller passed, which for a single bundle is the bundle itself
  # and not the directory it is searched in.
  reported_bundles_dir = os.path.abspath(bundles_dir)
  if matrix_path:
    with open(matrix_path, 'r', encoding='utf-8') as matrix_file:
      raw_matrix = json.load(matrix_file)
    cells = validate_matrix(raw_matrix)
  else:
    reported_bundles_dir = os.path.abspath(bundles_dir)
    bundles_dir, cells = discover_cells(bundles_dir)

  state_cells: Dict[str, Any] = {}
  state_path = os.path.join(bundles_dir, 'matrix_state.json')
  if os.path.isfile(state_path):
    try:
      with open(state_path, 'r', encoding='utf-8') as state_file:
        state_data = json.load(state_file)
      if isinstance(state_data, dict) and isinstance(
          state_data.get('cells'), dict):
        state_cells = state_data['cells']
    except (OSError, ValueError, json.JSONDecodeError):
      state_cells = {}

  cell_entries: List[Dict[str, Any]] = []
  analyzed_single_cells: Dict[str, Dict[str, Any]] = {}
  failed_counts_by_cell: Dict[str, int] = {}
  stall_counts_by_cell: Dict[str, int] = {}
  status_by_cell: Dict[str, str] = {}

  for cell in cells:
    name = cell['name']
    repeat_count = cell.get('repeat')
    refs_failed = cell.get('run_if_any_failed') or []
    refs_stalled = cell.get('run_if_any_stalled') or []
    recorded_status = (state_cells.get(name) or {}).get('status')

    if repeat_count is None:
      has_bundle_on_disk = os.path.exists(os.path.join(bundles_dir, name))
    else:
      has_bundle_on_disk = any(
          os.path.exists(os.path.join(bundles_dir, name, f'run_{idx}'))
          for idx in range(1,
                           int(repeat_count) + 1))

    if not has_bundle_on_disk and (refs_failed or refs_stalled):
      all_refs = list(refs_failed) + [
          r for r in refs_stalled if r not in refs_failed
      ]
      prereqs_done = all(
          status_by_cell.get(ref) in ('complete', 'not_triggered')
          for ref in all_refs)
      no_fail_trigger = all(
          failed_counts_by_cell.get(ref, 0) == 0 for ref in refs_failed)
      no_stall_trigger = all(
          stall_counts_by_cell.get(ref, 0) == 0 for ref in refs_stalled)
      if recorded_status == 'not_triggered' or (recorded_status is None and
                                                prereqs_done and
                                                no_fail_trigger and
                                                no_stall_trigger):
        status_by_cell[name] = 'not_triggered'
        failed_counts_by_cell[name] = 0
        stall_counts_by_cell[name] = 0
        not_triggered_entry: Dict[str, Any] = {
            'name': name,
            'status': 'not_triggered',
            'repeat': int(repeat_count) if repeat_count is not None else None,
            'pair': cell.get('pair'),
            'arm': cell.get('arm'),
            'run_if_any_failed': refs_failed or None,
            'run_if_any_stalled': refs_stalled or None,
        }
        if repeat_count is None:
          not_triggered_entry['bundle'] = None
        else:
          not_triggered_entry['runs'] = []
        cell_entries.append(not_triggered_entry)
        continue

    if repeat_count is None:
      bundle_dir = os.path.join(bundles_dir, name)
      bundle_summary = analyze_bundle(bundle_dir, name, cell, stall_ms=stall_ms)
      analyzed_single_cells[name] = bundle_summary
      status_by_cell[name] = bundle_summary['status']
      failed_counts_by_cell[name] = int(bundle_summary['failed_count'])
      stall_counts_by_cell[name] = int(bundle_summary['stall_count'])
      cell_entries.append({
          'name': name,
          'status': bundle_summary['status'],
          'repeat': None,
          'pair': cell.get('pair'),
          'arm': cell.get('arm'),
          'run_if_any_failed': refs_failed or None,
          'run_if_any_stalled': refs_stalled or None,
          'bundle': bundle_summary,
      })
    else:
      run_summaries: List[Dict[str, Any]] = []
      for run_idx in range(1, int(repeat_count) + 1):
        run_dir = os.path.join(bundles_dir, name, f'run_{run_idx}')
        run_summaries.append(
            analyze_bundle(
                run_dir, f'{name}/run_{run_idx}', cell, stall_ms=stall_ms))

      all_complete = all(r['status'] == 'complete' for r in run_summaries)
      total_failed = sum(int(r['failed_count']) for r in run_summaries)
      total_expected_stress = sum(
          int(r.get('expected_stress_count', 0)) for r in run_summaries)
      total_field_errors = sum(
          int(r.get('field_error_count', 0)) for r in run_summaries)
      any_lmk_killed = any(bool(r.get('lmk_killed')) for r in run_summaries)
      total_stalls = sum(int(r['stall_count']) for r in run_summaries)
      total_ok = sum(int(r['ok_count']) for r in run_summaries)
      total_rows = sum(int(r['row_count']) for r in run_summaries)
      total_wall = sum(
          float(r['wall_duration_sec'] or 0.0) for r in run_summaries)
      merged_status_counts: Dict[str, int] = {}
      for r in run_summaries:
        for status_key, count in r['status_counts'].items():
          merged_status_counts[status_key] = (
              merged_status_counts.get(status_key, 0) + int(count))

      agg_status = 'complete' if all_complete else 'incomplete'
      status_by_cell[name] = agg_status
      failed_counts_by_cell[name] = total_failed
      stall_counts_by_cell[name] = total_stalls
      cell_entries.append({
          'name': name,
          'status': agg_status,
          'repeat': int(repeat_count),
          'pair': cell.get('pair'),
          'arm': cell.get('arm'),
          'run_if_any_failed': refs_failed or None,
          'run_if_any_stalled': refs_stalled or None,
          'row_count': total_rows,
          'ok_count': total_ok,
          'expected_stress_count': total_expected_stress,
          'failed_count': total_failed,
          'stall_count': total_stalls,
          'field_error_count': total_field_errors,
          'lmk_killed': any_lmk_killed,
          'status_counts': merged_status_counts,
          'wall_duration_sec': round(total_wall, 3),
          'runs': run_summaries,
      })

  flagged_cells_summary: List[Dict[str, Any]] = []
  for entry in cell_entries:
    if entry['status'] == 'not_triggered':
      continue
    bundles = (
        entry['runs'] if entry.get('repeat') is not None else [entry['bundle']])
    for b in bundles:
      b['findings'] = evaluate_bundle_findings(
          b,
          stall_ms=stall_ms,
          pss_growth_mb=pss_growth_mb,
          drift_ms=drift_ms,
          drift_pct=drift_pct,
      )
      if b['findings']['flagged']:
        flagged_cells_summary.append({
            'bundle': b['name'],
            'findings': b['findings'],
        })

  pairs = compute_pair_comparisons(cells, analyzed_single_cells)
  noise_floor = compute_noise_floor(cells, cell_entries)
  annotate_pairs_with_noise(cells, pairs, noise_floor)
  screens = compute_screen_comparisons(cells, analyzed_single_cells)

  return {
      'matrix_path': os.path.abspath(matrix_path) if matrix_path else None,
      'bundles_dir': reported_bundles_dir,
      'thresholds': {
          'stall_ms': stall_ms,
          'pss_growth_mb': pss_growth_mb,
          'drift_ms': drift_ms,
          'drift_pct': drift_pct,
      },
      'findings': {
          'flagged_bundle_count': len(flagged_cells_summary),
          'flagged_bundles': flagged_cells_summary,
      },
      'cells': cell_entries,
      'pairs': pairs,
      'noise_floor': noise_floor,
      'screens': screens,
  }


def _parse_args(argv: Sequence[str]) -> argparse.Namespace:
  parser = argparse.ArgumentParser(
      description=(
          'Summarize SbPlayer endurance bundles into JSON and Markdown.'))
  parser.add_argument(
      '--matrix',
      default=None,
      help=('Path to the matrix JSON file. Without it, every bundle found in '
            '--bundles-dir is summarized as a cell of its own.'))
  parser.add_argument(
      '--bundles-dir',
      required=True,
      help=('Directory containing cell bundle directories; without --matrix '
            'it may also be a single bundle directory.'))
  parser.add_argument(
      '--out-json',
      required=True,
      help='Destination path for the JSON summary output.')
  parser.add_argument(
      '--out-md',
      required=True,
      help='Destination path for the Markdown summary report.')
  parser.add_argument(
      '--stall-ms',
      type=float,
      default=DEFAULT_STALL_MS,
      help=('Threshold in ms on ok rows (create_to_presenting_ms, '
            'seek_max_ms, or destroy_ms) to flag a stall (default: 1500).'))
  parser.add_argument(
      '--pss-growth-mb',
      type=float,
      default=DEFAULT_PSS_GROWTH_MB,
      help=('Threshold in MB on periodic package PSS delta to flag memory '
            'growth (default: 20).'))
  parser.add_argument(
      '--drift-ms',
      type=float,
      default=DEFAULT_DRIFT_MS,
      help=('Minimum positive shift in ms on steady create_to_presenting_ms '
            'last-100 minus first-100 median to flag drift (default: 50).'))
  parser.add_argument(
      '--drift-pct',
      type=float,
      default=DEFAULT_DRIFT_PCT,
      help=('Minimum positive percentage increase on steady '
            'create_to_presenting_ms last-100 vs first-100 median to flag '
            'drift (default: 25).'))
  args = parser.parse_args(argv)
  if not math.isfinite(args.stall_ms) or args.stall_ms <= 0:
    parser.error('--stall-ms must be finite and > 0')
  if not math.isfinite(args.pss_growth_mb) or args.pss_growth_mb <= 0:
    parser.error('--pss-growth-mb must be finite and > 0')
  if not math.isfinite(args.drift_ms) or args.drift_ms <= 0:
    parser.error('--drift-ms must be finite and > 0')
  if not math.isfinite(args.drift_pct) or args.drift_pct <= 0:
    parser.error('--drift-pct must be finite and > 0')
  return args


def main(argv: Optional[Sequence[str]] = None) -> int:
  args = _parse_args(argv if argv is not None else sys.argv[1:])
  try:
    summary = build_summary(
        args.matrix,
        args.bundles_dir,
        stall_ms=args.stall_ms,
        pss_growth_mb=args.pss_growth_mb,
        drift_ms=args.drift_ms,
        drift_pct=args.drift_pct,
    )
  except (OSError, ValueError, json.JSONDecodeError) as exc:
    print(f'[summarize] Error: {exc}', file=sys.stderr)
    return 2

  markdown = render_markdown(summary)

  out_json_dir = os.path.dirname(os.path.abspath(args.out_json))
  if out_json_dir:
    os.makedirs(out_json_dir, exist_ok=True)
  with open(args.out_json, 'w', encoding='utf-8') as json_file:
    json.dump(summary, json_file, indent=2, sort_keys=False, allow_nan=False)
    json_file.write('\n')

  out_md_dir = os.path.dirname(os.path.abspath(args.out_md))
  if out_md_dir:
    os.makedirs(out_md_dir, exist_ok=True)
  with open(args.out_md, 'w', encoding='utf-8') as md_file:
    md_file.write(markdown)

  return 0


if __name__ == '__main__':
  sys.exit(main())
