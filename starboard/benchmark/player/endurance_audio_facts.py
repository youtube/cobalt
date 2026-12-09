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
"""Extracts which audio sink an endurance cell ran, from its logcat.txt.

Used by run_android_endurance.py (which stores the result in the bundle as
audio_sink.json and in manifest.json) and by summarize_endurance.py (which
recomputes it from logcat.txt, so bundles written before this file existed
get it too). Reads `logcat -v threadtime` text only; needs no device.

  python3 endurance_audio_facts.py BUNDLE/logcat.txt

prints the facts as JSON.

Every number here is a count of log lines. logd drops lines under load, so a
count can be short by a line or two, and a count of 0 means "no such line was
logged", which is not always "it did not happen": AudioTrack sinks on older
builds do not log their underrun count (reported as `xruns_logged: false`,
never `0`), and the audioserver lines used for the MMAP evidence are debug
lines that a device build may not have.
"""

import collections
import json
import re
import statistics
import sys
from typing import Any, Dict, Iterable, List, Optional

# Bump when the meaning of a field changes.
FACTS_VERSION = 3

_MAX_EXAMPLE_LINES = 5
# A cell is called MMAP when at least this share of its AAudio streams has a
# createMmapBuffer line; the slack is for lines that logd dropped.
_MMAP_STREAM_SHARE = 0.9

_THREADTIME_RE = re.compile(
    r'^\s*(?:\d{4}-)?\d\d-\d\d \d\d:\d\d:\d\d\.\d+\s+(\d+)\s+(\d+)\s+[A-Z]\s+'
    r'(.*)$')
_PREFILTER_RE = re.compile(
    r'udio|MMAP|[Mm]map|ndk_audio_mode|player_endurance_test\.cc|perfMode')

_NDK_MODE_RE = re.compile(r'`ndk_audio_mode` is set to (\w+)')
_AUDIOTRACK_SINK_RE = re.compile(
    r'\[([^/\]:]+)(?:/[^\]:]*)?:[^\]]*audio_track_audio_sink_type\.cc'
    r'(?:\(\d+\)|:\d+)\]\s*Creating audio sink starts at')
_AUDIOTRACK_CLOSED_RE = re.compile(
    r'\[([^/\]:]+)(?:/[^\]:]*)?:[^\]]*\]\s*AudioTrack stream closed:\s*(.*)$')
_PULL_CREATING_RE = re.compile(
    r'AaudioAudioSink \(Pull Mode\) creating asynchronously:\s*(.*)$')
_PULL_CREATED_RE = re.compile(r'AaudioAudioSink \(Pull Mode\) created:\s*(.*)$')
_DEFERRED_START_RE = re.compile(r'AAudio stream deferred start:\s*(.*)$')
_RAW_KV_RE = re.compile(r'(?<![A-Za-z0-9_.-])([A-Za-z_]\w*)=([^\s,;]+)')
_INT_VALUE_RE = re.compile(r'^-?\d+$')
_FLOAT_VALUE_RE = re.compile(r'^-?\d+(?:\.\d+)?$')
_CLOSED_RE = re.compile(
    r'AAudio stream closed in (-?\d+(?:\.\d+)?) ms(?:,\s*(.*))?$')
_FALLBACK_REASON_RE = re.compile(r'AAUDIO_FALLBACK reason=(\S+)')
_OPEN_MMAP_STATUS_RE = re.compile(
    r'openMmapStream\(\) returned status[=\s]+(-?\d+)')
_CREATE_MMAP_BUFFER_RE = re.compile(
    r'createMmapBuffer\(\) buffer_size = (\d+) fr, burst_size (\d+) fr')
_PERF_MODE_CHANGED_RE = re.compile(r'perfMode changed from (\d+) to (\d+)')

# (key, substring): lines of the test process counted as they are.
_TEST_PROCESS_LINES = (
    ('reopen_started', 'AAudio stream disconnected, reopening'),
    ('reopen_completed', 'AAudio stream reopened after disconnect'),
    ('reopen_gave_up', 'giving up reopening it'),
    ('reopen_failed', 'Failed to reopen AAudio stream'),
    ('fallback_to_audiotrack', 'Falling back to AudioTrack'),
    ('aaudio_recently_failed', 'AAudio recently failed'),
    ('aaudio_library_unavailable', 'AAudio library is not available'),
    ('aaudio_open_failed', 'Failed to open AAudio'),
    ('aaudio_start_failed', 'Failed to start AAudioStream'),
    ('aaudio_stream_error', 'AAudio pull stream error'),
    ('aaudio_timestamps_unavailable', 'AAudio timestamps are unavailable'),
    ('fast_track_denied', 'AUDIO_OUTPUT_FLAG_FAST denied'),
    ('mmap_client_open', 'AudioStreamInternal_Client: open()'),
    ('legacy_client_open', 'AudioStreamTrack: open(), request'),
)
# Lines that say a stream fell back or failed; the first few are kept as
# text.
_EXAMPLE_KEYS = frozenset({
    'fallback_to_audiotrack', 'aaudio_recently_failed',
    'aaudio_library_unavailable', 'aaudio_open_failed', 'aaudio_start_failed',
    'reopen_gave_up', 'reopen_failed'
})


def _number_stats(values: List[float]) -> Optional[Dict[str, Any]]:
  if not values:
    return None
  return {
      'count': len(values),
      'median': statistics.median(values),
      'max': max(values),
      'sum': sum(values),
  }


def _counter_dict(counter: 'collections.Counter[str]') -> Dict[str, int]:
  return {key: counter[key] for key in sorted(counter)}


def _parse_kv(text: str) -> Dict[str, str]:
  return dict(_RAW_KV_RE.findall(text))


def _kv_int(kv: Dict[str, str], key: str) -> Optional[int]:
  raw = kv.get(key)
  if raw is None or not _INT_VALUE_RE.match(raw):
    return None
  return int(raw)


def _kv_float(kv: Dict[str, str], key: str) -> Optional[float]:
  raw = kv.get(key)
  if raw is None or not _FLOAT_VALUE_RE.match(raw):
    return None
  return float(raw)


def comparable_stream_xruns(facts: Optional[Dict[str, Any]],) -> Dict[str, Any]:
  """Returns per-stream xrun/underrun stats comparable across AudioTrack & NDK.

  Never defaults unlogged counts to 0: when a sink did not log close/underrun
  lines (or when a cell mixed both sinks due to fallback), `logged` is False
  and `xruns_per_stream` is None.
  """
  if not facts:
    return {
        'sink': None,
        'logged': False,
        'reason': 'no_facts',
        'streams_closed': None,
        'streams_with_xruns': None,
        'xruns_per_stream': None,
    }
  sink = facts.get('sink')
  audiotrack = facts.get('audiotrack') or {}
  aaudio = facts.get('aaudio') or {}
  if sink == 'audiotrack':
    logged = bool(audiotrack.get('xruns_logged'))
    stats = audiotrack.get('xruns_per_stream') if logged else None
    return {
        'sink': 'audiotrack',
        'logged': logged,
        'reason': None if logged else 'not_logged',
        'streams_closed':
            (audiotrack.get('streams_closed') if logged else None),
        'streams_with_xruns':
            (audiotrack.get('streams_with_xruns') if logged else None),
        'xruns_per_stream': stats,
    }
  if sink == 'aaudio_pull':
    logged = bool(aaudio.get('xruns_logged'))
    stats = aaudio.get('xruns_per_stream') if logged else None
    return {
        'sink': 'aaudio_pull',
        'logged': logged,
        'reason': None if logged else 'not_logged',
        'streams_closed': aaudio.get('streams_closed') if logged else None,
        'streams_with_xruns':
            (aaudio.get('streams_with_xruns') if stats is not None else None),
        'xruns_per_stream': stats,
    }
  if sink == 'both':
    return {
        'sink': 'both',
        'logged': False,
        'reason': 'mixed_sinks',
        'streams_closed': None,
        'streams_with_xruns': None,
        'xruns_per_stream': None,
    }
  return {
      'sink': sink,
      'logged': False,
      'reason': 'no_stream' if sink == 'none_logged' else 'not_logged',
      'streams_closed': None,
      'streams_with_xruns': None,
      'xruns_per_stream': None,
  }


def classify_aaudio_path(streams: int, mmap_buffers: int,
                         legacy_evidence: int) -> str:
  """Says whether the AAudio streams of a cell ran over MMAP.

  `streams` is the number of AAudio pull sinks created, `mmap_buffers` the
  number of audioserver createMmapBuffer lines, and `legacy_evidence` the
  number of lines that only a stream opened through a legacy AudioTrack logs.
  Failed openMmapStream attempts are not evidence either way: a device can
  log failed attempts in two formats and then open the third as MMAP.

  `mmap` means a createMmapBuffer line for every stream and no legacy line.
  `mostly_mmap` means one for at least _MMAP_STREAM_SHARE of the streams and
  no legacy line: the rest are lines that logd dropped, or legacy streams on
  a build that does not print the legacy line, and the counts cannot tell
  which. Read the counts next to either verdict.
  """
  if streams <= 0:
    return 'no_aaudio_stream'
  if mmap_buffers <= 0:
    return 'legacy' if legacy_evidence > 0 else 'unknown'
  if legacy_evidence == 0:
    if mmap_buffers >= streams:
      return 'mmap'
    if mmap_buffers >= streams * _MMAP_STREAM_SHARE:
      return 'mostly_mmap'
  return 'mixed'


def classify_sink(player_audiotrack_sinks: int, created: int,
                  requested: int) -> str:
  """Names the sink the players of a cell played through.

  `aaudio_pull` only if AAudio streams were created and no player made an
  AudioTrack sink. A cell in which AAudio was asked for and players still
  made AudioTrack sinks (a fallback) is `both`, even if no AAudio stream was
  ever created; AAudio asked for and nothing created at all is
  `aaudio_requested_none_created`.
  """
  if player_audiotrack_sinks > 0:
    return 'both' if (created > 0 or requested > 0) else 'audiotrack'
  if created > 0:
    return 'aaudio_pull'
  if requested > 0:
    return 'aaudio_requested_none_created'
  return 'none_logged'


def extract_audio_sink_facts(lines: Iterable[str]) -> Dict[str, Any]:
  """Returns the audio sink facts of the `logcat -v threadtime` `lines`."""
  # Parsed lines of interest as (pid, message); filtered by pid at the end,
  # once the pids of the test process are known.
  kept: List[Any] = []
  endurance_pids = set()
  starboard_pids = set()
  line_count = 0
  for line in lines:
    line_count += 1
    if not _PREFILTER_RE.search(line):
      continue
    parsed = _THREADTIME_RE.match(line.rstrip('\r\n'))
    if not parsed:
      continue
    pid = int(parsed.group(1))
    message = parsed.group(3)
    if message.startswith('starboard'):
      starboard_pids.add(pid)
      if 'player_endurance_test.cc' in message:
        endurance_pids.add(pid)
    kept.append((pid, message))

  test_pids = endurance_pids or starboard_pids

  def from_test(pid: int) -> bool:
    return not test_pids or pid in test_pids

  ndk_modes: 'collections.Counter[str]' = collections.Counter()
  audiotrack_threads: 'collections.Counter[str]' = collections.Counter()
  at_underruns: List[int] = []
  at_unreadable = 0
  at_other_closed_threads: 'collections.Counter[str]' = collections.Counter()
  creating_buffer_sizes: 'collections.Counter[str]' = collections.Counter()
  created_channels: 'collections.Counter[str]' = collections.Counter()
  created_bursts: 'collections.Counter[str]' = collections.Counter()
  created_rates: 'collections.Counter[str]' = collections.Counter()
  created_perf_modes: 'collections.Counter[str]' = collections.Counter()
  created_sharing_modes: 'collections.Counter[str]' = collections.Counter()
  created_capacities: 'collections.Counter[str]' = collections.Counter()
  created_buf_sizes: 'collections.Counter[str]' = collections.Counter()
  deferred_start_seen = False
  deferred_starts_count = 0
  open_ms: List[float] = []
  start_ms: List[float] = []
  deferred_start_ms: List[float] = []
  effective_start_ms: List[float] = []
  creating = 0
  created = 0
  close_ms: List[float] = []
  xruns: List[int] = []
  xrun_unreadable = 0
  startup_xruns: List[int] = []
  startup_xrun_unreadable = 0
  steady_xruns: List[int] = []
  steady_xrun_unreadable = 0
  fallback_reasons: 'collections.Counter[str]' = collections.Counter()
  simple: 'collections.Counter[str]' = collections.Counter()
  examples: List[str] = []
  open_mmap_status: 'collections.Counter[str]' = collections.Counter()
  mmap_buffers = 0
  mmap_bursts: 'collections.Counter[str]' = collections.Counter()
  mmap_entering = 0
  perf_mode_changes: 'collections.Counter[str]' = collections.Counter()

  def add_example(message: str) -> None:
    if len(examples) < _MAX_EXAMPLE_LINES:
      examples.append(message[:300])

  for pid, message in kept:
    # Lines of audioserver, logged on behalf of whichever client.
    found = _OPEN_MMAP_STATUS_RE.search(message)
    if found:
      open_mmap_status[found.group(1)] += 1
      continue
    found = _CREATE_MMAP_BUFFER_RE.search(message)
    if found:
      mmap_buffers += 1
      mmap_bursts[found.group(2)] += 1
      continue
    if 'MMAP entering' in message:
      mmap_entering += 1
      continue

    if not from_test(pid):
      continue
    found = _NDK_MODE_RE.search(message)
    if found:
      ndk_modes[found.group(1)] += 1
      continue
    found = _AUDIOTRACK_SINK_RE.search(message)
    if found:
      audiotrack_threads[found.group(1)] += 1
      continue
    found = _AUDIOTRACK_CLOSED_RE.search(message)
    if found:
      thread = found.group(1)
      kv = _parse_kv(found.group(2))
      underrun = _kv_int(kv, 'underrun_count')
      if underrun is not None:
        if thread == 'player_worker':
          if underrun < 0:
            at_unreadable += 1
          else:
            at_underruns.append(underrun)
        else:
          at_other_closed_threads[thread] += 1
      continue
    found = _PULL_CREATING_RE.search(message)
    if found:
      creating += 1
      kv = _parse_kv(found.group(1))
      req_buf = _kv_int(kv, 'buffer_size')
      if req_buf is not None:
        creating_buffer_sizes[str(req_buf)] += 1
      continue
    found = _PULL_CREATED_RE.search(message)
    if found:
      created += 1
      kv = _parse_kv(found.group(1))
      channels = _kv_int(kv, 'channels')
      if channels is not None:
        created_channels[str(channels)] += 1
      burst = _kv_int(kv, 'burst')
      if burst is not None:
        created_bursts[str(burst)] += 1
      rate = _kv_int(kv, 'rate')
      if rate is not None:
        created_rates[str(rate)] += 1
      perf_mode = _kv_int(kv, 'perf_mode')
      if perf_mode is not None:
        created_perf_modes[str(perf_mode)] += 1
      sharing_mode = _kv_int(kv, 'sharing_mode')
      if sharing_mode is not None:
        created_sharing_modes[str(sharing_mode)] += 1
      capacity = _kv_int(kv, 'capacity')
      if capacity is not None:
        created_capacities[str(capacity)] += 1
      buf_size = _kv_int(kv, 'buf_size')
      if buf_size is not None:
        created_buf_sizes[str(buf_size)] += 1
      deferred_flag = _kv_int(kv, 'deferred_start')
      if deferred_flag in (0, 1):
        deferred_start_seen = True
        if deferred_flag == 1:
          deferred_starts_count += 1
      open_val = _kv_float(kv, 'open_ms')
      if open_val is not None:
        open_ms.append(open_val)
      start_val = _kv_float(kv, 'start_ms')
      if start_val is not None and (deferred_flag is None or
                                    deferred_flag == 0):
        start_ms.append(start_val)
        effective_start_ms.append(start_val)
      continue
    found = _DEFERRED_START_RE.search(message)
    if found:
      kv = _parse_kv(found.group(1))
      d_start = _kv_float(kv, 'start_ms')
      if d_start is not None:
        deferred_start_ms.append(d_start)
        effective_start_ms.append(d_start)
      continue
    found = _CLOSED_RE.search(message)
    if found:
      close_ms.append(float(found.group(1)))
      kv = _parse_kv(found.group(2) or '')
      xrun = _kv_int(kv, 'xrun_count')
      if xrun is not None:
        if xrun < 0:
          xrun_unreadable += 1
        else:
          xruns.append(xrun)
      sx = _kv_int(kv, 'startup_xruns')
      if sx is not None:
        if sx < 0:
          startup_xrun_unreadable += 1
        else:
          startup_xruns.append(sx)
      stx = _kv_int(kv, 'steady_xruns')
      if stx is not None:
        if stx < 0:
          steady_xrun_unreadable += 1
        else:
          steady_xruns.append(stx)
      continue
    found = _FALLBACK_REASON_RE.search(message)
    if found:
      fallback_reasons[found.group(1)] += 1
      add_example(message)
      continue
    found = _PERF_MODE_CHANGED_RE.search(message)
    if found:
      perf_mode_changes[f'{found.group(1)}->{found.group(2)}'] += 1
      continue
    for key, text in _TEST_PROCESS_LINES:
      if text in message:
        simple[key] += 1
        if key in _EXAMPLE_KEYS:
          add_example(message)
        break

  player_audiotrack_sinks = audiotrack_threads.get('player_worker', 0)
  # With the pull sink a stream is one "created" line; a build that only logs
  # the asynchronous request, or lost the other line, still counts.
  streams = max(created, creating)
  legacy_evidence = simple['legacy_client_open']
  sink = classify_sink(player_audiotrack_sinks, created, creating)

  xruns_logged = bool(xruns or xrun_unreadable)
  at_xruns_logged = bool(at_underruns or at_unreadable)
  facts: Dict[str, Any] = {
      'version': FACTS_VERSION,
      'logcat_lines': line_count,
      'test_process_pids': sorted(test_pids),
      'sink': sink,
      'ndk_audio_mode_lines': _counter_dict(ndk_modes),
      'audiotrack': {
          # Sinks the player created; the others belong to the test that
          # finds the minimum buffer size and play nothing of the clip.
          'player_sinks_created':
              player_audiotrack_sinks,
          'other_sinks_created_by_thread':
              _counter_dict(
                  collections.Counter({
                      thread: count
                      for thread, count in audiotrack_threads.items()
                      if thread != 'player_worker'
                  })),
          'streams_closed':
              len(at_underruns) + at_unreadable,
          'other_streams_closed_by_thread':
              _counter_dict(at_other_closed_threads),
          'fast_track_denied':
              simple['fast_track_denied'],
          'xruns_logged':
              at_xruns_logged,
          'xrun_count_unreadable':
              at_unreadable,
          'streams_with_xruns':
              (sum(1 for u in at_underruns if u > 0) if at_underruns else None),
          'xruns_per_stream':
              _number_stats([float(u) for u in at_underruns]),
      },
      'aaudio': {
          'pull_sinks_requested':
              creating,
          'pull_sinks_created':
              created,
          'requested_buffer_sizes':
              _counter_dict(creating_buffer_sizes),
          'channels':
              _counter_dict(created_channels),
          'burst_frames':
              _counter_dict(created_bursts),
          'sample_rates':
              _counter_dict(created_rates),
          'perf_modes':
              _counter_dict(created_perf_modes),
          'sharing_modes':
              _counter_dict(created_sharing_modes),
          'capacity_frames':
              _counter_dict(created_capacities),
          'buffer_size_frames':
              _counter_dict(created_buf_sizes),
          'deferred_starts':
              (deferred_starts_count if deferred_start_seen else None),
          'open_ms':
              _number_stats(open_ms),
          'start_ms':
              _number_stats(start_ms),
          'deferred_start_ms':
              _number_stats(deferred_start_ms),
          'effective_start_ms':
              _number_stats(effective_start_ms),
          'streams_closed':
              len(close_ms),
          'close_ms':
              _number_stats(close_ms),
          'xruns_logged':
              xruns_logged,
          'xrun_count_unreadable':
              xrun_unreadable,
          'streams_with_xruns':
              sum(1 for xrun in xruns if xrun > 0),
          'xruns_per_stream':
              _number_stats([float(xrun) for xrun in xruns]),
          'startup_xruns_logged':
              bool(startup_xruns or startup_xrun_unreadable),
          'startup_xrun_count_unreadable':
              startup_xrun_unreadable,
          'streams_with_startup_xruns':
              (sum(1 for x in startup_xruns if x > 0) if startup_xruns else None
              ),
          'startup_xruns_per_stream':
              _number_stats([float(x) for x in startup_xruns]),
          'steady_xruns_logged':
              bool(steady_xruns or steady_xrun_unreadable),
          'steady_xrun_count_unreadable':
              steady_xrun_unreadable,
          'streams_with_steady_xruns':
              (sum(1 for x in steady_xruns if x > 0) if steady_xruns else None),
          'steady_xruns_per_stream':
              _number_stats([float(x) for x in steady_xruns]),
          'reopen_started':
              simple['reopen_started'],
          'reopen_completed':
              simple['reopen_completed'],
          'reopen_gave_up':
              simple['reopen_gave_up'],
          'reopen_failed':
              simple['reopen_failed'],
          'stream_errors':
              simple['aaudio_stream_error'],
          'timestamps_unavailable':
              simple['aaudio_timestamps_unavailable'],
          'open_failed':
              simple['aaudio_open_failed'],
          'start_failed':
              simple['aaudio_start_failed'],
      },
      'fallback': {
          'aaudio_fallback_reasons': _counter_dict(fallback_reasons),
          'fallback_to_audiotrack': simple['fallback_to_audiotrack'],
          'aaudio_recently_failed': simple['aaudio_recently_failed'],
          'aaudio_library_unavailable': simple['aaudio_library_unavailable'],
          'total': (sum(fallback_reasons.values()) +
                    simple['fallback_to_audiotrack'] +
                    simple['aaudio_recently_failed'] +
                    simple['aaudio_library_unavailable']),
          'example_lines': examples,
      },
      'mmap': {
          'path': classify_aaudio_path(streams, mmap_buffers, legacy_evidence),
          'open_mmap_stream_status': _counter_dict(open_mmap_status),
          'create_mmap_buffer': mmap_buffers,
          'mmap_burst_frames': _counter_dict(mmap_bursts),
          'mmap_entering': mmap_entering,
          'mmap_client_open': simple['mmap_client_open'],
          'legacy_client_open': legacy_evidence,
          'perf_mode_changed': _counter_dict(perf_mode_changes),
      },
  }
  facts['comparable_xruns'] = comparable_stream_xruns(facts)
  return facts


def extract_from_file(logcat_path: str) -> Dict[str, Any]:
  """extract_audio_sink_facts() of a file; raises OSError if unreadable."""
  with open(logcat_path, 'r', encoding='utf-8', errors='replace') as log_file:
    return extract_audio_sink_facts(log_file)


def describe(facts: Optional[Dict[str, Any]]) -> str:
  """One line for a table cell: the sink, how many, and what stands out."""
  if not facts:
    return 'n/a'
  aaudio = facts['aaudio']
  audiotrack = facts['audiotrack']
  parts = []
  if audiotrack['player_sinks_created']:
    parts.append(f"AudioTrack x{audiotrack['player_sinks_created']}")
  if aaudio['pull_sinks_created'] or aaudio['pull_sinks_requested']:
    bursts = '/'.join(aaudio['burst_frames']) or '?'
    mmap = facts['mmap']
    path = mmap['path']
    if path in ('mmap', 'mostly_mmap', 'mixed'):
      streams = max(aaudio['pull_sinks_created'],
                    aaudio['pull_sinks_requested'])
      path += f" {mmap['create_mmap_buffer']}/{streams}"
    requested = ('' if aaudio['pull_sinks_created'] else
                 f" of {aaudio['pull_sinks_requested']} requested")
    parts.append(f"AAudio pull x{aaudio['pull_sinks_created']}{requested} "
                 f"(burst {bursts}, {path})")
  if not parts:
    parts.append('no sink line')
  if facts['fallback']['total']:
    parts.append(f"FALLBACK x{facts['fallback']['total']}")
  if aaudio['reopen_started']:
    parts.append(f"reopen x{aaudio['reopen_started']}")
  return ', '.join(parts)


def main(argv: List[str]) -> int:
  if len(argv) != 1:
    print(__doc__, file=sys.stderr)
    return 2
  json.dump(extract_from_file(argv[0]), sys.stdout, indent=2)
  sys.stdout.write('\n')
  return 0


if __name__ == '__main__':
  sys.exit(main(sys.argv[1:]))
