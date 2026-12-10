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
"""Host runner and instrumentation script for SbPlayer endurance tests.

Runs SbPlayerEnduranceTest.DISABLED_CreateDestroy on an Android device via
the generated gtest runner wrapper (for example,
out/android-arm_qa/bin/run_player_benchmarks) while collecting a self-contained
diagnostic bundle:

  <bundle-dir>/
    results.csv          Per-iteration timings and statuses pulled from device.
    logcat.txt           Continuous `adb logcat -v threadtime` for the run.
    runner.log           Combined stdout/stderr of the host gtest runner.
    display.txt          Pre-run `dumpsys display` + `dumpsys window displays`.
    meminfo_start.txt    Pre-run `dumpsys meminfo`.
    meminfo_end.txt      Post-run `dumpsys meminfo`.
    manifest.json        Run metadata, device properties, and summary counts.
    proc_samples.csv     Periodic CPU time and RSS of the media codec service
                         processes, other media processes and the test process.
    sys_samples.csv      Periodic system-wide CPU time and memory.
    proc_list.txt        Process list the sampled processes were picked from.
    dumpsys/
      iter_00050_*.txt   Periodic codec, resource_manager, and package meminfo.
      anomaly_iter_*.txt Immediate codec and resource_manager on error/outlier.
"""

import argparse
import csv
import datetime
import fcntl
import hashlib
import json
import math
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any, Callable, Dict, List, Optional, Sequence, Set, Tuple

try:
  import endurance_audio_facts
except ImportError:  # Copied without its sibling file: the run still works.
  endurance_audio_facts = None
try:
  import endurance_media_metrics
except ImportError:
  endurance_media_metrics = None
try:
  import endurance_startup_phases
except ImportError:
  endurance_startup_phases = None

_TEST_FILTER = 'SbPlayerEnduranceTest.DISABLED_CreateDestroy'
_TEST_PACKAGE = 'org.chromium.native_test'
_TEST_ACTIVITY_PROCESS = f'{_TEST_PACKAGE}:test_process'
_REMOTE_DOWNLOAD_DIR = '/sdcard/Download'
_ANOMALY_MIN_INTERVAL_SEC = 5.0
_ANOMALY_MAX_SNAPSHOTS = 20
# Periodically capture `dumpsys media.metrics` during long runs so Android's
# ~2000-record ring buffer does not evict early video codec entries. Starts at
# 25 iterations and shrinks adaptively (down to 5) from the `Accepted` delta
# to target <= 1000 records between snapshots.
_MEDIA_METRICS_SNAPSHOT_EVERY = 25
_MEDIA_METRICS_MIN_SNAPSHOT_EVERY = 5
_MEDIA_METRICS_TARGET_RECORDS = 1000
_MEDIA_METRICS_ACCEPTED_RE = re.compile(r'\bAccepted:\s*(\d+)\b')
_UNRELATED_RUNNER_FAILURE_RE = re.compile(
    r'Background holder teardown failed|'
    r'start trigger timed out|'
    r'took longer than \d+ ms, stopping|'
    r'\bFATAL:|SIGSEGV|SIGABRT|Check failed|ASSERT_')
_GTEST_FAILED_ITERS_RE = re.compile(r'failed_iterations\s+Which is:\s*(\d+)')
# How long before the estimated end of a run its last package meminfo is
# taken; `dumpsys meminfo` itself takes a second or two.
_FINAL_MEMINFO_LEAD_SEC = 10.0
_POLL_INTERVAL_SEC = 0.5
_BOOT_TIMEOUT_SEC = 300.0
_BOOT_SETTLE_SEC = 3.0
_REBOOT_WAIT_POLL_SEC = 5.0
_UNAUTHORIZED_MAX_SEC = 10.0
_UNAUTHORIZED_MIN_POLLS = 3
_SPAWN_STAGGER_SEC = 2.1
_INPROC_SPAWN_LOCK = threading.Lock()
_DEFAULT_KEEP_AWAKE_INTERVAL_SEC = 240.0
_WAKEUP_MAX_ATTEMPTS = 2
# After a wakeup, the device counts as awake once two checks this far apart
# both find it awake and not showing a screensaver, within the timeout.
_WAKE_CHECK_INTERVAL_SEC = 1.0
_WAKE_SETTLE_TIMEOUT_SEC = 10.0
_DREAM_ACTIVITY_RE = re.compile(r'DreamActivity|\bdreams?\b')
_RESUMED_ACTIVITY_RE = re.compile(
    r'(?:topResumedActivity|mResumedActivity|ResumedActivity)\s*[=:]\s*(.+)')
_DEFAULT_PROC_SAMPLE_INTERVAL_SEC = 5.0
_LOGCAT_MODES = ('stream', 'dump')
_MAX_VIDEO_RESOLUTION_RE = re.compile(r'^[1-9]\d*x[1-9]\d*$')
# The feed model of the test; passed on only when set, so that a binary from
# before it existed still runs the other cells.
_FEED_OPTIONS = ('feed_first_write_delay_ms', 'feed_samples_per_write',
                 'feed_write_interval_ms')
_ABORT_PHASES = ('none', 'creating', 'initialized', 'preroll', 'seeking',
                 'cycle')
_CONCURRENT_MODES = ('none', 'holder', 'overlap')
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
# `(name, compiled_regex, scope)` for Sony mt5895 / Android MediaCodec field
# failure signatures. `scope` is `'test'` (test process when its PID is known),
# `'codec_or_test'` (test process or codec/decoder log lines), `'hex_error'`
# (requires codec/starboard context AND an error keyword, and excludes `va:` /
# `pa:` / `mma map` memory-address lines), or `'any'`.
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
_THREADTIME_LINE_RE = re.compile(
    r'^(\d\d-\d\d \d\d:\d\d:\d\d\.\d+)\s+(\d+)\s+(\d+)\s+[A-Z]\s+(.*)$')
_START_TEST_PROC_RE = re.compile(r'Start proc (\d+):' +
                                 re.escape(_TEST_ACTIVITY_PROCESS) + r'/')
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
                            re.escape(_TEST_ACTIVITY_PROCESS) + r'(?![\w:])' +
                            r'|(?:ActivityManager|am_kill)\b.*' +
                            re.escape(_TEST_ACTIVITY_PROCESS) + r'(?![\w:])' +
                            r'.*\b(?:low[ _-]?memory|lmk)\b)')
_DEFAULT_LOGCAT_BUFFER_SIZE = '16M'
_LOGCAT_BUFFER_SIZE_RE = re.compile(r'^[1-9]\d*[KM]?$')
_LOGCAT_MARKER_TAG = 'endurance_runner'
_LOGCAT_DUMP_TIMEOUT_SEC = 300.0
# `logcat -g` lines, in the format of Android 14 ("(4 MiB consumed, 7 MiB
# readable)"), Android 12/13 ("(4 MiB consumed)") and earlier ("(256Kb
# consumed)").
_LOGCAT_RING_RE = re.compile(
    r'^(\w+): ring buffer is (\d+(?:\.\d+)?) ?([KMG]i?)?[Bb]'
    r'(?: \((\d+(?:\.\d+)?) ?([KMG]i?)?[Bb] consumed(?:,[^)]*)?\))?',
    re.MULTILINE)
_ENDURANCE_ITERATION_LINE_RE = re.compile(r'Endurance iteration (\d+)\b')
# Logged by the test before its first iteration.
_ENDURANCE_START_LINE = 'Endurance experimental features:'
_LOG_BUFFER_FULL_SHARE = 0.9
# One display of `dumpsys display`, and its deviceProductInfo field, whose
# value nests one level of braces (the manufacture date).
_DISPLAY_DEVICE_INFO_RE = re.compile(r'^\s*DisplayDeviceInfo\{"([^"]*)"(.*)$',
                                     re.MULTILINE)
_DEVICE_PRODUCT_INFO_RE = re.compile(
    r'deviceProductInfo[ =](null|DeviceProductInfo\{(?:[^{}]|\{[^{}]*\})*\})')
_PRODUCT_NAME_RE = re.compile(r'\bname=([^,}]*)')
_DEFAULT_CLK_TCK = 100
# `ps` invocations to try, as (listing for proc_list.txt, listing taken with
# every sample) pairs: toybox (Android 8+), then the older toolbox.
_PS_COMMANDS = (('ps -A -o PID,NAME,ARGS', 'ps -A -o PID,NAME'), ('ps', 'ps'))
_USER_ACTIVITY_RE = re.compile(
    r'\b[mM]?[lL]astUserActivityTime(NoChangeLights)?=(\d+)'
    r'(?:\s*\((?:(\d+)\s*ms ago|(now))\))?')
# Which processes ProcessSampler samples, as (role, pattern) pairs matched
# against the name of every process `ps` lists (not its arguments, or a
# `dumpsys media.codec` would count as a codec service); the first matching
# pair wins. Video decoding runs in the 'codec' processes, whose names
# differ per device and Android release (for example media.codec for OMX,
# media.swcodec for software Codec2 and a vendor *.media.c2@1.x-service for
# hardware Codec2). Add a pattern here if proc_list.txt of a bundle shows a
# codec service that none of these match.
_PROC_ROLE_PATTERNS = (
    ('test', re.compile(re.escape(f'{_TEST_PACKAGE}:test_process'))),
    ('codec',
     re.compile(
         r'media\.codec|mediacodec|media\.swcodec|media\.c2|media\.omx|omx@|'
         r'\.c2@|codec2', re.IGNORECASE)),
    ('media',
     re.compile(
         r'mediaserver|media\.extractor|audioserver|surfaceflinger|'
         r'graphics\.composer|hardware\.audio', re.IGNORECASE)),
)
_PROC_SAMPLE_COLUMNS = (
    'host_epoch_ms',
    'device_epoch_s',
    'device_uptime_s',
    'pid',
    'role',
    'name',
    'utime_ticks',
    'stime_ticks',
    'cpu_ms',
    'rss_kb',
    'start_uptime_s',
)
_SYS_SAMPLE_COLUMNS = (
    'host_epoch_ms',
    'device_epoch_s',
    'device_uptime_s',
    'cpu_total_ticks',
    'cpu_idle_ticks',
    'mem_total_kb',
    'mem_free_kb',
    'mem_available_kb',
    'cached_kb',
    'swap_free_kb',
)
_LATENCY_COLUMNS = (
    ('create_to_presenting_ms', 'presenting_slow'),
    ('destroy_ms', 'destroy_slow'),
    ('prev_overlap_destroy_ms', 'overlap_destroy_slow'),
    ('seek_max_ms', 'seek_slow'),
)


def _iso_utc_now() -> str:
  return datetime.datetime.now(
      datetime.timezone.utc).isoformat(timespec='milliseconds')


def _sanitize_token(text: str) -> str:
  cleaned = re.sub(r'[^a-zA-Z0-9_]+', '_', text.strip()).strip('_').lower()
  return cleaned or 'unknown'


def _parse_stop_packages(raw_values: Sequence[str]) -> List[str]:
  """Flattens repeatable/comma-separated --stop-package values."""
  packages: List[str] = []
  seen = set()
  for raw in raw_values:
    for entry in raw.split(','):
      pkg = entry.strip()
      if pkg and pkg not in seen:
        seen.add(pkg)
        packages.append(pkg)
  return packages


def _resolve_runner_path(runner_arg: str) -> Tuple[str, str]:
  """Resolves the gtest runner path and working directory."""
  candidate = os.path.abspath(runner_arg)
  if os.path.isfile(candidate):
    return candidate, os.getcwd()

  repo_root = os.path.abspath(
      os.path.join(os.path.dirname(__file__), '..', '..', '..'))
  repo_candidate = os.path.abspath(os.path.join(repo_root, runner_arg))
  if os.path.isfile(repo_candidate):
    return repo_candidate, repo_root

  raise FileNotFoundError(f'Runner binary not found: {runner_arg}')


class AdbClient:
  """Thin helper around `adb -s <serial>` subprocess calls."""

  def __init__(self, adb_bin: str, serial: str):
    self.adb_bin = adb_bin
    self.serial = serial

  def base_cmd(self) -> List[str]:
    return [self.adb_bin, '-s', self.serial]

  def run(
      self,
      args: Sequence[str],
      timeout: float = 30.0,
      check: bool = False,
  ) -> subprocess.CompletedProcess:
    """Runs an adb subcommand and captures raw bytes."""
    return subprocess.run(
        self.base_cmd() + list(args),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
        check=check,
    )

  def shell_text(self, command: str, timeout: float = 30.0) -> Tuple[int, str]:
    """Runs `adb shell` and returns `(returncode, stripped_stdout)`."""
    proc = self.run(['shell', command], timeout=timeout, check=False)
    return proc.returncode, proc.stdout.decode(
        'utf-8', errors='replace').strip()

  def get_prop(self, name: str) -> str:
    rc, out = self.shell_text(f'getprop {shlex.quote(name)}', timeout=10.0)
    return out if rc == 0 else ''

  def get_boot_id(self) -> str:
    rc, out = self.shell_text(
        'cat /proc/sys/kernel/random/boot_id', timeout=10.0)
    return out if rc == 0 else ''

  def get_device_state(self, timeout: float = 10.0) -> str:
    """Returns this serial's state from `adb devices` (or `'missing'`)."""
    proc = subprocess.run(
        [self.adb_bin, 'devices'],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=timeout,
        check=False,
    )
    if proc.returncode != 0:
      err = proc.stderr.decode('utf-8', errors='replace').strip()
      raise RuntimeError(f'`adb devices` failed (rc={proc.returncode}): {err}')
    stdout = proc.stdout.decode('utf-8', errors='replace')
    for raw_line in stdout.splitlines():
      line = raw_line.strip()
      if not line or line.startswith('List of devices') or line.startswith('*'):
        continue
      parts = line.split()
      if len(parts) >= 2 and parts[0] == self.serial:
        return parts[1]
    return 'missing'

  def dump_to_file(
      self,
      dest_path: str,
      commands: Sequence[Sequence[str]],
      timeout: float = 30.0,
  ) -> None:
    """Writes one or more `adb exec-out` command outputs into `dest_path`."""
    chunks: List[bytes] = []
    for index, cmd in enumerate(commands):
      if index > 0:
        chunks.append(b'\n' + (b'=' * 72) + b'\n')
      try:
        proc = self.run(['exec-out'] + list(cmd), timeout=timeout, check=False)
        chunks.append(proc.stdout)
        if proc.returncode != 0 and proc.stderr:
          chunks.append(b'\n[stderr]\n' + proc.stderr)
      except (OSError, subprocess.SubprocessError) as exc:
        chunks.append(f'[capture failed: {exc}]\n'.encode('utf-8'))
    with open(dest_path, 'wb') as out_file:
      for chunk in chunks:
        out_file.write(chunk)


def _format_adb_state_error(serial: str, state: str) -> str:
  """Formats an actionable error message for a non-`'device'` adb state."""
  if state == 'unauthorized':
    return (f"Device {serial} has adb state='unauthorized'. Accept the "
            "'Allow USB debugging?' prompt on the device (with "
            "'Always allow from this computer' checked), or run without "
            '--reboot-before if authorization does not persist across reboots.')
  if state == 'missing':
    return (
        f"Device {serial} not found in `adb devices` (adb state='missing'). "
        'Check USB/network connection and serial.')
  return (f'Device {serial} is not ready in `adb devices` '
          f"(adb state={state!r}; expected 'device').")


def _reboot_and_wait(
    adb: AdbClient,
    abort_check: Optional[Callable[[], bool]] = None,
) -> Tuple[str, str]:
  """Reboots the device and blocks until Android services and storage boot."""
  pre_boot_id = adb.get_boot_id()
  print(f'[endurance] Rebooting device {adb.serial} (boot_id={pre_boot_id})...')
  adb.run(['reboot'], timeout=30.0, check=True)
  # Brief pause so adbd tears down before polling state.
  time.sleep(2.0)

  deadline = time.monotonic() + _BOOT_TIMEOUT_SEC
  post_boot_id = ''
  unauthorized_since: Optional[float] = None
  unauthorized_polls = 0
  while time.monotonic() < deadline:
    if abort_check is not None and abort_check():
      return pre_boot_id, ''
    remaining = max(1.0, deadline - time.monotonic())
    try:
      state = adb.get_device_state(timeout=min(10.0, remaining))
      if state == 'unauthorized':
        now_mono = time.monotonic()
        if unauthorized_since is None:
          unauthorized_since = now_mono
        unauthorized_polls += 1
        if ((now_mono - unauthorized_since) >= _UNAUTHORIZED_MAX_SEC and
            unauthorized_polls >= _UNAUTHORIZED_MIN_POLLS):
          raise RuntimeError(_format_adb_state_error(adb.serial, state))
        time.sleep(1.0)
        continue

      unauthorized_since = None
      unauthorized_polls = 0
      if state != 'device':
        adb.run(
            ['wait-for-device'],
            timeout=min(_REBOOT_WAIT_POLL_SEC, remaining),
            check=False,
        )
        if adb.get_device_state(timeout=10.0) != 'device':
          continue

      cur_boot_id = adb.get_boot_id()
      if pre_boot_id and cur_boot_id == pre_boot_id:
        time.sleep(1.0)
        continue
      boot_done = (
          adb.get_prop('sys.boot_completed') == '1' or
          adb.get_prop('dev.bootcomplete') == '1')
      if not boot_done:
        time.sleep(1.0)
        continue
      pm_rc, pm_out = adb.shell_text('pm path android', timeout=15.0)
      if pm_rc != 0 or 'package:' not in pm_out:
        time.sleep(1.0)
        continue
      dl_rc, _ = adb.shell_text(
          f'mkdir -p {_REMOTE_DOWNLOAD_DIR} && test -d {_REMOTE_DOWNLOAD_DIR}',
          timeout=15.0,
      )
      if dl_rc != 0:
        time.sleep(1.0)
        continue
      post_boot_id = cur_boot_id
      break
    except (OSError, subprocess.SubprocessError):
      time.sleep(1.0)
  else:
    raise TimeoutError(f'Device {adb.serial} did not finish booting within '
                       f'{_BOOT_TIMEOUT_SEC}s')

  time.sleep(_BOOT_SETTLE_SEC)
  print(f'[endurance] Device {adb.serial} booted (boot_id={post_boot_id}).')
  return pre_boot_id, post_boot_id


def _prepare_external_storage(
    adb: AdbClient,
    sdk_int: int,
    temp_dir: str,
) -> Optional[str]:
  """Ensures /sdcard/Download access and returns an adb shim path if needed.

  On some Android 11+ (API 30+) builds, $EXTERNAL_STORAGE in `adb shell` is set
  to `/mnt/sdcard`. Chromium's `devil` runner reads $EXTERNAL_STORAGE and passes
  `/mnt/sdcard/Download/...` to the test process, which SELinux blocks for
  `untrusted_app` even when `/sdcard/Download` is accessible. When that mismatch
  is detected, a lightweight `--adb-path` wrapper normalizes `devil`'s storage
  probe to `/sdcard` while forwarding all other adb arguments unchanged.
  """
  dl_rc, dl_out = adb.shell_text(
      f'mkdir -p {_REMOTE_DOWNLOAD_DIR} && test -d {_REMOTE_DOWNLOAD_DIR}',
      timeout=15.0,
  )
  if dl_rc != 0:
    raise RuntimeError(
        f'Failed to prepare {_REMOTE_DOWNLOAD_DIR} on {adb.serial}: {dl_out}')
  if sdk_int >= 30:
    pm_rc, pm_out = adb.shell_text(f'pm path {_TEST_PACKAGE}', timeout=10.0)
    if pm_rc == 0 and 'package:' in pm_out:
      adb.shell_text(
          f'appops set {_TEST_PACKAGE} MANAGE_EXTERNAL_STORAGE allow',
          timeout=10.0,
      )

  _, ext_storage = adb.shell_text('echo $EXTERNAL_STORAGE', timeout=10.0)
  sdcard_rc, _ = adb.shell_text('test -d /sdcard', timeout=10.0)
  if sdk_int >= 30 and ext_storage != '/sdcard' and sdcard_rc == 0:
    adb.shell_text('rm -f /data/local/tmp/cache_token', timeout=10.0)
    shim_path = os.path.join(temp_dir, 'adb_sdcard_shim.py')
    shim_source = (
        '#!/usr/bin/env python3\n'
        'import os\n'
        'import sys\n'
        f'REAL_ADB = {adb.adb_bin!r}\n'
        'PROBE = \'echo $EXTERNAL_STORAGE;\'\n'
        'args = [REAL_ADB] + [\n'
        '    a.replace(PROBE, \'echo /sdcard;\') if PROBE in a else a\n'
        '    for a in sys.argv[1:]\n'
        ']\n'
        'os.execv(REAL_ADB, args)\n')
    with open(shim_path, 'w', encoding='utf-8') as shim_file:
      shim_file.write(shim_source)
    os.chmod(shim_path, 0o755)
    return shim_path
  return None


def _read_media_metrics_accepted(path: str) -> Optional[int]:
  """Reads `Accepted: <N>` from the header of a `dumpsys media.metrics` file."""
  try:
    with open(path, 'r', encoding='utf-8', errors='replace') as dump_file:
      head = dump_file.read(4096)
  except OSError:
    return None
  match = _MEDIA_METRICS_ACCEPTED_RE.search(head)
  return int(match.group(1)) if match else None


class CsvMonitor:
  """Polls the growing on-device CSV and captures periodic/anomaly dumpsys."""

  def __init__(
      self,
      *,
      adb: AdbClient,
      remote_csv_path: str,
      dumpsys_dir: str,
      snapshot_every: int,
      anomaly_ms: float,
      on_row: Optional[Callable[[Dict[str, str]], None]] = None,
      iterations: Optional[int] = None,
      initial_media_metrics_accepted: Optional[int] = None,
  ):
    self._adb = adb
    self._remote_csv_path = remote_csv_path
    self._dumpsys_dir = dumpsys_dir
    self._snapshot_every = snapshot_every
    self._anomaly_ms = anomaly_ms
    self._on_row = on_row
    self._iterations = iterations
    # (iteration, start_epoch_ms) of the first row seen, to estimate how long
    # an iteration takes.
    self._first_row: Optional[Tuple[int, float]] = None
    self.final_meminfo_iteration: Optional[int] = None
    # dumpsys services this device does not have, for the manifest.
    self.unavailable_services: List[str] = []

    self._byte_offset = 0
    self._fieldnames: Optional[List[str]] = None
    self._captured_periodic: Set[int] = set()
    self._captured_media_metrics: Set[int] = set()
    self._next_media_metrics_iter = _MEDIA_METRICS_SNAPSHOT_EVERY
    self._last_media_metrics_iter = 0
    self._last_media_metrics_accepted = initial_media_metrics_accepted
    self.media_metrics_snapshot_iterations: List[int] = []
    self._anomaly_iterations: Set[int] = set()
    self._captured_anomalies: Set[Tuple[int, str]] = set()
    self.periodic_iterations: List[int] = []
    self.anomaly_row_count = 0
    self.anomaly_snapshots: List[Dict[str, Any]] = []
    self._last_anomaly_mono: Optional[float] = None

    self._stop_event = threading.Event()
    self._lock = threading.Lock()
    self._thread = threading.Thread(target=self._run_loop, daemon=True)

  def start(self) -> None:
    self._thread.start()

  def stop(self) -> None:
    self._stop_event.set()
    self._thread.join(timeout=30.0)

  def _run_loop(self) -> None:
    while not self._stop_event.is_set():
      self.poll_once()
      self._stop_event.wait(_POLL_INTERVAL_SEC)

  def poll_once(self) -> None:
    """Reads newly completed remote CSV lines and triggers snapshots."""
    with self._lock:
      start_byte = self._byte_offset + 1
      cmd = (f'tail -c +{start_byte} {shlex.quote(self._remote_csv_path)}'
             ' 2>/dev/null')
      try:
        proc = self._adb.run(['exec-out', cmd], timeout=15.0, check=False)
      except (OSError, subprocess.SubprocessError):
        return
      if proc.returncode != 0 or not proc.stdout:
        return

      last_newline = proc.stdout.rfind(b'\n')
      if last_newline < 0:
        return
      complete = proc.stdout[:last_newline + 1]
      self._byte_offset += len(complete)

      for raw_line in complete.decode('utf-8', errors='replace').splitlines():
        line = raw_line.strip()
        if not line or line.startswith('#'):
          continue
        if self._fieldnames is None:
          self._fieldnames = next(csv.reader([line]))
          continue
        parsed = next(csv.DictReader([line], fieldnames=self._fieldnames))
        self._handle_row(parsed)

  def _dump_service(self, filename: str, service: str) -> bool:
    """Saves `dumpsys <service>` to `filename`, unless there is no such service.

    Where the codec service is not registered under that name, dumpsys only
    prints "Can't find service"; that is recorded once in
    `unavailable_services` instead of being saved as if it were a snapshot.
    """
    if service in self.unavailable_services:
      return False
    path = os.path.join(self._dumpsys_dir, filename)
    self._adb.dump_to_file(path, [['dumpsys', service]], timeout=15.0)
    try:
      with open(path, 'rb') as dump_file:
        head = dump_file.read(256)
    except OSError:
      return False
    if b"Can't find service" not in head:
      return True
    self.unavailable_services.append(service)
    try:
      os.remove(path)
    except OSError:
      pass
    return False

  def _detect_anomaly(self, row: Dict[str, str]) -> Optional[str]:
    """Returns a short reason tag if `row` is an error or latency outlier."""
    status = (row.get('status') or '').strip()
    if status and status != 'ok' and status not in EXPECTED_STRESS_STATUSES:
      return _sanitize_token(status)
    if self._anomaly_ms > 0:
      for column, label in _LATENCY_COLUMNS:
        raw_val = (row.get(column) or '').strip()
        if not raw_val:
          continue
        try:
          if float(raw_val) >= self._anomaly_ms:
            return label
        except ValueError:
          continue
    return None

  def _handle_row(self, row: Dict[str, str]) -> None:
    """Processes one parsed CSV row for anomaly and periodic triggers."""
    try:
      iter_idx = int((row.get('iteration') or '').strip())
    except ValueError:
      return
    status = (row.get('status') or '').strip()
    if self._on_row is not None:
      self._on_row(row)

    reason = self._detect_anomaly(row)
    if reason is not None:
      if iter_idx not in self._anomaly_iterations:
        self._anomaly_iterations.add(iter_idx)
        self.anomaly_row_count += 1
      anomaly_key = (iter_idx, reason)
      now_mono = time.monotonic()
      allow_snapshot = (
          anomaly_key not in self._captured_anomalies and
          (len(self.anomaly_snapshots) == 0 or
           (len(self.anomaly_snapshots) < _ANOMALY_MAX_SNAPSHOTS and
            self._last_anomaly_mono is not None and
            (now_mono - self._last_anomaly_mono) >= _ANOMALY_MIN_INTERVAL_SEC)))
      if allow_snapshot:
        self._captured_anomalies.add(anomaly_key)
        self._last_anomaly_mono = now_mono
        prefix = f'anomaly_iter_{iter_idx:05d}_{reason}'
        snapshot_files = [
            filename for filename, service in (
                (f'{prefix}_codec.txt', 'media.codec'),
                (f'{prefix}_resource_manager.txt', 'media.resource_manager'),
            ) if self._dump_service(filename, service)
        ]
        self.anomaly_snapshots.append({
            'iteration': iter_idx,
            'status': status,
            'reason': reason,
            'files': snapshot_files,
        })

    completed_count = iter_idx + 1
    is_interim_hang = status.endswith('_hung')
    if (self._snapshot_every > 0 and not is_interim_hang and
        completed_count % self._snapshot_every == 0 and
        completed_count not in self._captured_periodic):
      self._captured_periodic.add(completed_count)
      self.periodic_iterations.append(completed_count)
      prefix = f'iter_{completed_count:05d}'
      self._dump_service(f'{prefix}_codec.txt', 'media.codec')
      self._dump_service(f'{prefix}_resource_manager.txt',
                         'media.resource_manager')
      # After the last row the test process exits, and its meminfo would be
      # empty; _final_meminfo() takes that one earlier.
      if self._iterations is None or completed_count < self._iterations:
        self._dump_meminfo(completed_count)

    if self._snapshot_every > 0 and not is_interim_hang:
      self._final_meminfo(row, iter_idx)

    if (not is_interim_hang and
        completed_count >= self._next_media_metrics_iter and
        completed_count not in self._captured_media_metrics):
      self._captured_media_metrics.add(completed_count)
      filename = f'iter_{completed_count:05d}_media_metrics.txt'
      next_step = _MEDIA_METRICS_SNAPSHOT_EVERY
      if self._dump_service(filename, 'media.metrics'):
        self.media_metrics_snapshot_iterations.append(completed_count)
        accepted = _read_media_metrics_accepted(
            os.path.join(self._dumpsys_dir, filename))
        if (accepted is not None and
            self._last_media_metrics_accepted is not None):
          delta_accepted = accepted - self._last_media_metrics_accepted
          delta_iters = completed_count - self._last_media_metrics_iter
          if delta_accepted > 0 and delta_iters > 0:
            per_iter = delta_accepted / float(delta_iters)
            next_step = max(
                _MEDIA_METRICS_MIN_SNAPSHOT_EVERY,
                min(_MEDIA_METRICS_SNAPSHOT_EVERY,
                    int(_MEDIA_METRICS_TARGET_RECORDS / per_iter)))
        if accepted is not None:
          self._last_media_metrics_accepted = accepted
          self._last_media_metrics_iter = completed_count
      self._next_media_metrics_iter = completed_count + next_step

  def _dump_meminfo(self, completed_count: int) -> None:
    self._adb.dump_to_file(
        os.path.join(self._dumpsys_dir,
                     f'iter_{completed_count:05d}_meminfo_pkg.txt'),
        [['dumpsys', 'meminfo', _TEST_ACTIVITY_PROCESS]],
        timeout=15.0,
    )

  def _final_meminfo(self, row: Dict[str, str], iter_idx: int) -> None:
    """Takes the last package meminfo while the test process still runs.

    The periodic one that falls on the last row comes too late. This one is
    taken once: at the first row from which the rest of the run is estimated
    to last no more than _FINAL_MEMINFO_LEAD_SEC, and at the second-to-last
    row at the latest.
    """
    if self._iterations is None or self.final_meminfo_iteration is not None:
      return
    completed_count = iter_idx + 1
    remaining = self._iterations - completed_count
    if remaining < 1:
      return
    try:
      start_epoch_ms = float((row.get('start_epoch_ms') or '').strip())
    except ValueError:
      start_epoch_ms = None
    remaining_sec: Optional[float] = None
    if start_epoch_ms is not None:
      if self._first_row is None:
        self._first_row = (iter_idx, start_epoch_ms)
      elif iter_idx > self._first_row[0]:
        per_iteration_ms = ((start_epoch_ms - self._first_row[1]) /
                            (iter_idx - self._first_row[0]))
        remaining_sec = remaining * per_iteration_ms / 1000.0
    if remaining > 1 and (remaining_sec is None or
                          remaining_sec > _FINAL_MEMINFO_LEAD_SEC):
      return
    self.final_meminfo_iteration = completed_count
    if completed_count not in self._captured_periodic:
      self._dump_meminfo(completed_count)


def parse_logcat_buffers(text: str) -> Dict[str, Dict[str, Optional[int]]]:
  """Returns the size and fill of each log buffer from `logcat -g` output."""
  units = {'': 1, 'K': 1024, 'M': 1024**2, 'G': 1024**3}

  def _bytes(number: Optional[str], unit: Optional[str]) -> Optional[int]:
    if number is None:
      return None
    return int(float(number) * units[(unit or '')[:1]])

  return {
      match.group(1): {
          'size_bytes': _bytes(match.group(2), match.group(3)),
          'consumed_bytes': _bytes(match.group(4), match.group(5)),
      } for match in _LOGCAT_RING_RE.finditer(text)
  }


def check_logcat_capture(
    logcat_path: str,
    row_count: int,
    end_marker: Optional[str],
    buffer_at_end: Optional[Dict[str, Optional[int]]] = None,
) -> Dict[str, Any]:
  """Says whether logcat.txt covers the whole test.

  The test logs one line before its first iteration (`Endurance experimental
  features:`) and one `Endurance iteration N` line at the end of each
  iteration, and the runner logs `end_marker` after the test. `head_lost` is
  True if the line from before the first iteration or the line of iteration
  0 is missing (in dump mode: the log buffer wrapped), or if `buffer_at_end`,
  the size and fill of the `main` buffer read before a dump, shows it at
  least _LOG_BUFFER_FULL_SHARE full: logd keeps a buffer that has wrapped
  about full, and on some releases it drops the lines of the noisiest
  process first, not the oldest, so the start line can survive a wrap.
  `tail_lost` is True if the last CSV row's line or the end marker is missing
  (in stream mode: the stream died). logd also drops single lines under load,
  so a True here needs a look at the file before it is believed. Each is None
  when it cannot be told (no CSV rows, no marker).
  """
  result: Dict[str, Any] = {
      'bytes': None,
      'lines': 0,
      'iteration_lines': 0,
      'first_iteration_logged': None,
      'last_iteration_logged': None,
      'end_marker_found': None,
      'start_line_found': False,
      'buffer_full_at_end': None,
      'head_lost': None,
      'tail_lost': None,
      'complete': None,
  }
  try:
    result['bytes'] = os.path.getsize(logcat_path)
    marker_found = False
    with open(logcat_path, 'r', encoding='utf-8', errors='replace') as log_file:
      for line in log_file:
        result['lines'] += 1
        if end_marker and end_marker in line:
          marker_found = True
          continue
        if 'Endurance ' not in line:
          continue
        if _ENDURANCE_START_LINE in line:
          result['start_line_found'] = True
          continue
        match = _ENDURANCE_ITERATION_LINE_RE.search(line)
        if not match:
          continue
        iteration = int(match.group(1))
        result['iteration_lines'] += 1
        if (result['first_iteration_logged'] is None or
            iteration < result['first_iteration_logged']):
          result['first_iteration_logged'] = iteration
        if (result['last_iteration_logged'] is None or
            iteration > result['last_iteration_logged']):
          result['last_iteration_logged'] = iteration
  except OSError:
    return result
  if end_marker:
    result['end_marker_found'] = marker_found
  if buffer_at_end and buffer_at_end.get('size_bytes'):
    result['buffer_full_at_end'] = ((buffer_at_end.get('consumed_bytes') or
                                     0) >= _LOG_BUFFER_FULL_SHARE *
                                    buffer_at_end['size_bytes'])
  if row_count > 0:
    result['head_lost'] = (
        result['first_iteration_logged'] != 0 or
        not result['start_line_found'] or bool(result['buffer_full_at_end']))
    last = result['last_iteration_logged']
    result['tail_lost'] = (
        last is None or last < row_count - 1 or
        (end_marker is not None and not marker_found))
  elif end_marker:
    result['tail_lost'] = not marker_found
  if result['head_lost'] is not None and result['tail_lost'] is not None:
    result['complete'] = not result['head_lost'] and not result['tail_lost']
  return result


def parse_hdmi_sink(text: str) -> Dict[str, Any]:
  """Returns what `dumpsys display` says about the sink of the first display.

  `line` is the deviceProductInfo field as printed ("null" when the device
  has read no EDID, which is what an unplugged or powered-off sink looks
  like on most devices), `name` the product name in it, and `state` the
  display state (ON, OFF) when printed. `readable` is False if the output has
  no such field at all.
  """
  result: Dict[str, Any] = {
      'readable': False,
      'display': None,
      'line': None,
      'name': None,
      'state': None,
  }
  display = _DISPLAY_DEVICE_INFO_RE.search(text)
  scope = display.group(2) if display else text
  if display:
    result['display'] = display.group(1)
    state = re.search(r'\bstate (\w+)', scope)
    result['state'] = state.group(1) if state else None
  info = _DEVICE_PRODUCT_INFO_RE.search(scope)
  if not info:
    return result
  result['readable'] = True
  result['line'] = info.group(1)[:300]
  if info.group(1) != 'null':
    name = _PRODUCT_NAME_RE.search(info.group(1))
    result['name'] = name.group(1).strip() if name else None
  return result


def read_device_state(
    device_info: Dict[str, Any],
    wakefulness: Dict[str, Any],
    display_path: str,
) -> Dict[str, Any]:
  """Collects, for manifest.json, the state the device was in before the run.

  Everything is taken from what the preflight already read; the HDMI sink
  comes from the `dumpsys display` output saved as display.txt.
  """
  try:
    with open(display_path, 'r', encoding='utf-8', errors='replace') as dump:
      hdmi_sink = parse_hdmi_sink(dump.read())
  except OSError:
    hdmi_sink = parse_hdmi_sink('')
  return {
      'boot_id': device_info.get('boot_id') or None,
      'wakefulness': wakefulness.get('after_preflight'),
      'resumed_activity': wakefulness.get('resumed_activity_after_preflight'),
      'hdmi_sink': hdmi_sink,
  }


def _adb_quiet(adb: AdbClient,
               args: Sequence[str],
               timeout: float = 15.0) -> Tuple[Optional[int], str]:
  """Runs an adb command; `(None, '')` if it could not be run."""
  try:
    proc = adb.run(list(args), timeout=timeout, check=False)
  except (OSError, subprocess.SubprocessError):
    return None, ''
  return proc.returncode, proc.stdout.decode('utf-8', errors='replace')


def dump_logcat(adb: AdbClient, logcat_file: Any) -> Dict[str, Any]:
  """Writes the device's log buffers to `logcat_file` (`logcat -d`)."""
  try:
    proc = subprocess.run(
        adb.base_cmd() + ['logcat', '-d', '-v', 'threadtime'],
        stdout=logcat_file,
        stderr=subprocess.STDOUT,
        timeout=_LOGCAT_DUMP_TIMEOUT_SEC,
        check=False,
    )
    logcat_file.flush()
  except (OSError, subprocess.SubprocessError) as exc:
    return {'dump_return_code': None, 'dump_error': str(exc)}
  return {'dump_return_code': proc.returncode, 'dump_error': None}


def collect_audio_sink_facts(bundle_dir: str) -> Dict[str, Any]:
  """Extracts the audio sink facts of logcat.txt into audio_sink.json."""
  if endurance_audio_facts is None:
    return {'available': False, 'reason': 'endurance_audio_facts.py not found'}
  try:
    facts = endurance_audio_facts.extract_from_file(
        os.path.join(bundle_dir, 'logcat.txt'))
  except OSError as exc:
    return {'available': False, 'reason': f'logcat.txt unreadable: {exc}'}
  except Exception as exc:  # pylint: disable=broad-except
    err_str = f'{type(exc).__name__}: {exc}'
    return {
        'available': False,
        'reason': f'audio sink extraction failed: {err_str}',
        'error': err_str,
    }
  facts['available'] = True
  try:
    with open(
        os.path.join(bundle_dir, 'audio_sink.json'), 'w',
        encoding='utf-8') as facts_file:
      json.dump(facts, facts_file, indent=2, allow_nan=False)
      facts_file.write('\n')
  except OSError:
    pass
  return facts


def collect_media_metrics_facts(
    bundle_dir: str,
    *,
    target_uid: Optional[int],
    min_presented_ratio: float,
    concurrent_mode: str,
    output_mode: str,
) -> Dict[str, Any]:
  """Enriches `results.csv` from `dumpsys media.metrics`, never raising."""
  if endurance_media_metrics is None:
    return {
        'available': False,
        'csv_enriched': False,
        'reason': 'endurance_media_metrics.py not found',
    }
  try:
    return endurance_media_metrics.collect_bundle_media_metrics(
        bundle_dir,
        target_uid=target_uid,
        min_presented_ratio=min_presented_ratio,
        concurrent_mode=concurrent_mode,
        output_mode=output_mode,
        write_csv=True,
    )
  except Exception as exc:  # pylint: disable=broad-except
    err_str = f'{type(exc).__name__}: {exc}'
    print(
        f'[endurance] Warning: media.metrics enrichment failed: {err_str}',
        file=sys.stderr)
    return {
        'available': False,
        'csv_enriched': False,
        'reason': f'media.metrics enrichment failed: {err_str}',
        'error': err_str,
    }


def _has_unrelated_runner_failure(
    runner_log_path: str,
    recovered_ok_count: int,
) -> bool:
  """Returns True if `runner.log` shows a failure beyond recovered stalls."""
  if not os.path.isfile(runner_log_path):
    return False
  try:
    with open(
        runner_log_path, 'r', encoding='utf-8', errors='replace') as log_file:
      text = log_file.read()
  except OSError:
    return True
  if _UNRELATED_RUNNER_FAILURE_RE.search(text):
    return True
  for match in _GTEST_FAILED_ITERS_RE.finditer(text):
    if int(match.group(1)) > recovered_ok_count:
      return True
  return False


def collect_startup_phases(bundle_dir: str) -> Dict[str, Any]:
  """Extracts the startup phases of logcat.txt into startup_phases.csv.

  Returns their summary over the players of iterations >= 1, for the manifest.
  """
  if endurance_startup_phases is None:
    return {
        'available': False,
        'reason': 'endurance_startup_phases.py not found'
    }
  try:
    players = endurance_startup_phases.extract_from_file(
        os.path.join(bundle_dir, 'logcat.txt'))
    try:
      with open(
          os.path.join(bundle_dir, 'startup_phases.csv'),
          'w',
          encoding='utf-8',
          newline='') as phases_file:
        endurance_startup_phases.write_csv(players, phases_file)
    except OSError:
      pass
    summary = endurance_startup_phases.summarize_players(players)
  except OSError as exc:
    return {'available': False, 'reason': f'logcat.txt unreadable: {exc}'}
  except Exception as exc:  # pylint: disable=broad-except
    err_str = f'{type(exc).__name__}: {exc}'
    return {
        'available': False,
        'reason': f'startup phase extraction failed: {err_str}',
        'error': err_str,
    }
  summary['available'] = True
  return summary


# Log lines that tell which SbPlayer implementation created a player: the
# ExoPlayer based one logs the first two, the default one the third.
_EXOPLAYER_LIBRARY_INIT_MARKER = 'ExoPlayerImpl: Init'
_EXOPLAYER_BRIDGE_CREATED_MARKER = 'New instance of ExoPlayerBridge is created'
_DEFAULT_PLAYER_MARKER = 'video_decoder_poll_interval'
_EXOPLAYER_RELEASE_TIMEOUT_MARKER = 'ExoPlayer release timed out'
_LOGCAT_UNEXPECTED_EOF_MARKER = 'logcat: Unexpected EOF!'


def count_player_implementation_lines(logcat_path: str) -> Dict[str, Any]:
  """Counts the logcat lines that show which SbPlayer implementation ran.

  Only lines of the test process are counted (logcat covers the whole device,
  and other apps use ExoPlayer too), unless the test process cannot be told
  from the log. logcat can lose lines, so the counts are a lower bound; a run
  meant for one implementation is suspect when the other implementation's
  count is not zero.
  """
  counts = {
      'available': False,
      'exoplayer_library_init_lines': 0,
      'exoplayer_bridge_created_lines': 0,
      'default_player_lines': 0,
      'exoplayer_release_timeout_lines': 0,
      'logcat_unexpected_eof': False,
  }
  if not os.path.isfile(logcat_path):
    return counts
  markers = (
      ('exoplayer_library_init_lines', _EXOPLAYER_LIBRARY_INIT_MARKER),
      ('exoplayer_bridge_created_lines', _EXOPLAYER_BRIDGE_CREATED_MARKER),
      ('default_player_lines', _DEFAULT_PLAYER_MARKER),
      ('exoplayer_release_timeout_lines', _EXOPLAYER_RELEASE_TIMEOUT_MARKER),
  )
  test_pids: Set[int] = set()
  # (pid or None, key) of every marker line, filtered once the pids are known.
  hits: List[Tuple[Optional[int], str]] = []
  try:
    with open(logcat_path, 'r', encoding='utf-8', errors='replace') as log_file:
      for line in log_file:
        if _LOGCAT_UNEXPECTED_EOF_MARKER in line:
          # Written by adb itself, possibly at the end of a cut-off line.
          counts['logcat_unexpected_eof'] = True
        parsed = _THREADTIME_LINE_RE.match(line.rstrip('\r\n'))
        pid: Optional[int] = int(parsed.group(2)) if parsed else None
        if parsed:
          message = parsed.group(4)
          started = _START_TEST_PROC_RE.search(message)
          if started:
            test_pids.add(int(started.group(1)))
          if 'player_endurance_test.cc' in message and pid is not None:
            test_pids.add(pid)
        for key, marker in markers:
          if marker in line:
            hits.append((pid, key))
  except OSError:
    return counts
  for pid, key in hits:
    if not test_pids or pid is None or pid in test_pids:
      counts[key] += 1
  counts['available'] = True
  return counts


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
        parsed = _THREADTIME_LINE_RE.match(line)
        if parsed:
          pid: Optional[int] = int(parsed.group(2))
          message = parsed.group(4)
          if message.startswith(f'{_LOGCAT_MARKER_TAG}:'):
            continue
          started = _START_TEST_PROC_RE.search(message)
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


def parse_exit_info(
    text: str,
    *,
    package: str = _TEST_PACKAGE,
) -> List[Dict[str, Any]]:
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
    if package and proc_name and not (proc_name == package or
                                      proc_name.startswith(f'{package}:')):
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
        'subreason': fields.get('subreason') or None,
        'status': fields.get('status') or None,
        'pss': fields.get('pss') or None,
        'rss': fields.get('rss') or None,
        'description': fields.get('description') or None,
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


def classify_process_exit(
    post_text: str,
    *,
    pre_text: str = '',
    logcat_path: str = '',
    package: str = _TEST_PACKAGE,
    iterations_fell_short: bool = True,
) -> Dict[str, Any]:
  """Classifies whether `:test_process` was killed early for low memory."""
  post_entries = parse_exit_info(post_text, package=package)
  pre_entries = parse_exit_info(pre_text, package=package) if pre_text else []
  pre_keys = {
      (e.get('pid'), e.get('timestamp'), e.get('process')) for e in pre_entries
  }
  new_entries = [
      e for e in post_entries
      if (e.get('pid'), e.get('timestamp'), e.get('process')) not in pre_keys
  ]
  test_proc_name = f'{package}:test_process'
  proc_entries = [e for e in new_entries if e.get('process') == test_proc_name]
  proc_lmk_re = (
      _LOGCAT_LMK_RE if package == _TEST_PACKAGE else
      re.compile(r'(?i:(?:lowmemorykiller|lmkd)\b.*' +
                 re.escape(test_proc_name) +
                 r'(?![\w:])|(?:ActivityManager|am_kill)\b.*' +
                 re.escape(test_proc_name) +
                 r'(?![\w:]).*\b(?:low[ _-]?memory|lmk)\b)'))

  test_pids: Set[int] = set()
  lmk_lines: List[str] = []
  if logcat_path and os.path.isfile(logcat_path):
    try:
      with open(
          logcat_path, 'r', encoding='utf-8', errors='replace') as log_file:
        for raw_line in log_file:
          started = _START_TEST_PROC_RE.search(raw_line)
          if started:
            test_pids.add(int(started.group(1)))
          elif 'player_endurance_test.cc' in raw_line:
            parsed = _THREADTIME_LINE_RE.match(raw_line.rstrip('\r\n'))
            if parsed:
              test_pids.add(int(parsed.group(2)))
          if proc_lmk_re.search(raw_line):
            lmk_lines.append(raw_line)
    except OSError:
      pass

  logcat_lmk = False
  for lmk_line in lmk_lines:
    line_pid = _extract_lmk_line_pid(lmk_line, test_proc_name)
    if test_pids and line_pid is not None and line_pid not in test_pids:
      continue
    logcat_lmk = True
    break

  if test_pids:
    matched_entries = [e for e in proc_entries if e.get('pid') in test_pids]
  else:
    matched_entries = proc_entries

  latest_exit = matched_entries[0] if matched_entries else None
  lmk_killed = bool(
      iterations_fell_short and
      ((latest_exit and latest_exit.get('is_lmk')) or logcat_lmk))
  available = bool(post_entries or 'ApplicationExitInfo' in (post_text or '') or
                   'Activity Manager Process Exit Info' in (post_text or ''))
  return {
      'available': available,
      'lmk_killed': lmk_killed,
      'logcat_lmk': logcat_lmk,
      'latest_exit': latest_exit,
      'new_exit_count': len(proc_entries),
  }


_WRAPPED_RUNTIME_DEPS_RE = re.compile(r'@WrappedPath\(([^)]+\.runtime_deps)\)')
_PATH_TO_OUTPUT_DIR_RE = re.compile(r"_PATH_TO_OUTPUT_DIR\s*=\s*['\"]([^'\"]+)")
_VERSION_CODE_RE = re.compile(r'\bversionCode=(\d+)\b')
_LAST_UPDATE_TIME_RE = re.compile(r'\blastUpdateTime=([^\r\n]+)')
_PACKAGE_UID_RE = re.compile(r'\b(?:userId|appId)=(\d+)\b')
_SHA256_HEX_RE = re.compile(r'^([0-9a-fA-F]{64})\b')


def find_host_apk_path(runner_path: str) -> Optional[str]:
  """Locates the host test APK installed by `runner_path`, if present."""
  abs_runner = os.path.abspath(runner_path)
  runner_dir = os.path.dirname(abs_runner)
  try:
    real_runner_dir = os.path.dirname(os.path.realpath(abs_runner))
    with open(
        abs_runner, 'r', encoding='utf-8', errors='replace') as script_file:
      script_head = script_file.read(16384)
    deps_match = _WRAPPED_RUNTIME_DEPS_RE.search(script_head)
    out_match = _PATH_TO_OUTPUT_DIR_RE.search(script_head)
    if deps_match:
      rel_to_out = out_match.group(1) if out_match else '..'
      out_root = os.path.normpath(os.path.join(real_runner_dir, rel_to_out))
      deps_path = os.path.normpath(os.path.join(out_root, deps_match.group(1)))
      if os.path.isfile(deps_path):
        with open(
            deps_path, 'r', encoding='utf-8', errors='replace') as deps_file:
          for raw_line in deps_file:
            rel_dep = raw_line.strip()
            if rel_dep.endswith('.apk'):
              apk_candidate = os.path.normpath(os.path.join(out_root, rel_dep))
              if os.path.isfile(apk_candidate):
                return os.path.abspath(apk_candidate)
  except OSError:
    pass

  out_dir = (
      os.path.dirname(runner_dir)
      if os.path.basename(runner_dir) == 'bin' else runner_dir)
  base = os.path.splitext(os.path.basename(abs_runner))[0]
  suite = (
      base[4:]
      if base.startswith('run_') and len(base) > 4 else 'player_benchmarks')
  candidates = [
      os.path.join(out_dir, f'{suite}_apk', f'{suite}-debug.apk'),
      os.path.join(out_dir, f'{suite}_apk', f'{suite}.apk'),
      os.path.join(out_dir, 'apks', f'{suite}.apk'),
      os.path.join(out_dir, 'player_benchmarks_apk',
                   'player_benchmarks-debug.apk'),
      os.path.join(runner_dir, f'{suite}_apk', f'{suite}-debug.apk'),
  ]
  for candidate in candidates:
    if os.path.isfile(candidate):
      return os.path.abspath(candidate)
  return None


def compute_file_sha256(path: Optional[str]) -> Optional[str]:
  """Returns the lowercase hex sha256 of `path`, or None if unreadable."""
  if not path:
    return None
  digest = hashlib.sha256()
  try:
    with open(path, 'rb') as in_file:
      while True:
        chunk = in_file.read(65536)
        if not chunk:
          break
        digest.update(chunk)
  except OSError:
    return None
  return digest.hexdigest()


def read_host_apk_info(runner_path: str) -> Dict[str, Any]:
  """Computes host APK path and sha256 before/at test runner launch."""
  host_apk_path = find_host_apk_path(runner_path)
  return {
      'host_apk_path': host_apk_path,
      'host_apk_sha256': compute_file_sha256(host_apk_path),
  }


def parse_dumpsys_package_info(text: str) -> Dict[str, Any]:
  """Extracts `versionCode`, `lastUpdateTime`, and `uid` from dumpsys."""
  version_match = _VERSION_CODE_RE.search(text)
  update_match = _LAST_UPDATE_TIME_RE.search(text)
  uid_match = _PACKAGE_UID_RE.search(text)
  return {
      'version_code': int(version_match.group(1)) if version_match else None,
      'last_update_time':
          (update_match.group(1).strip() if update_match else None),
      'uid': int(uid_match.group(1)) if uid_match else None,
  }


def read_device_apk_info(
    adb: Any,
    package: str = _TEST_PACKAGE,
) -> Dict[str, Any]:
  """Reads installed APK path, sha256 (if readable), and package metadata."""
  info: Dict[str, Any] = {
      'device_apk_path': None,
      'device_apk_sha256': None,
      'version_code': None,
      'last_update_time': None,
      'uid': None,
  }
  quoted_pkg = shlex.quote(package)
  try:
    pm_rc, pm_out = adb.shell_text(f'pm path {quoted_pkg}', timeout=10.0)
    if pm_rc == 0 and pm_out:
      for raw_line in pm_out.splitlines():
        line = raw_line.strip()
        if line.startswith('package:'):
          apk_path = line[len('package:'):].strip()
          if apk_path:
            info['device_apk_path'] = apk_path
            break
  except (OSError, subprocess.SubprocessError):
    pass

  if info['device_apk_path']:
    try:
      sha_rc, sha_out = adb.shell_text(
          f"sha256sum {shlex.quote(info['device_apk_path'])}", timeout=15.0)
      if sha_rc == 0 and sha_out:
        sha_match = _SHA256_HEX_RE.match(sha_out.strip())
        if sha_match:
          info['device_apk_sha256'] = sha_match.group(1).lower()
    except (OSError, subprocess.SubprocessError):
      pass

  try:
    pkg_rc, pkg_out = adb.shell_text(
        f'dumpsys package {quoted_pkg}', timeout=15.0)
    if pkg_rc == 0 and pkg_out:
      info.update(parse_dumpsys_package_info(pkg_out))
  except (OSError, subprocess.SubprocessError):
    pass

  return info


def parse_wakefulness(text: str) -> Optional[str]:
  """Returns the mWakefulness value of `dumpsys power` output, if present."""
  match = re.search(r'\bmWakefulness=(\w+)', text)
  return match.group(1) if match else None


def parse_user_activity(text: str) -> Dict[str, Optional[int]]:
  """Returns the last user activity times of `dumpsys power` output.

  These are what the device's sleep and screensaver timeouts count from. For
  each of lastUserActivityTime and lastUserActivityTimeNoChangeLights (with
  or without an `m` prefix, first occurrence): the uptime in ms and how long
  ago that was, each None where the output does not have it.
  """
  result: Dict[str, Optional[int]] = {
      'last_user_activity_time_ms': None,
      'last_user_activity_age_ms': None,
      'last_user_activity_no_change_lights_time_ms': None,
      'last_user_activity_no_change_lights_age_ms': None,
  }
  for match in _USER_ACTIVITY_RE.finditer(text):
    prefix = ('last_user_activity_no_change_lights'
              if match.group(1) else 'last_user_activity')
    if result[f'{prefix}_time_ms'] is not None:
      continue
    result[f'{prefix}_time_ms'] = int(match.group(2))
    if match.group(3):
      result[f'{prefix}_age_ms'] = int(match.group(3))
    elif match.group(4):
      result[f'{prefix}_age_ms'] = 0
  return result


def read_power_state(
    adb: AdbClient,) -> Tuple[Optional[str], Dict[str, Optional[int]]]:
  """Returns `(wakefulness, last user activity times)` from `dumpsys power`.

  The wakefulness is 'Awake', 'Dreaming', 'Asleep' or 'Dozing', or None if it
  could not be read.
  """
  try:
    _, output = adb.shell_text('dumpsys power', timeout=15.0)
  except (OSError, subprocess.SubprocessError):
    output = ''
  return parse_wakefulness(output), parse_user_activity(output)


def read_wakefulness(adb: AdbClient) -> Optional[str]:
  return read_power_state(adb)[0]


def parse_resumed_activity(text: str) -> Optional[str]:
  """Returns the resumed activity of `dumpsys activity activities` output."""
  match = _RESUMED_ACTIVITY_RE.search(text)
  return match.group(1).strip() if match else None


def read_resumed_activity(adb: AdbClient) -> Optional[str]:
  try:
    _, output = adb.shell_text('dumpsys activity activities', timeout=15.0)
  except (OSError, subprocess.SubprocessError):
    return None
  return parse_resumed_activity(output)


def is_dream_activity(activity: Optional[str]) -> bool:
  """Returns True if `activity` is the system's screensaver activity."""
  return bool(activity and _DREAM_ACTIVITY_RE.search(activity))


def send_wakeup(adb: AdbClient) -> Optional[int]:
  """Sends KEYCODE_WAKEUP and returns the return code, None if adb failed.

  The key event wakes a sleeping or dreaming device and does nothing visible to
  an awake one. It is the only key this script sends.
  """
  try:
    return_code, _ = adb.shell_text(
        'input keyevent KEYCODE_WAKEUP', timeout=15.0)
  except (OSError, subprocess.SubprocessError):
    return None
  return return_code


def ensure_awake(
    adb: AdbClient,
    log: Callable[[str], None] = print,
) -> Dict[str, Any]:
  """Wakes the device and waits for it to be usable, for the manifest.

  With the screensaver showing or the device asleep, the test activity gets no
  video surface and every iteration fails with create_failed. A wakeup is sent
  whatever the state. The device then has to be found awake in two consecutive
  checks, with a resumed activity that is not the screensaver's in both and
  actually read in at least one; otherwise a second wakeup is sent. Where the
  resumed activity cannot be read at all (its format in `dumpsys activity`
  is not the same on every release), three consecutive checks that find the
  device awake are accepted instead, and `resumed_activity_readable` is False.
  `awake` is False if neither happened, and None if the wakefulness could not
  be read at all, in which case the caller proceeds unchecked.
  """
  initial = read_wakefulness(adb)
  log(f'wake preflight: wakefulness={initial}')
  current = initial
  activity: Optional[str] = None
  activity_readable = False
  wakeups_sent = 0
  settled = False
  while wakeups_sent < _WAKEUP_MAX_ATTEMPTS and not settled:
    return_code = send_wakeup(adb)
    wakeups_sent += 1
    log(f'wake preflight: sent KEYCODE_WAKEUP #{wakeups_sent} '
        f'(rc={return_code})')
    # Consecutive checks that found the device awake and not dreaming, and
    # how many of them could read the resumed activity.
    good_checks = 0
    good_checks_with_activity = 0
    deadline = time.monotonic() + _WAKE_SETTLE_TIMEOUT_SEC
    while True:
      current = read_wakefulness(adb)
      if current is None:
        break
      activity = read_resumed_activity(adb)
      activity_readable = activity_readable or activity is not None
      if current == 'Awake' and not is_dream_activity(activity):
        good_checks += 1
        good_checks_with_activity += 1 if activity is not None else 0
        if ((good_checks >= 2 and good_checks_with_activity >= 1) or
            (good_checks >= 3 and not activity_readable)):
          settled = True
          break
      else:
        good_checks = 0
        good_checks_with_activity = 0
      if time.monotonic() >= deadline:
        break
      time.sleep(_WAKE_CHECK_INTERVAL_SEC)
    log(f'wake preflight: wakefulness={current}, resumed activity='
        f'{activity}')
    if current is None:
      break
  _, user_activity = read_power_state(adb)
  log(f'wake preflight: last user activity {user_activity}')
  return {
      'initial': initial,
      'preflight_wakeups_sent': wakeups_sent,
      'after_preflight': current,
      'resumed_activity_after_preflight': activity,
      'resumed_activity_readable': activity_readable,
      'awake': None if current is None else settled,
      'user_activity_after_preflight': user_activity,
  }


class KeepAwake:
  """Sends KEYCODE_WAKEUP regularly during a run, and watches the wakefulness.

  This is a best effort: the key event wakes a device that fell asleep or
  started its screensaver, but on at least one device it does not count as
  user activity while the device is awake, so it cannot be relied on to hold
  off the sleep or screensaver timeout. What it does reliably is detect: the
  wakefulness is read and recorded before each key event, and a device found
  not awake means that the iterations before it ran without a video surface.
  The first key event is sent as soon as the thread starts.
  """

  def __init__(
      self,
      *,
      adb: AdbClient,
      interval_sec: float,
      log: Callable[[str], None] = print,
  ):
    self._adb = adb
    self._interval_sec = interval_sec
    self._log = log
    self._pings: List[Dict[str, Any]] = []
    self._stop_event = threading.Event()
    self._thread = threading.Thread(target=self._run_loop, daemon=True)

  def start(self) -> None:
    self._thread.start()

  def stop(self) -> None:
    self._stop_event.set()
    self._thread.join(timeout=60.0)

  def _run_loop(self) -> None:
    while not self._stop_event.is_set():
      try:
        before = read_wakefulness(self._adb)
        return_code = send_wakeup(self._adb)
        self._pings.append({
            'time_utc': _iso_utc_now(),
            'wakefulness_before': before,
            'return_code': return_code,
        })
        self._log(f'keep-awake: wakefulness={before}, sent KEYCODE_WAKEUP '
                  f'(rc={return_code})')
      except Exception as exc:  # pylint: disable=broad-except
        # Never let this thread die silently and leave the device to sleep.
        self._log(f'keep-awake: {type(exc).__name__}: {exc}')
      self._stop_event.wait(self._interval_sec)

  def describe(self) -> Dict[str, Any]:
    pings = list(self._pings)
    return {
        'keep_awake_interval_sec':
            self._interval_sec,
        'keep_awake_wakeups_sent':
            sum(1 for ping in pings if ping['return_code'] == 0),
        'keep_awake_wakeups_failed':
            sum(1 for ping in pings if ping['return_code'] != 0),
        'keep_awake_pings':
            pings,
        'not_awake_during_run': [{
            'time_utc': ping['time_utc'],
            'wakefulness': ping['wakefulness_before'],
        } for ping in pings if ping['wakefulness_before'] not in (None, 'Awake')
                                ],
    }


def parse_process_list(text: str) -> List[Tuple[int, str]]:
  """Parses `ps` output into `(pid, process name)` pairs.

  Handles both `ps -A -o PID,NAME,ARGS` (toybox, Android 8+), where the name
  follows the pid, and the fixed columns of the older toolbox `ps`, where it
  is the last column.
  """
  processes: List[Tuple[int, str]] = []
  pid_index: Optional[int] = None
  for raw_line in text.splitlines():
    parts = raw_line.split()
    if not parts:
      continue
    if pid_index is None:
      if 'PID' in parts:
        pid_index = parts.index('PID')
      continue
    if len(parts) <= pid_index or not parts[pid_index].isdigit():
      continue
    if pid_index == 0:
      process_name = parts[1] if len(parts) > 1 else ''
    else:
      process_name = parts[-1]
    processes.append((int(parts[pid_index]), process_name))
  return processes


def select_sampled_processes(
    processes: Sequence[Tuple[int, str]],) -> List[Dict[str, Any]]:
  """Returns the processes matching _PROC_ROLE_PATTERNS with their roles."""
  selected: List[Dict[str, Any]] = []
  for pid, process_name in processes:
    for role, pattern in _PROC_ROLE_PATTERNS:
      if pattern.search(process_name):
        selected.append({'pid': pid, 'role': role, 'name': process_name})
        break
  return selected


def build_sample_command(
    pids: Sequence[int],
    ps_command: Optional[str] = None,
) -> str:
  """Builds the single `adb shell` command that takes one sample.

  With `ps_command`, the sample also lists the processes, so that processes
  that start during the run (a codec service started on demand, or restarted)
  are found without a second command.
  """
  parts = [
      'echo @@date',
      # %N is not supported by every `date`; parse_device_epoch() copes.
      'date +%s.%N',
      'echo @@clk_tck',
      'getconf CLK_TCK',
      'echo @@uptime',
      'cat /proc/uptime',
      'echo @@stat',
      'head -n 1 /proc/stat',
      'echo @@meminfo',
      'cat /proc/meminfo',
  ]
  for pid in pids:
    parts.extend([
        f'echo @@pid {pid}',
        f'cat /proc/{pid}/stat',
        f'grep -m 1 VmRSS: /proc/{pid}/status',
    ])
  if ps_command:
    parts.extend(['echo @@ps', ps_command])
  parts.append('echo @@end')
  return '(' + '; '.join(parts) + ') 2>&1'


def parse_device_epoch(text: str) -> Optional[float]:
  """Parses `date +%s.%N` output, also where %N is not expanded.

  Returns seconds with a fraction where the device prints nanoseconds, and
  whole seconds (as an int) where it prints something like `1700000000.%N`.
  """
  match = re.match(r'^(\d+)(?:\.(\d+))?', text.strip())
  if not match:
    return None
  if match.group(2):
    return round(float(f'{match.group(1)}.{match.group(2)}'), 3)
  return int(match.group(1))


def parse_sample_output(text: str) -> Dict[str, Any]:
  """Parses the output of build_sample_command().

  Every value is None when its section is missing or unreadable, with the
  text the device printed instead kept in `errors[<section>]`.
  """
  sections: Dict[str, List[str]] = {}
  current: Optional[str] = None
  for raw_line in text.splitlines():
    line = raw_line.strip()
    if line.startswith('@@'):
      current = line[2:]
      sections[current] = []
    elif current is not None and line:
      sections[current].append(line)

  errors: Dict[str, str] = {}

  def _first_number(section: str, convert: Callable[[str], Any]) -> Any:
    lines = sections.get(section) or []
    if lines:
      try:
        value = convert(lines[0].split()[0])
        if value is not None:
          return value
      except (ValueError, IndexError):
        pass
    errors[section] = lines[0] if lines else 'no output'
    return None

  sample: Dict[str, Any] = {
      'complete': 'end' in sections,
      'device_epoch_s': _first_number('date', parse_device_epoch),
      'clk_tck': _first_number('clk_tck', int),
      'device_uptime_s': _first_number('uptime', float),
      'cpu_total_ticks': None,
      'cpu_idle_ticks': None,
      'meminfo_kb': {},
      'processes': {},
      # None if the sample did not list the processes.
      'process_list': (parse_process_list('\n'.join(sections['ps']))
                       if 'ps' in sections else None),
      'process_list_text': '\n'.join(sections.get('ps') or []),
      'errors': errors,
  }

  stat_lines = sections.get('stat') or []
  stat_fields = stat_lines[0].split() if stat_lines else []
  if (len(stat_fields) >= 6 and stat_fields[0] == 'cpu' and
      all(field.isdigit() for field in stat_fields[1:])):
    ticks = [int(field) for field in stat_fields[1:]]
    # user nice system idle iowait irq softirq steal; guest time is already
    # part of user time.
    sample['cpu_total_ticks'] = sum(ticks[:8])
    sample['cpu_idle_ticks'] = ticks[3] + ticks[4]
  else:
    errors['stat'] = stat_lines[0] if stat_lines else 'no output'

  for line in sections.get('meminfo') or []:
    match = re.match(r'^(\w+):\s+(\d+) kB$', line)
    if match:
      sample['meminfo_kb'][match.group(1)] = int(match.group(2))
  if 'MemTotal' not in sample['meminfo_kb']:
    meminfo_lines = sections.get('meminfo') or []
    errors['meminfo'] = meminfo_lines[0] if meminfo_lines else 'no output'

  for section, lines in sections.items():
    if not section.startswith('pid '):
      continue
    try:
      pid = int(section.split()[1])
    except (IndexError, ValueError):
      continue
    entry: Dict[str, Any] = {
        'utime_ticks': None,
        'stime_ticks': None,
        'starttime_ticks': None,
        'rss_kb': None,
        'error': None,
        # The process is gone, as opposed to its files being unreadable.
        'exited': False,
    }
    # The command name is in parentheses and may itself contain spaces and
    # parentheses, so the fixed fields start after the last ')'. Counting
    # from there, utime, stime and starttime (fields 14, 15 and 22 of
    # proc(5)) are at indices 11, 12 and 19.
    stat_line = next((l for l in lines if re.match(r'^\d+ \(', l)), None)
    fields = (
        stat_line.rsplit(')', 1)[1].split()
        if stat_line and ')' in stat_line else [])
    if len(fields) >= 13 and fields[11].isdigit() and fields[12].isdigit():
      entry['utime_ticks'] = int(fields[11])
      entry['stime_ticks'] = int(fields[12])
      if len(fields) >= 20 and fields[19].isdigit():
        entry['starttime_ticks'] = int(fields[19])
    else:
      entry['error'] = lines[0] if lines else 'no output'
      entry['exited'] = bool(lines) and 'No such file' in lines[0]
    for line in lines:
      match = re.match(r'^VmRSS:\s+(\d+) kB$', line)
      if match:
        entry['rss_kb'] = int(match.group(1))
    sample['processes'][pid] = entry
  return sample


class ProcessSampler:
  """Samples CPU time and memory of processes outside the test over adb.

  MediaCodec decoders run in system service processes, so the CPU time the test
  reports for itself misses the decoding. This thread periodically reads
  /proc/<pid>/stat and /proc/<pid>/status of the processes selected by
  _PROC_ROLE_PATTERNS, plus /proc/stat and /proc/meminfo, and appends them to
  proc_samples.csv and sys_samples.csv. Every sample also lists the processes,
  and the ones that appeared are sampled from the next sample on. Reading
  these files may be denied (for example on user builds); nothing here raises,
  and `describe()` says for the manifest what could and could not be read.
  """

  def __init__(self, *, adb: AdbClient, bundle_dir: str, interval_sec: float):
    self._adb = adb
    self._bundle_dir = bundle_dir
    self._interval_sec = interval_sec
    self._processes: Dict[int, Dict[str, Any]] = {}
    self._all_processes: List[Dict[str, Any]] = []
    self._exited_processes: List[Dict[str, Any]] = []
    self._visible_process_count = 0
    self._discover_error: Optional[str] = None
    self._ps_command: Optional[str] = None
    self._listed_once = False
    self._clk_tck: Optional[int] = None
    self._attempted = 0
    self._failed = 0
    self._proc_rows = {'codec': 0, 'media': 0, 'test': 0}
    self._sys_cpu_rows = 0
    self._sys_mem_rows = 0
    self._errors: Dict[str, str] = {}
    self._stop_event = threading.Event()
    self._wake_event = threading.Event()
    self._thread = threading.Thread(target=self._run_loop, daemon=True)
    self._proc_file: Optional[Any] = None
    self._sys_file: Optional[Any] = None

  def start(self) -> None:
    try:
      # pylint: disable=consider-using-with
      self._proc_file = open(
          os.path.join(self._bundle_dir, 'proc_samples.csv'),
          'w',
          encoding='utf-8',
          newline='')
      self._sys_file = open(
          os.path.join(self._bundle_dir, 'sys_samples.csv'),
          'w',
          encoding='utf-8',
          newline='')
      self._proc_file.write(','.join(_PROC_SAMPLE_COLUMNS) + '\n')
      self._sys_file.write(','.join(_SYS_SAMPLE_COLUMNS) + '\n')
    except OSError as exc:
      self._errors['files'] = str(exc)
      self._proc_file = None
      self._sys_file = None
      return
    self._thread.start()

  def request_sample(self) -> None:
    """Asks for a sample now instead of at the end of the interval.

    Called when the last CSV row has arrived, so that there is a sample right
    at the end of the test rather than up to an interval before it.
    """
    self._wake_event.set()

  def stop(self) -> None:
    self._stop_event.set()
    self._wake_event.set()
    if self._thread.is_alive():
      # Longer than the adb timeouts of one sample_once() call.
      self._thread.join(timeout=60.0)
    if not self._thread.is_alive():
      # One last sample so that a run without CSV rows gets an end point.
      self.sample_once()
      for sample_file in (self._proc_file, self._sys_file):
        if sample_file is not None:
          try:
            sample_file.close()
          except OSError:
            pass

  def _run_loop(self) -> None:
    while not self._stop_event.is_set():
      started = time.monotonic()
      self._wake_event.clear()
      self.sample_once()
      elapsed = time.monotonic() - started
      self._wake_event.wait(max(0.0, self._interval_sec - elapsed))

  def _choose_ps_command(self) -> None:
    """Finds the `ps` invocation that lists all processes on this device.

    Also writes its listing, with the arguments of each process, to
    proc_list.txt, for whoever needs to add a pattern.
    """
    listing = ''
    for listing_command, sample_command in _PS_COMMANDS:
      _, listing = self._adb.shell_text(f'{listing_command} 2>&1', timeout=15.0)
      # The toolbox `ps` of old releases does not know -A or -o, and a `ps`
      # limited to the caller's own processes lists only a handful.
      if len(parse_process_list(listing)) >= 5:
        self._ps_command = sample_command
        self._append_process_list(f'# {listing_command}', listing)
        return
    first_line = listing.splitlines()[0] if listing else 'no output'
    self._discover_error = f'process list unreadable: {first_line}'

  def _append_process_list(self, heading: str, listing: str) -> None:
    try:
      with open(
          os.path.join(self._bundle_dir, 'proc_list.txt'),
          'a',
          encoding='utf-8') as list_file:
        list_file.write(f'{heading}\n{listing}\n\n')
    except OSError:
      pass

  def _update_processes(self, sample: Dict[str, Any]) -> None:
    """Takes the processes to sample next time from the sample's `ps`."""
    processes = sample['process_list']
    if not processes:
      return
    self._visible_process_count = len(processes)
    selected = {
        process['pid']: process
        for process in select_sampled_processes(processes)
    }
    changed = set(selected) != set(self._processes)
    for pid, process in self._processes.items():
      if pid not in selected and process not in self._exited_processes:
        self._exited_processes.append(process)
    for process in selected.values():
      if process not in self._all_processes:
        self._all_processes.append(process)
    self._processes = selected
    if changed and self._listed_once:
      # So that the file also names the processes that started during the
      # test, such as the test process itself.
      self._append_process_list(
          f'# sampled processes changed at {_iso_utc_now()}:',
          sample['process_list_text'])
    self._listed_once = True

  def sample_once(self) -> None:
    """Takes one sample and appends it to the CSV files; never raises."""
    if self._proc_file is None or self._sys_file is None:
      return
    self._attempted += 1
    try:
      self._sample()
    except Exception as exc:  # pylint: disable=broad-except
      # Sampling is an extra: whatever goes wrong here must not cost the run
      # its results.
      self._failed += 1
      self._errors['sampler'] = f'{type(exc).__name__}: {exc}'

  def _sample(self) -> None:
    try:
      if self._ps_command is None:
        self._choose_ps_command()
      _, output = self._adb.shell_text(
          build_sample_command(sorted(self._processes), self._ps_command),
          timeout=15.0)
    except (OSError, subprocess.SubprocessError) as exc:
      self._failed += 1
      self._errors['adb'] = str(exc)
      return
    host_epoch_ms = int(time.time() * 1000)
    sample = parse_sample_output(output)
    if not sample['complete']:
      self._failed += 1
      self._errors['adb'] = 'incomplete sample output'
      return
    for section, message in sample['errors'].items():
      self._errors[section] = message
    if sample['clk_tck']:
      self._clk_tck = sample['clk_tck']
    clk_tck = self._clk_tck or _DEFAULT_CLK_TCK

    def _text(value: Any) -> str:
      return '' if value is None else str(value)

    prefix = [
        str(host_epoch_ms),
        _text(sample['device_epoch_s']),
        _text(sample['device_uptime_s']),
    ]
    meminfo = sample['meminfo_kb']
    if sample['cpu_total_ticks'] is not None:
      self._sys_cpu_rows += 1
    if meminfo:
      self._sys_mem_rows += 1
    self._sys_file.write(','.join(prefix + [
        _text(sample['cpu_total_ticks']),
        _text(sample['cpu_idle_ticks']),
        _text(meminfo.get('MemTotal')),
        _text(meminfo.get('MemFree')),
        _text(meminfo.get('MemAvailable')),
        _text(meminfo.get('Cached')),
        _text(meminfo.get('SwapFree')),
    ]) + '\n')
    self._sys_file.flush()

    for pid, entry in sorted(sample['processes'].items()):
      process = self._processes.get(pid)
      if process is None:
        continue
      if entry['utime_ticks'] is None:
        if entry['exited']:
          # Processes come and go (the test process exits at the end, a codec
          # service may restart); that is recorded, but is not an error.
          if process not in self._exited_processes:
            self._exited_processes.append(process)
        else:
          self._errors[f"{process['role']}_process"] = entry['error']
        continue
      cpu_ticks = entry['utime_ticks'] + entry['stime_ticks']
      start_uptime = (f"{entry['starttime_ticks'] / clk_tck:.2f}"
                      if entry['starttime_ticks'] is not None else '')
      self._proc_rows[process['role']] += 1
      self._proc_file.write(','.join(prefix + [
          str(pid),
          process['role'],
          process['name'],
          str(entry['utime_ticks']),
          str(entry['stime_ticks']),
          f'{cpu_ticks * 1000.0 / clk_tck:.1f}',
          _text(entry['rss_kb']),
          start_uptime,
      ]) + '\n')
    self._proc_file.flush()
    self._update_processes(sample)

  def describe(self) -> Dict[str, Any]:
    """Returns the manifest entry saying what was and was not sampled."""

    def _availability(row_count: int, reason: str) -> Dict[str, Any]:
      if row_count > 0:
        return {'available': True, 'sample_count': row_count}
      return {'available': False, 'sample_count': 0, 'reason': reason}

    roles = {process['role'] for process in self._all_processes}
    if self._discover_error:
      no_codec_reason = self._discover_error
    elif 'codec' not in roles:
      no_codec_reason = (
          'no process name matched the codec patterns among '
          f'{self._visible_process_count} visible processes; see proc_list.txt')
    else:
      no_codec_reason = ('/proc/<pid>/stat unreadable: ' + str(
          self._errors.get('codec_process') or self._errors.get('adb') or
          'no sample taken'))
    return {
        'enabled':
            True,
        'interval_sec':
            self._interval_sec,
        'attempted_sample_count':
            self._attempted,
        'failed_sample_count':
            self._failed,
        'clk_tck':
            self._clk_tck or _DEFAULT_CLK_TCK,
        'clk_tck_assumed':
            self._clk_tck is None,
        'ps_command':
            self._ps_command,
        'visible_process_count':
            self._visible_process_count,
        'sampled_processes':
            list(self._all_processes),
        'exited_processes':
            list(self._exited_processes),
        'codec_process_cpu':
            _availability(self._proc_rows['codec'], no_codec_reason),
        'system_cpu':
            _availability(
                self._sys_cpu_rows, '/proc/stat unreadable: ' + str(
                    self._errors.get('stat') or self._errors.get('adb') or
                    'no sample taken')),
        'system_memory':
            _availability(
                self._sys_mem_rows, '/proc/meminfo unreadable: ' + str(
                    self._errors.get('meminfo') or self._errors.get('adb') or
                    'no sample taken')),
        'last_errors':
            dict(self._errors),
        'files': ['proc_samples.csv', 'sys_samples.csv', 'proc_list.txt'],
    }


class HostLog:
  """Prints lines to stdout and copies them to runner.log once it is open."""

  def __init__(self) -> None:
    self._lock = threading.Lock()
    self._file: Optional[Any] = None
    self._pending: List[str] = []

  def attach(self, log_file: Any) -> None:
    """Starts copying to `log_file` (binary), beginning with earlier lines."""
    with self._lock:
      self._file = log_file
      for line in self._pending:
        self._write(line)
      self._pending = []

  def detach(self) -> None:
    with self._lock:
      self._file = None

  def _write(self, line: str) -> None:
    try:
      self._file.write(f'{line}\n'.encode('utf-8'))
      self._file.flush()
    except (OSError, ValueError):
      pass

  def __call__(self, message: str) -> None:
    line = f'[endurance] {_iso_utc_now()} {message}'
    print(line, flush=True)
    with self._lock:
      if self._file is not None:
        self._write(line)
      else:
        self._pending.append(line)


def _summarize_csv(csv_path: str) -> Dict[str, Any]:
  """Summarizes authoritative per-iteration rows from the pulled results.csv."""
  summary: Dict[str, Any] = {
      'csv_present': False,
      'raw_csv_row_count': 0,
      'row_count': 0,
      'ok_count': 0,
      'expected_stress_count': 0,
      'failed_count': 0,
      'status_counts': {},
      'hung_stop': False,
  }
  if not os.path.isfile(csv_path):
    return summary

  summary['csv_present'] = True
  data_lines: List[str] = []
  with open(csv_path, 'r', encoding='utf-8', errors='replace') as csv_file:
    for raw_line in csv_file:
      stripped = raw_line.strip()
      if stripped and not stripped.startswith('#'):
        data_lines.append(stripped)

  if not data_lines:
    return summary

  reader = csv.DictReader(data_lines)
  by_iteration: Dict[int, Dict[str, str]] = {}
  raw_count = 0
  for row in reader:
    raw_count += 1
    try:
      iter_idx = int((row.get('iteration') or '').strip())
    except ValueError:
      continue
    # Watchdog rows share an iteration index with the final row; the last row
    # written for an iteration is authoritative.
    by_iteration[iter_idx] = row

  ordered_items = sorted(by_iteration.items())
  status_counts: Dict[str, int] = {}
  ok_count = 0
  expected_stress_count = 0
  failed_count = 0
  last_status = ''
  for _, row in ordered_items:
    status = (row.get('status') or 'unknown').strip() or 'unknown'
    last_status = status
    status_counts[status] = status_counts.get(status, 0) + 1
    if status == 'ok':
      ok_count += 1
    elif status in EXPECTED_STRESS_STATUSES:
      expected_stress_count += 1
    else:
      failed_count += 1

  ordered_iters = [idx for idx, _ in ordered_items]
  hung_stop = bool(ordered_iters and
                   ordered_iters == list(range(len(ordered_iters))) and
                   last_status.endswith('_hung'))

  summary['raw_csv_row_count'] = raw_count
  summary['row_count'] = len(by_iteration)
  summary['ok_count'] = ok_count
  summary['expected_stress_count'] = expected_stress_count
  summary['failed_count'] = failed_count
  summary['status_counts'] = status_counts
  summary['hung_stop'] = hung_stop
  return summary


_ADB_VALUE_FLAGS = frozenset({'-s', '-t', '-H', '-P', '-L', '--one-device'})
_ADB_BOOL_FLAGS = frozenset({'-a', '-d', '-e', '--exit-on-write-error'})
_SCRIPT_INTERPRETERS = frozenset({'sh', 'bash', 'dash', 'python', 'python3'})


def _read_proc_stat_state_and_pgrp(
    pid: int,
    proc_root: str = '/proc',
) -> Optional[Tuple[str, int]]:
  """Returns `(state, pgrp)` from `/proc/<pid>/stat`, or None if unreadable."""
  try:
    with open(
        os.path.join(proc_root, str(pid), 'stat'),
        'r',
        encoding='utf-8',
        errors='replace') as stat_file:
      stat_line = stat_file.read()
  except OSError:
    return None
  close_paren = stat_line.rfind(')')
  if close_paren < 0:
    return None
  fields = stat_line[close_paren + 1:].split()
  if len(fields) < 3:
    return None
  try:
    return fields[0], int(fields[2])
  except ValueError:
    return None


def _pid_alive_in_proc(pid: int, proc_root: str = '/proc') -> bool:
  """Returns True if `<proc_root>/<pid>` exists and is not a zombie."""
  pid_dir = os.path.join(proc_root, str(pid))
  if not os.path.isdir(pid_dir):
    return False
  parsed = _read_proc_stat_state_and_pgrp(pid, proc_root=proc_root)
  return not (parsed is not None and parsed[0] == 'Z')


def _pids_in_process_group(
    pgid: int,
    proc_root: str = '/proc',
) -> List[int]:
  """Returns sorted non-zombie PIDs in `proc_root` with `pgrp == pgid`."""
  if pgid <= 0:
    return []
  try:
    entries = os.listdir(proc_root)
  except OSError:
    return []
  pids: List[int] = []
  for entry in entries:
    if not entry.isdigit():
      continue
    pid = int(entry)
    parsed = _read_proc_stat_state_and_pgrp(pid, proc_root=proc_root)
    if parsed is not None and parsed[1] == pgid and parsed[0] != 'Z':
      pids.append(pid)
  return sorted(pids)


def _reap_process_group(
    pgid: int,
    grace_sec: float = 2.0,
    *,
    proc_root: str = '/proc',
    killpg_fn: Callable[[int, int], None] = os.killpg,
) -> List[int]:
  """Unconditionally signals `pgid` (`SIGTERM` -> grace -> `SIGKILL`).

  Even when `runner_proc.wait()` exits normally (`rc == 0`), child processes
  that did not call `setsid` (such as `devil`'s `adb logcat` monitor) remain
  in `pgrp == runner_proc.pid`. Returns the surviving PIDs seen in `pgrp`
  before signaling.
  """
  if pgid <= 0:
    return []
  initial_pids = _pids_in_process_group(pgid, proc_root=proc_root)
  try:
    killpg_fn(pgid, signal.SIGTERM)
  except (ProcessLookupError, PermissionError, OSError):
    pass
  deadline = time.monotonic() + max(0.0, grace_sec)
  survivors = _pids_in_process_group(pgid, proc_root=proc_root)
  while survivors and time.monotonic() < deadline:
    time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))
    survivors = _pids_in_process_group(pgid, proc_root=proc_root)
  if survivors:
    try:
      killpg_fn(pgid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError, OSError):
      pass
  return initial_pids


def _is_matching_adb_logcat_argv(
    argv: Sequence[str],
    adb_serial: str,
    adb_bin: Optional[str] = None,
) -> bool:
  """Returns True iff `argv` is `adb ... -s <adb_serial> ... logcat ...`."""
  if not adb_serial or len(argv) < 4 or not argv[0]:
    return False
  norm_adb_bin = os.path.abspath(adb_bin) if adb_bin else None
  arg0_base = os.path.basename(argv[0])
  if arg0_base == 'adb' or (norm_adb_bin and
                            os.path.abspath(argv[0]) == norm_adb_bin):
    cmd_idx = 0
  elif (norm_adb_bin and arg0_base in _SCRIPT_INTERPRETERS and
        len(argv) >= 5 and argv[1] and
        os.path.abspath(argv[1]) == norm_adb_bin):
    cmd_idx = 1
  else:
    return False

  saw_target_serial = False
  idx = cmd_idx + 1
  while idx < len(argv):
    token = argv[idx]
    if token == '-s':
      if idx + 1 >= len(argv) or argv[idx + 1] != adb_serial:
        return False
      saw_target_serial = True
      idx += 2
    elif token in _ADB_VALUE_FLAGS:
      if idx + 1 >= len(argv):
        return False
      idx += 2
    elif token in _ADB_BOOL_FLAGS:
      idx += 1
    elif token.startswith('-'):
      return False
    else:
      return saw_target_serial and token == 'logcat'
  return False


def reap_orphan_adb_logcat(
    adb_serial: str,
    exclude_pids: Optional[Set[int]] = None,
    *,
    adb_bin: Optional[str] = None,
    grace_sec: float = 0.5,
    proc_root: str = '/proc',
    uid: Optional[int] = None,
    kill_fn: Callable[[int, int], None] = os.kill,
) -> List[Dict[str, Any]]:
  """Reaps orphaned host `adb -s <adb_serial> logcat` processes owned by us."""
  if not adb_serial:
    return []
  target_uid = os.getuid() if uid is None else uid
  excluded = set(exclude_pids or ())
  excluded.add(os.getpid())
  try:
    entries = os.listdir(proc_root)
  except OSError:
    return []

  candidates: List[Tuple[int, List[str]]] = []
  for entry in entries:
    if not entry.isdigit():
      continue
    pid = int(entry)
    if pid in excluded:
      continue
    pid_dir = os.path.join(proc_root, entry)
    try:
      if os.stat(pid_dir).st_uid != target_uid:
        continue
      with open(os.path.join(pid_dir, 'cmdline'), 'rb') as cmd_file:
        raw_cmdline = cmd_file.read()
    except OSError:
      continue
    if not raw_cmdline:
      continue
    parts = raw_cmdline.rstrip(b'\x00').split(b'\x00')
    argv = [part.decode('utf-8', errors='replace') for part in parts]
    if not _is_matching_adb_logcat_argv(argv, adb_serial, adb_bin=adb_bin):
      continue
    stat_info = _read_proc_stat_state_and_pgrp(pid, proc_root=proc_root)
    if stat_info is not None and stat_info[0] == 'Z':
      continue
    candidates.append((pid, argv))

  candidates.sort(key=lambda item: item[0])
  signaled: List[Tuple[int, List[str]]] = []
  for pid, argv in candidates:
    try:
      kill_fn(pid, signal.SIGTERM)
      signaled.append((pid, argv))
    except ProcessLookupError:
      continue
    except (PermissionError, OSError):
      continue

  if not signaled:
    return []

  deadline = time.monotonic() + max(0.0, grace_sec)
  alive = {
      pid for pid, _ in signaled
      if _pid_alive_in_proc(pid, proc_root=proc_root)
  }
  while alive and time.monotonic() < deadline:
    time.sleep(min(0.05, max(0.0, deadline - time.monotonic())))
    alive = {
        pid for pid in alive if _pid_alive_in_proc(pid, proc_root=proc_root)
    }

  reaped: List[Dict[str, Any]] = []
  for pid, argv in signaled:
    sigkill_sent = False
    if pid in alive:
      try:
        kill_fn(pid, signal.SIGKILL)
        sigkill_sent = True
      except (ProcessLookupError, PermissionError, OSError):
        pass
    reaped.append({
        'pid': pid,
        'argv': argv,
        'sigkill': sigkill_sent,
    })
  return reaped


def _terminate_process_group(
    proc: Optional[subprocess.Popen],
    grace_sec: float = 5.0,
) -> Optional[int]:
  """Terminates a `start_new_session=True` process group cleanly."""
  if proc is None:
    return None
  existing_rc = proc.poll()
  if existing_rc is not None:
    _reap_process_group(proc.pid, grace_sec=min(grace_sec, 2.0))
    return existing_rc
  try:
    os.killpg(proc.pid, signal.SIGTERM)
  except OSError:
    pass
  try:
    rc = proc.wait(timeout=grace_sec)
  except (OSError, subprocess.SubprocessError):
    try:
      os.killpg(proc.pid, signal.SIGKILL)
    except OSError:
      try:
        proc.kill()
      except OSError:
        pass
    try:
      rc = proc.wait(timeout=5.0)
    except (OSError, subprocess.SubprocessError):
      rc = proc.poll()
  _reap_process_group(proc.pid, grace_sec=min(grace_sec, 2.0))
  return rc


def _stop_logcat_process(proc: Optional[subprocess.Popen]) -> None:
  """Terminates the background `adb logcat` process cleanly."""
  _terminate_process_group(proc, grace_sec=5.0)


def _compute_runner_timeout(args: argparse.Namespace) -> int:
  """Computes the host shard timeout in seconds when --runner-timeout is 0."""
  if args.runner_timeout > 0:
    return args.runner_timeout
  # A playback phase longer than the clip adds a loop seek every clip length.
  # Retries (--abandon-retries) consume following iterations out of
  # args.iterations with 0 ms gap rather than multiplying attempts per row.
  present_timeout_ms = getattr(args, 'present_timeout_ms', 0)
  startup_budget_sec = (
      max(5.0, present_timeout_ms / 1000.0 +
          1.0) if present_timeout_ms > 0 else 5.0)
  per_iter_sec = (
      startup_budget_sec + (args.gap_ms / 1000.0) + (args.seeks * 1.5) +
      (args.playback_ms / 1000.0) * 1.2)
  concurrent_mode = getattr(args, 'concurrent_mode', 'none')
  if concurrent_mode == 'overlap':
    overlap_ms = getattr(args, 'overlap_ms', 0)
    if overlap_ms > 0:
      per_iter_sec += overlap_ms / 1000.0
    elif overlap_ms < -1:
      per_iter_sec += (-overlap_ms) / 1000.0
  extra_sec = 0.0
  if concurrent_mode == 'holder':
    recreate_every = getattr(args, 'holder_recreate_every', 0)
    recreates = (
        max(0, (args.iterations - 1) //
            recreate_every) if recreate_every > 0 else 0)
    extra_sec = 15.0 + recreates * 5.0
  start_trigger = getattr(args, 'start_trigger', 'none')
  if start_trigger != 'none':
    trigger_every = getattr(args, 'trigger_every', 0)
    trigger_timeout_ms = getattr(args, 'trigger_timeout_ms',
                                 _DEFAULT_TRIGGER_TIMEOUT_MS)
    if trigger_every <= 0:
      trigger_count = 1
    else:
      trigger_count = ((args.iterations - 1) // trigger_every) + 1
    extra_sec += trigger_count * (trigger_timeout_ms / 1000.0 + 5.0)
  return max(1800, int(args.iterations * per_iter_sec + extra_sec) + 300)


def _validate_start_trigger_spec(raw: str) -> Optional[str]:
  """Returns an error string if `raw` is not a valid start-trigger spec."""
  if raw in ('none', 'surface'):
    return None
  if raw.startswith('file:'):
    path = raw[len('file:'):]
    if not path or not path.startswith('/') or any(ch.isspace() for ch in path):
      return ('--start-trigger=file:<path> requires an absolute path without '
              f'whitespace: {raw!r}')
    return None
  return (f'--start-trigger must be none, surface, or file:<absolute_path>: '
          f'{raw!r}')


def _clean_stale_bundle_files(bundle_dir: str, dumpsys_dir: str) -> None:
  """Removes stale bundle artifacts from a prior run in the same directory."""
  for filename in (
      'results.csv',
      'logcat.txt',
      'runner.log',
      'display.txt',
      'meminfo_start.txt',
      'meminfo_end.txt',
      'media_metrics_before.txt',
      'media_metrics_after.txt',
      'exit_info.txt',
      'manifest.json',
      'proc_samples.csv',
      'sys_samples.csv',
      'proc_list.txt',
      'audio_sink.json',
      'startup_phases.csv',
  ):
    path = os.path.join(bundle_dir, filename)
    if os.path.isfile(path):
      os.remove(path)
  if os.path.isdir(dumpsys_dir):
    for entry in os.listdir(dumpsys_dir):
      if entry.endswith('.txt') and (entry.startswith('iter_') or
                                     entry.startswith('anomaly_iter_')):
        os.remove(os.path.join(dumpsys_dir, entry))


def _parse_args(argv: Sequence[str]) -> argparse.Namespace:
  """Parses and validates command-line flags."""
  parser = argparse.ArgumentParser(
      description=(
          'Run SbPlayerEnduranceTest.DISABLED_CreateDestroy on an Android '
          'device and collect a diagnostic bundle.'))
  parser.add_argument(
      '-d',
      '--serial',
      '--device',
      dest='serial',
      required=True,
      help='Target adb device serial.')
  parser.add_argument(
      '--runner',
      default='out/android-arm_qa/bin/run_player_benchmarks',
      help='Path to the generated run_player_benchmarks wrapper script.')
  parser.add_argument(
      '--bundle-dir',
      required=True,
      help='Host output directory for the run bundle.')
  parser.add_argument(
      '--iterations',
      type=int,
      default=1000,
      help='Number of endurance iterations to run (default: 1000).')
  parser.add_argument(
      '--gap-ms',
      type=int,
      default=0,
      help='Sleep duration in ms between destroy and next create (default: 0).')
  parser.add_argument(
      '--video',
      default='vertical_1080p_24_fps_399_av1.dmp',
      help='Video .dmp filename, or comma-separated list of .dmp clips.')
  parser.add_argument(
      '--audio',
      default='beneath_the_canopy_aac_stereo.dmp',
      help='Audio .dmp filename, or empty string "" for video-only playback.')
  parser.add_argument(
      '--output-mode',
      choices=('punch_out', 'decode_to_texture'),
      default='punch_out',
      help='SbPlayer output mode (default: punch_out).')
  parser.add_argument(
      '--color-mode',
      choices=('default', 'hdr10', 'bt601', 'abr_bt709_bt601'),
      default='default',
      help='Color metadata override mode (default: default).')
  parser.add_argument(
      '--experimental-features',
      default='',
      help='Comma-separated Key=<int> Starboard experimental feature overrides.'
  )
  parser.add_argument(
      '--seeks',
      type=int,
      default=0,
      help='Number of seeks per iteration before teardown (default: 0).')
  parser.add_argument(
      '--playback-ms',
      type=int,
      default=0,
      help=('Wall time in ms to keep each player playing after it presents, '
            'looping the clip (default: 0, destroy immediately).'))
  parser.add_argument(
      '--proc-sample-interval-sec',
      type=float,
      default=_DEFAULT_PROC_SAMPLE_INTERVAL_SEC,
      help=('Interval in seconds between samples of codec service CPU time '
            'and system memory; 0 disables (default: 5).'))
  parser.add_argument(
      '--keep-awake-interval-sec',
      type=float,
      default=_DEFAULT_KEEP_AWAKE_INTERVAL_SEC,
      help=('Interval in seconds between the KEYCODE_WAKEUP key events sent '
            'during the run, before each of which the wakefulness is '
            'recorded; 0 disables (default: 240).'))
  parser.add_argument(
      '--hang-timeout-ms',
      type=int,
      default=30000,
      help='Watchdog timeout in ms per blocking player step (default: 30000).')
  parser.add_argument(
      '--runner-timeout',
      type=int,
      default=0,
      help='Shard timeout in seconds; 0 auto-scales from iterations.')
  parser.add_argument(
      '--snapshot-every',
      type=int,
      default=50,
      help='Capture periodic dumpsys every N iterations; 0 disables.')
  parser.add_argument(
      '--anomaly-ms',
      type=float,
      default=1500.0,
      help='Latency threshold in ms for anomaly snapshots; 0 disables.')
  parser.add_argument(
      '--reboot-before',
      action='store_true',
      help='Reboot the device and wait for boot completion before starting.')
  parser.add_argument(
      '--stop-package',
      action='append',
      default=[],
      help='Package name(s) (repeatable or comma-separated) to force-stop.')
  parser.add_argument(
      '--max-video-resolution',
      default='',
      help=('Maximum video resolution set for the players, as '
            '<width>x<height> (for example 1920x1920), passed on the way the '
            'media pipeline passes a `max_video_resolution`; empty sets none '
            '(default: empty).'))
  parser.add_argument(
      '--feed-first-write-delay-ms',
      type=int,
      default=0,
      help=('Hold back every sample until this many ms after each seek, the '
            'one that starts a player included (default: 0).'))
  parser.add_argument(
      '--feed-samples-per-write',
      type=int,
      default=0,
      help=('Largest number of samples in one write of a stream; 0 leaves it '
            'to the player (default: 0).'))
  parser.add_argument(
      '--feed-write-interval-ms',
      type=int,
      default=0,
      help=('Shortest time in ms between two writes of the same stream '
            '(default: 0).'))
  parser.add_argument(
      '--abort-phase',
      choices=_ABORT_PHASES,
      default='none',
      help=('Stress Mode 1: destroy player mid-phase on selected iterations '
            '(default: none).'))
  parser.add_argument(
      '--abort-delay-ms',
      type=int,
      default=0,
      help=('Stress Mode 1: sleep in ms inside the aborted phase before '
            'SbPlayerDestroy (0..5000, default: 0).'))
  parser.add_argument(
      '--abort-every',
      type=int,
      default=1,
      help='Stress Mode 1: abort every Nth iteration (>= 1, default: 1).')
  parser.add_argument(
      '--present-timeout-ms',
      type=int,
      default=0,
      help=('Stress Mode 2: wall-clock deadline in ms for presenting before '
            'abandoning the player; 0 uses default timeout (0..30000).'))
  parser.add_argument(
      '--abandon-retries',
      type=int,
      default=0,
      help=('Stress Mode 2: number of following iterations to run as a '
            '0 ms-gap retry burst (with --abort-phase suppressed and burst '
            'cleared on ok) after an abandoned or failed iteration '
            '(0..5, default: 0).'))
  parser.add_argument(
      '--seek-zero-every',
      type=int,
      default=0,
      help=('Stress Mode 3: after presenting, SbPlayerSeek(0) on every Nth '
            'iteration (0 disables; on Android API < 34, pass '
            '--experimental-features Media.EnableFlushDuringSeek=1 to flush '
            'MediaCodec instead of tearing it down, default: 0).'))
  parser.add_argument(
      '--memory-ballast-mb',
      type=int,
      default=0,
      help=('Stress Mode 5: resident anonymous memory ballast in MiB held '
            'with a 200 MiB MemAvailable floor (0..2048, default: 0).'))
  parser.add_argument(
      '--cpu-load-threads',
      type=int,
      default=0,
      help=('Stress Mode 5: background nice(+5) CPU worker threads '
            '(0..8, default: 0).'))
  parser.add_argument(
      '--cpu-duty-pct',
      type=int,
      default=75,
      help=('Stress Mode 5: duty cycle percent for --cpu-load-threads '
            '(1..100, default: 75).'))
  parser.add_argument(
      '--switch-videos',
      default='',
      help=('In-player ABR resolution switch ladder: comma-separated list of '
            'same-codec .dmp clips cycled during --playback-ms > 0 every '
            '--switch-every-ms ms (requires --switch-every-ms > 0; clips '
            'exceeding --max-video-resolution trigger '
            'kSbPlayerErrorCapabilityChanged as a real playback_error; '
            'default: off).'))
  parser.add_argument(
      '--switch-every-ms',
      type=int,
      default=0,
      help=('In-player ABR resolution switch interval in ms of media time '
            'during --playback-ms > 0 (requires --switch-videos; 0 disables, '
            'default: 0).'))
  parser.add_argument(
      '--concurrent-mode',
      choices=_CONCURRENT_MODES,
      default='none',
      help=('Two-decoder overlap stress mode (test-only; NOT a state the '
            'production web app creates on purpose). "holder" keeps a second '
            'video-only SDR decode_to_texture hardware decoder actively '
            'decoding in the background while the main player runs; "overlap" '
            'creates player N+1 before destroying player N (alternating '
            'punch_out and decode_to_texture so both coexist). Default: none.'))
  parser.add_argument(
      '--holder-video',
      default='',
      help=('Single .dmp video clip decoded by the background holder player '
            '(requires --concurrent-mode=holder; defaults to the first --video '
            'clip when omitted).'))
  parser.add_argument(
      '--holder-recreate-every',
      type=int,
      default=0,
      help=('Destroy and recreate the background holder player every N main '
            'iterations (requires --concurrent-mode=holder; 0 keeps one '
            'long-lived holder for the whole run, default: 0).'))
  parser.add_argument(
      '--overlap-ms',
      type=int,
      default=0,
      help=('Overlap timing for --concurrent-mode=overlap (-5000..30000, '
            'default: 0). >0 holds player N alive for N ms after N+1 starts '
            'presenting before destroying N on the main thread; 0 destroys N '
            'immediately after N+1 presents; <0 destroys N on a background '
            'thread concurrently with creating N+1 (-1 starts simultaneously, '
            '<-1 gives teardown |overlap_ms| ms head start before create).'))
  parser.add_argument(
      '--min-presented-ratio',
      type=float,
      default=0.0,
      help=('Minimum ratio (0..1) of output video frames to due frames during '
            'playback before marking an iteration as a playback_video_stalled '
            'failure (uses dumpsys media.metrics frames-rendered or '
            'latency.n+latency.unknown when available, falling back to '
            'in-process input-sample consumption; 0 disables failure marking '
            'while still recording the columns; default: 0).'))
  parser.add_argument(
      '--start-trigger',
      default='none',
      help=(
          'Block before selected iterations until a trigger fires while '
          'holding no decoder and minimal memory: "none" (default), '
          '"surface" (wait until the Android video surface returns after '
          'being lost at least once, i.e. activity background -> foreground), '
          'or "file:<absolute_path>" (wait until the file appears on device '
          'and delete it).'))
  parser.add_argument(
      '--trigger-every',
      type=int,
      default=0,
      help=('Start-trigger cadence when --start-trigger is set: 0 waits only '
            'before iteration 0; N >= 1 waits before every iteration i with '
            'i %% N == 0 (1 = every iteration; default: 0).'))
  parser.add_argument(
      '--trigger-timeout-ms',
      type=int,
      default=_DEFAULT_TRIGGER_TIMEOUT_MS,
      help=('Timeout in ms while waiting for --start-trigger (1..3600000, '
            f'default: {_DEFAULT_TRIGGER_TIMEOUT_MS}).'))
  parser.add_argument(
      '--logcat-mode',
      choices=_LOGCAT_MODES,
      default='stream',
      help=('How logcat.txt is captured: "stream" runs `adb logcat` for the '
            'whole run; "dump" keeps no stream open during the run and reads '
            'the device\'s log buffer once at the end, which loses the start '
            'of the log if the buffer wraps (default: stream).'))
  parser.add_argument(
      '--logcat-buffer-size',
      default=_DEFAULT_LOGCAT_BUFFER_SIZE,
      help=('Size the device\'s log buffers are set to before the run with '
            '`logcat -G`, as a number with an optional K or M suffix '
            '(default: 16M).'))
  parser.add_argument('--adb', default='adb', help='Path to the adb binary.')

  args = parser.parse_args(argv)
  if not _LOGCAT_BUFFER_SIZE_RE.match(args.logcat_buffer_size):
    parser.error('--logcat-buffer-size must be like 16M, 512K or 1048576')
  if args.iterations < 1:
    parser.error('--iterations must be >= 1')
  if args.gap_ms < 0:
    parser.error('--gap-ms must be >= 0')
  if not args.video.strip():
    parser.error('--video must not be empty')
  if args.seeks < 0:
    parser.error('--seeks must be >= 0')
  if args.playback_ms < 0:
    parser.error('--playback-ms must be >= 0')
  if args.max_video_resolution and not _MAX_VIDEO_RESOLUTION_RE.match(
      args.max_video_resolution):
    parser.error('--max-video-resolution must be <width>x<height>')
  if not 0 <= args.feed_first_write_delay_ms <= 2000:
    parser.error('--feed-first-write-delay-ms must be from 0 to 2000')
  if args.feed_samples_per_write < 0:
    parser.error('--feed-samples-per-write must be >= 0')
  if not 0 <= args.feed_write_interval_ms <= 1000:
    parser.error('--feed-write-interval-ms must be from 0 to 1000')
  if not 0 <= args.abort_delay_ms <= 5000:
    parser.error('--abort-delay-ms must be from 0 to 5000')
  if args.abort_every < 1:
    parser.error('--abort-every must be >= 1')
  if not 0 <= args.present_timeout_ms <= 30000:
    parser.error('--present-timeout-ms must be from 0 to 30000')
  if not 0 <= args.abandon_retries <= 5:
    parser.error('--abandon-retries must be from 0 to 5')
  if args.seek_zero_every < 0:
    parser.error('--seek-zero-every must be >= 0')
  if not 0 <= args.memory_ballast_mb <= 2048:
    parser.error('--memory-ballast-mb must be from 0 to 2048')
  if not 0 <= args.cpu_load_threads <= 8:
    parser.error('--cpu-load-threads must be from 0 to 8')
  if not 1 <= args.cpu_duty_pct <= 100:
    parser.error('--cpu-duty-pct must be from 1 to 100')
  if args.switch_every_ms < 0:
    parser.error('--switch-every-ms must be >= 0')
  if args.switch_videos:
    for part in args.switch_videos.split(','):
      if not part or any(ch.isspace() for ch in part):
        parser.error('--switch-videos has empty or whitespace clip entry in '
                     f'{args.switch_videos!r}')
    if args.switch_every_ms <= 0:
      parser.error('--switch-every-ms must be > 0 when --switch-videos is set')
  elif args.switch_every_ms > 0:
    parser.error('--switch-videos must be set when --switch-every-ms > 0')
  if args.holder_video:
    if ',' in args.holder_video or any(
        ch.isspace() for ch in args.holder_video):
      parser.error('--holder-video must be a single .dmp filename without '
                   f'commas or whitespace: {args.holder_video!r}')
    if args.concurrent_mode != 'holder':
      parser.error('--holder-video requires --concurrent-mode=holder')
  if args.holder_recreate_every < 0:
    parser.error('--holder-recreate-every must be >= 0')
  if args.holder_recreate_every > 0 and args.concurrent_mode != 'holder':
    parser.error('--holder-recreate-every requires --concurrent-mode=holder')
  if not -5000 <= args.overlap_ms <= 30000:
    parser.error('--overlap-ms must be from -5000 to 30000')
  if args.overlap_ms != 0 and args.concurrent_mode != 'overlap':
    parser.error('--overlap-ms requires --concurrent-mode=overlap')
  if args.concurrent_mode == 'overlap' and args.color_mode == 'hdr10':
    parser.error('--color-mode=hdr10 is not supported with '
                 '--concurrent-mode=overlap (Android decode_to_texture does '
                 'not support HDR)')
  if (not math.isfinite(args.min_presented_ratio) or
      not 0.0 <= args.min_presented_ratio <= 1.0):
    parser.error('--min-presented-ratio must be finite and in [0, 1]')
  trigger_error = _validate_start_trigger_spec(args.start_trigger)
  if trigger_error is not None:
    parser.error(trigger_error)
  if args.trigger_every < 0:
    parser.error('--trigger-every must be >= 0')
  if not 1 <= args.trigger_timeout_ms <= 3600000:
    parser.error('--trigger-timeout-ms must be from 1 to 3600000')
  if args.start_trigger == 'none':
    if args.trigger_every > 0:
      parser.error('--trigger-every requires --start-trigger')
    if args.trigger_timeout_ms != _DEFAULT_TRIGGER_TIMEOUT_MS:
      parser.error('--trigger-timeout-ms requires --start-trigger')
  if (not math.isfinite(args.proc_sample_interval_sec) or
      args.proc_sample_interval_sec < 0):
    parser.error('--proc-sample-interval-sec must be finite and >= 0')
  if (not math.isfinite(args.keep_awake_interval_sec) or
      args.keep_awake_interval_sec < 0):
    parser.error('--keep-awake-interval-sec must be finite and >= 0')
  if args.hang_timeout_ms < 1:
    parser.error('--hang-timeout-ms must be >= 1')
  if args.runner_timeout < 0:
    parser.error('--runner-timeout must be >= 0')
  if args.snapshot_every < 0:
    parser.error('--snapshot-every must be >= 0')
  if not math.isfinite(args.anomaly_ms) or args.anomaly_ms < 0:
    parser.error('--anomaly-ms must be finite and >= 0')
  return args


def _build_runner_command(
    *,
    runner_path: str,
    args: argparse.Namespace,
    shard_timeout_sec: int,
    remote_csv_path: str,
    adb_path: str,
    json_results_path: Optional[str] = None,
) -> List[str]:
  """Builds the host `run_player_benchmarks` command line."""
  cmd = [
      runner_path,
      '-d',
      args.serial,
      '-v',
      '-t',
      str(shard_timeout_sec),
      '--num-retries',
      '0',
      '--adb-path',
      adb_path,
      '--gtest_also_run_disabled_tests',
      f'--gtest_filter={_TEST_FILTER}',
  ]
  # Note: do not pass --isolated-script-test-output here; Starboard gtest
  # binaries use plain GoogleTest rather than Chromium's TestSuite JSON writer,
  # so local_device_gtest_run.py would fail trying to pull a nonexistent JSON
  # file from the device. Pairing --json-results-file with SWARMING_SERVER=''
  # in _build_runner_env() keeps stdout gtest parsing intact while disabling
  # LocalOutputManager's 1-second TEST_RESULTS_* directory creation.
  if json_results_path:
    cmd.extend(['--json-results-file', json_results_path])

  test_flags = [
      f'--endurance_iterations={args.iterations}',
      f'--endurance_gap_ms={args.gap_ms}',
      f'--endurance_video={args.video}',
      f'--endurance_audio={args.audio}',
      f'--endurance_output_mode={args.output_mode}',
      f'--endurance_color_mode={args.color_mode}',
      f'--endurance_seeks={args.seeks}',
      f'--endurance_hang_timeout_ms={args.hang_timeout_ms}',
      f'--endurance_csv={remote_csv_path}',
  ]
  # Only passed when set, so that a binary built before the flag existed
  # still runs cells without a playback phase.
  if args.playback_ms > 0:
    test_flags.append(f'--endurance_playback_ms={args.playback_ms}')
  for feed_option in _FEED_OPTIONS:
    feed_value = getattr(args, feed_option, 0)
    if feed_value > 0:
      test_flags.append(f'--endurance_{feed_option}={feed_value}')
  if getattr(args, 'max_video_resolution', ''):
    test_flags.append(
        f'--endurance_max_video_resolution={args.max_video_resolution}')
  if getattr(args, 'abort_phase', 'none') != 'none':
    test_flags.append(f'--endurance_abort_phase={args.abort_phase}')
  if getattr(args, 'abort_delay_ms', 0) > 0:
    test_flags.append(f'--endurance_abort_delay_ms={args.abort_delay_ms}')
  if getattr(args, 'abort_every', 1) != 1:
    test_flags.append(f'--endurance_abort_every={args.abort_every}')
  if getattr(args, 'present_timeout_ms', 0) > 0:
    test_flags.append(
        f'--endurance_present_timeout_ms={args.present_timeout_ms}')
  if getattr(args, 'abandon_retries', 0) > 0:
    test_flags.append(f'--endurance_abandon_retries={args.abandon_retries}')
  if getattr(args, 'seek_zero_every', 0) > 0:
    test_flags.append(f'--endurance_seek_zero_every={args.seek_zero_every}')
  if getattr(args, 'memory_ballast_mb', 0) > 0:
    test_flags.append(f'--endurance_memory_ballast_mb={args.memory_ballast_mb}')
  if getattr(args, 'cpu_load_threads', 0) > 0:
    test_flags.append(f'--endurance_cpu_load_threads={args.cpu_load_threads}')
  if getattr(args, 'cpu_duty_pct', 75) != 75:
    test_flags.append(f'--endurance_cpu_duty_pct={args.cpu_duty_pct}')
  if getattr(args, 'switch_videos', ''):
    test_flags.append(f'--endurance_switch_videos={args.switch_videos}')
  if getattr(args, 'switch_every_ms', 0) > 0:
    test_flags.append(f'--endurance_switch_every_ms={args.switch_every_ms}')
  if getattr(args, 'concurrent_mode', 'none') != 'none':
    test_flags.append(f'--endurance_concurrent_mode={args.concurrent_mode}')
  if getattr(args, 'holder_video', ''):
    test_flags.append(f'--endurance_holder_video={args.holder_video}')
  if getattr(args, 'holder_recreate_every', 0) > 0:
    test_flags.append(
        f'--endurance_holder_recreate_every={args.holder_recreate_every}')
  if (getattr(args, 'concurrent_mode', 'none') == 'overlap' and
      getattr(args, 'overlap_ms', 0) != 0):
    test_flags.append(f'--endurance_overlap_ms={args.overlap_ms}')
  if getattr(args, 'min_presented_ratio', 0.0) > 0.0:
    test_flags.append(
        f'--endurance_min_presented_ratio={args.min_presented_ratio:g}')
  if getattr(args, 'start_trigger', 'none') != 'none':
    test_flags.append(f'--endurance_start_trigger={args.start_trigger}')
    if getattr(args, 'trigger_every', 0) > 0:
      test_flags.append(f'--endurance_trigger_every={args.trigger_every}')
    if getattr(args, 'trigger_timeout_ms',
               _DEFAULT_TRIGGER_TIMEOUT_MS) != _DEFAULT_TRIGGER_TIMEOUT_MS:
      test_flags.append(
          f'--endurance_trigger_timeout_ms={args.trigger_timeout_ms}')
  if args.experimental_features:
    test_flags.append(
        f'--endurance_experimental_features={args.experimental_features}')
  return cmd + ['--'] + test_flags


def _build_runner_env(
    base_env: Optional[Dict[str, str]] = None,) -> Dict[str, str]:
  """Builds the host runner environment avoiding LocalOutputManager races.

  Setting SWARMING_SERVER='' makes Chromium's local_utils.IsOnSwarming() return
  True without configuring LogDog or a GCS bucket, so output_manager_factory
  uses NoopArchivedFile instead of creating shared out/.../TEST_RESULTS_<1s_ts>
  directories and test_runner.py sets save_detailed_results=False.
  """
  env = dict(base_env if base_env is not None else os.environ)
  env.setdefault('SWARMING_SERVER', '')
  return env


def _default_spawn_lock_path() -> str:
  return os.path.join(
      tempfile.gettempdir(),
      f'cobalt_android_endurance_spawn_{os.getuid()}.lock',
  )


def _spawn_runner_staggered(
    *,
    runner_cmd: Sequence[str],
    runner_cwd: str,
    runner_log_file: Any,
    runner_env: Dict[str, str],
    lock_path: Optional[str] = None,
) -> subprocess.Popen:
  """Spawns the host runner under an inter-process lock with >=2s stagger."""
  resolved_lock = lock_path or _default_spawn_lock_path()
  with _INPROC_SPAWN_LOCK:
    fd = os.open(resolved_lock, os.O_CREAT | os.O_RDWR, 0o600)
    with os.fdopen(fd, 'r+b') as lock_file:
      fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX)
      try:
        lock_file.seek(0)
        raw_ts = lock_file.read(64).decode('utf-8', errors='replace').strip()
        if raw_ts:
          try:
            last_mono = float(raw_ts)
            now_mono = time.monotonic()
            if 0.0 <= (now_mono - last_mono) < _SPAWN_STAGGER_SEC:
              time.sleep(_SPAWN_STAGGER_SEC - (now_mono - last_mono))
          except ValueError:
            pass

        # pylint: disable=consider-using-with
        proc = subprocess.Popen(
            list(runner_cmd),
            cwd=runner_cwd,
            env=runner_env,
            stdout=runner_log_file,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        spawn_mono = time.monotonic()
        lock_file.seek(0)
        lock_file.truncate()
        lock_file.write(f'{spawn_mono:.6f}\n'.encode('utf-8'))
        lock_file.flush()
        return proc
      finally:
        fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)


def _collect_device_info(adb: AdbClient) -> Dict[str, Any]:
  """Queries standard Android build and SoC properties for manifest.json."""
  sdk_str = adb.get_prop('ro.build.version.sdk')
  try:
    sdk_int = int(sdk_str)
  except ValueError:
    sdk_int = 0
  return {
      'serial': adb.serial,
      'model': adb.get_prop('ro.product.model'),
      'manufacturer': adb.get_prop('ro.product.manufacturer'),
      'device': adb.get_prop('ro.product.device'),
      'board_platform': adb.get_prop('ro.board.platform'),
      'soc_model': adb.get_prop('ro.soc.model'),
      'hardware': adb.get_prop('ro.hardware'),
      'cpu_abi': adb.get_prop('ro.product.cpu.abi'),
      'android_release': adb.get_prop('ro.build.version.release'),
      'sdk_int': sdk_int,
      'build_id': adb.get_prop('ro.build.id'),
      'build_fingerprint': adb.get_prop('ro.build.fingerprint'),
      'boot_id': adb.get_boot_id(),
  }


def main(argv: Optional[Sequence[str]] = None) -> int:
  args = _parse_args(argv if argv is not None else sys.argv[1:])

  bundle_dir = os.path.abspath(args.bundle_dir)
  dumpsys_dir = os.path.join(bundle_dir, 'dumpsys')
  os.makedirs(dumpsys_dir, exist_ok=True)
  _clean_stale_bundle_files(bundle_dir, dumpsys_dir)

  start_utc = _iso_utc_now()
  start_mono = time.monotonic()
  stop_packages = _parse_stop_packages(args.stop_package)
  shard_timeout_sec = _compute_runner_timeout(args)
  remote_csv_name = f'endurance_{os.getpid()}_{int(time.time() * 1000)}.csv'
  remote_csv_path = f'{_REMOTE_DOWNLOAD_DIR}/{remote_csv_name}'

  device_info: Dict[str, Any] = {'serial': args.serial}
  runner_cmd: List[str] = []
  logcat_proc: Optional[subprocess.Popen] = None
  runner_proc: Optional[subprocess.Popen] = None
  monitor: Optional[CsvMonitor] = None
  sampler: Optional[ProcessSampler] = None
  keep_awake: Optional[KeepAwake] = None
  wakefulness: Dict[str, Any] = {}
  device_state: Optional[Dict[str, Any]] = None
  apk_info: Dict[str, Any] = {
      'package': _TEST_PACKAGE,
      'host_apk_path': None,
      'host_apk_sha256': None,
      'device_apk_path': None,
      'device_apk_sha256': None,
      'version_code': None,
      'last_update_time': None,
  }
  logcat_info: Dict[str, Any] = {
      'mode': args.logcat_mode,
      'buffer_size_requested': args.logcat_buffer_size,
      'reaped_orphan_logcats': {
          'before_run': [],
          'after_run': [],
      },
  }
  logcat_end_marker: Optional[str] = None
  pre_exit_info_text = ''
  post_exit_info_text = ''
  runner_exit_code: Optional[int] = None
  runner_timed_out = False
  runner_started = False
  adb_shim_path: Optional[str] = None
  setup_error: Optional[str] = None
  received_signal: Optional[int] = None
  adb: Optional[AdbClient] = None
  host_log = HostLog()

  def _on_csv_row(row: Dict[str, str]) -> None:
    # The test is about to exit: after its last iteration, or after a row
    # that the watchdog wrote, which stops it. Sample now, so that there is a
    # sample at the end of the test.
    status = (row.get('status') or '').strip()
    last_iteration = (row.get('iteration') or
                      '').strip() == str(args.iterations - 1)
    if sampler is not None and (last_iteration or status.endswith('_hung')):
      sampler.request_sample()

  def _forward_signal(signum: int, unused_frame: Any) -> None:
    nonlocal received_signal
    received_signal = signum
    if runner_proc is not None and runner_proc.poll() is None:
      try:
        os.killpg(runner_proc.pid, signum)
      except OSError:
        pass

  prev_sigint = signal.signal(signal.SIGINT, _forward_signal)
  prev_sigterm = signal.signal(signal.SIGTERM, _forward_signal)

  try:
    try:
      adb_bin = shutil.which(args.adb) or args.adb
      if not os.path.isfile(adb_bin):
        raise FileNotFoundError(f'adb binary not found: {args.adb}')
      runner_path, runner_cwd = _resolve_runner_path(args.runner)
      apk_info.update(read_host_apk_info(runner_path))
      adb = AdbClient(adb_bin=os.path.abspath(adb_bin), serial=args.serial)

      initial_state = adb.get_device_state(timeout=10.0)
      if initial_state != 'device':
        raise RuntimeError(_format_adb_state_error(adb.serial, initial_state))

      pre_boot_id = ''
      post_boot_id = ''
      if args.reboot_before and received_signal is None:
        pre_boot_id, post_boot_id = _reboot_and_wait(
            adb, abort_check=lambda: received_signal is not None)

      if received_signal is None:
        for pkg in stop_packages:
          adb.shell_text(f'am force-stop {shlex.quote(pkg)}', timeout=15.0)

        device_info = _collect_device_info(adb)
        if pre_boot_id:
          device_info['pre_reboot_boot_id'] = pre_boot_id
          device_info['post_reboot_boot_id'] = post_boot_id

        wakefulness = ensure_awake(adb, log=host_log)
        if wakefulness['awake'] is False:
          raise RuntimeError(
              f"Device {adb.serial} is not awake (wakefulness="
              f"{wakefulness['after_preflight']!r}, resumed activity="
              f"{wakefulness['resumed_activity_after_preflight']!r} after "
              f"{wakefulness['preflight_wakeups_sent']} KEYCODE_WAKEUP key "
              'events); the test would get no video surface. Wake the device '
              'and dismiss its screensaver.')

        logcat_path = os.path.join(bundle_dir, 'logcat.txt')
        runner_log_path = os.path.join(bundle_dir, 'runner.log')
        with tempfile.TemporaryDirectory() as temp_dir, \
            open(logcat_path, 'wb') as logcat_file, \
            open(runner_log_path, 'wb') as runner_log_file:
          try:
            adb_shim_path = _prepare_external_storage(
                adb=adb,
                sdk_int=device_info['sdk_int'],
                temp_dir=temp_dir,
            )
            adb.shell_text(
                f'rm -f {shlex.quote(remote_csv_path)}', timeout=15.0)

            # Reap any orphaned `adb -s <serial> logcat` left by prior runs
            # before resizing/clearing logd buffers.
            reaped_before = reap_orphan_adb_logcat(
                adb.serial, exclude_pids=set(), adb_bin=adb.adb_bin)
            logcat_info['reaped_orphan_logcats']['before_run'] = reaped_before
            if reaped_before:
              host_log('reaped orphan adb logcat before run: '
                       f"{[entry['pid'] for entry in reaped_before]}")

            # Best-effort ring buffer resize + clear before capturing logcat.
            resize = adb.run(['logcat', '-G', args.logcat_buffer_size],
                             timeout=10.0,
                             check=False)
            adb.run(['logcat', '-c'], timeout=10.0, check=False)
            logcat_info['resize_return_code'] = resize.returncode
            logcat_info['buffers_at_start'] = parse_logcat_buffers(
                _adb_quiet(adb, ['logcat', '-g'], timeout=10.0)[1])
            if args.logcat_mode == 'stream':
              # pylint: disable=consider-using-with
              logcat_proc = subprocess.Popen(
                  adb.base_cmd() + ['logcat', '-v', 'threadtime'],
                  stdout=logcat_file,
                  stderr=subprocess.STDOUT,
                  start_new_session=True,
              )

            adb.dump_to_file(
                os.path.join(bundle_dir, 'display.txt'),
                [['dumpsys', 'display'], ['dumpsys', 'window', 'displays']],
                timeout=30.0,
            )
            adb.dump_to_file(
                os.path.join(bundle_dir, 'meminfo_start.txt'),
                [['dumpsys', 'meminfo']],
                timeout=30.0,
            )
            before_mm_path = os.path.join(bundle_dir,
                                          'media_metrics_before.txt')
            adb.dump_to_file(
                before_mm_path,
                [['dumpsys', 'media.metrics']],
                timeout=30.0,
            )
            initial_mm_accepted = _read_media_metrics_accepted(before_mm_path)
            device_state = read_device_state(
                device_info, wakefulness, os.path.join(bundle_dir,
                                                       'display.txt'))
            host_log(f"device state: hdmi sink={device_state['hdmi_sink']}")

            if received_signal is None:
              monitor = CsvMonitor(
                  adb=adb,
                  remote_csv_path=remote_csv_path,
                  dumpsys_dir=dumpsys_dir,
                  snapshot_every=args.snapshot_every,
                  anomaly_ms=args.anomaly_ms,
                  on_row=_on_csv_row,
                  iterations=args.iterations,
                  initial_media_metrics_accepted=initial_mm_accepted,
              )
              monitor.start()
              if args.proc_sample_interval_sec > 0:
                sampler = ProcessSampler(
                    adb=adb,
                    bundle_dir=bundle_dir,
                    interval_sec=args.proc_sample_interval_sec,
                )
                sampler.start()
              if args.keep_awake_interval_sec > 0:
                keep_awake = KeepAwake(
                    adb=adb,
                    interval_sec=args.keep_awake_interval_sec,
                    log=host_log,
                )
                keep_awake.start()

              json_results_path = os.path.join(temp_dir, 'gtest_results.json')
              runner_cmd = _build_runner_command(
                  runner_path=runner_path,
                  args=args,
                  shard_timeout_sec=shard_timeout_sec,
                  remote_csv_path=remote_csv_path,
                  adb_path=adb_shim_path or adb.adb_bin,
                  json_results_path=json_results_path,
              )
              runner_env = _build_runner_env()
              print(f'[endurance] Starting run in {bundle_dir}...')
              header_line = f'Command: {shlex.join(runner_cmd)}\n\n'.encode(
                  'utf-8')
              runner_log_file.write(header_line)
              runner_log_file.flush()
              host_log.attach(runner_log_file)

              apk_info.update(read_host_apk_info(runner_path))
              _, pre_exit_info_text = _adb_quiet(
                  adb,
                  [
                      'shell',
                      f'dumpsys activity exit-info {shlex.quote(_TEST_PACKAGE)}'
                  ],
                  timeout=15.0,
              )
              runner_started = True
              runner_proc = _spawn_runner_staggered(
                  runner_cmd=runner_cmd,
                  runner_cwd=runner_cwd,
                  runner_log_file=runner_log_file,
                  runner_env=runner_env,
              )
              if received_signal is not None and runner_proc.poll() is None:
                try:
                  os.killpg(runner_proc.pid, received_signal)
                except OSError:
                  pass
              try:
                runner_exit_code = runner_proc.wait(timeout=shard_timeout_sec +
                                                    120)
              except subprocess.TimeoutExpired:
                runner_timed_out = True
                runner_exit_code = _terminate_process_group(
                    runner_proc, grace_sec=10.0)
                try:
                  adb.shell_text(f'am force-stop {_TEST_PACKAGE}', timeout=10.0)
                except (OSError, subprocess.SubprocessError):
                  pass
          finally:
            try:
              if runner_proc is not None:
                reaped_pgid = _reap_process_group(runner_proc.pid)
                if reaped_pgid:
                  host_log(f'reaped runner pgid {runner_proc.pid} survivors: '
                           f'{reaped_pgid}')
                try:
                  runner_proc.wait(timeout=1.0)
                except (OSError, subprocess.SubprocessError):
                  pass
              if adb is not None:
                active_logcat_pids = ({logcat_proc.pid}
                                      if logcat_proc is not None and
                                      logcat_proc.poll() is None else set())
                reaped_after = reap_orphan_adb_logcat(
                    adb.serial,
                    exclude_pids=active_logcat_pids,
                    adb_bin=adb.adb_bin)
                logcat_info['reaped_orphan_logcats']['after_run'] = reaped_after
                if reaped_after:
                  host_log('reaped orphan adb logcat after run: '
                           f"{[entry['pid'] for entry in reaped_after]}")
              if keep_awake is not None:
                keep_awake.stop()
              if runner_started and adb is not None:
                # Read before the slower collection steps below, so that it
                # reflects the state the last iterations ran in.
                wakefulness['at_end'], wakefulness['user_activity_at_end'] = (
                    read_power_state(adb))
                host_log(f"end of run: wakefulness={wakefulness['at_end']}")
              if sampler is not None:
                sampler.stop()
              if monitor is not None:
                monitor.stop()
                # Final synchronous sweep so a multiple landing right before
                # runner exit (for example iteration 99 -> iter_00100_*) is
                # never missed.
                monitor.poll_once()

              if runner_started and adb is not None:
                # Before the slower steps below, so that the buffer holds as
                # little as possible besides the test, and a stream has time
                # to deliver the marker before it is stopped.
                logcat_end_marker = f'cell-end {remote_csv_name}'
                marker_rc, _ = _adb_quiet(adb, [
                    'shell', f'log -t {_LOGCAT_MARKER_TAG} '
                    f'{shlex.quote(logcat_end_marker)}'
                ])
                if marker_rc != 0:
                  logcat_end_marker = None
                if args.logcat_mode == 'dump':
                  logcat_info['buffers_at_end'] = parse_logcat_buffers(
                      _adb_quiet(adb, ['logcat', '-g'], timeout=10.0)[1])
                  logcat_info.update(dump_logcat(adb, logcat_file))
                  host_log('logcat dumped: rc='
                           f"{logcat_info['dump_return_code']}")

              if runner_started and adb is not None:
                local_csv_path = os.path.join(bundle_dir, 'results.csv')
                try:
                  pull_proc = adb.run(['pull', remote_csv_path, local_csv_path],
                                      timeout=60.0,
                                      check=False)
                  if pull_proc.returncode != 0 and os.path.exists(
                      local_csv_path):
                    os.remove(local_csv_path)
                except (OSError, subprocess.SubprocessError):
                  if os.path.exists(local_csv_path):
                    os.remove(local_csv_path)

                try:
                  adb.shell_text(
                      f'rm -f {shlex.quote(remote_csv_path)}', timeout=15.0)
                except (OSError, subprocess.SubprocessError):
                  pass

                adb.dump_to_file(
                    os.path.join(bundle_dir, 'meminfo_end.txt'),
                    [['dumpsys', 'meminfo']],
                    timeout=30.0,
                )
                adb.dump_to_file(
                    os.path.join(bundle_dir, 'media_metrics_after.txt'),
                    [['dumpsys', 'media.metrics']],
                    timeout=30.0,
                )
                _, post_exit_info_text = _adb_quiet(
                    adb,
                    [
                        'shell',
                        ('dumpsys activity exit-info '
                         f'{shlex.quote(_TEST_PACKAGE)}')
                    ],
                    timeout=15.0,
                )
                try:
                  with open(
                      os.path.join(bundle_dir, 'exit_info.txt'),
                      'w',
                      encoding='utf-8') as exit_info_file:
                    exit_info_file.write(post_exit_info_text)
                except OSError:
                  pass
                apk_info.update(read_device_apk_info(adb, _TEST_PACKAGE))
                try:
                  end_boot_id = adb.get_boot_id()
                except (OSError, subprocess.SubprocessError):
                  end_boot_id = ''
                start_boot_id = str(device_info.get('boot_id') or '')
                device_info['end_boot_id'] = end_boot_id
                device_info['rebooted_during_run'] = bool(
                    start_boot_id and end_boot_id and
                    start_boot_id != end_boot_id)
            finally:
              host_log.detach()
              _stop_logcat_process(logcat_proc)
              logcat_proc = None
    except (OSError, subprocess.SubprocessError, RuntimeError,
            TimeoutError) as exc:
      setup_error = str(exc)
      print(f'[endurance] Error: {setup_error}', file=sys.stderr)
  finally:
    _stop_logcat_process(logcat_proc)
    signal.signal(signal.SIGINT, prev_sigint)
    signal.signal(signal.SIGTERM, prev_sigterm)

  end_utc = _iso_utc_now()
  wall_duration_sec = round(time.monotonic() - start_mono, 3)

  media_metrics_summary: Optional[Dict[str, Any]] = None
  if runner_started:
    media_metrics_summary = collect_media_metrics_facts(
        bundle_dir,
        target_uid=apk_info.get('uid'),
        min_presented_ratio=args.min_presented_ratio,
        concurrent_mode=args.concurrent_mode,
        output_mode=args.output_mode,
    )
    if media_metrics_summary.get('rows_marked_stalled', 0) > 0:
      print(
          '[endurance] Output-side media.metrics check marked '
          f"{media_metrics_summary['rows_marked_stalled']} additional row(s) "
          'as playback_video_stalled '
          f"(min_presented_ratio={args.min_presented_ratio}).",
          file=sys.stderr)

  csv_summary = _summarize_csv(os.path.join(bundle_dir, 'results.csv'))
  row_count = csv_summary['row_count']
  ok_count = csv_summary['ok_count']
  failed_count = csv_summary['failed_count']
  sec_per_iter = (
      round(wall_duration_sec / row_count, 4) if row_count > 0 else None)
  periodic_count = len(monitor.periodic_iterations) if monitor else 0
  anomaly_count = len(monitor.anomaly_snapshots) if monitor else 0

  recovered_ok_count = int(
      (media_metrics_summary or {}).get('rows_recovered_ok') or 0)
  recovered_runner_failure = (
      runner_exit_code == 1 and recovered_ok_count > 0 and
      csv_summary['csv_present'] and row_count == args.iterations and
      csv_summary['failed_count'] == 0 and not _has_unrelated_runner_failure(
          os.path.join(bundle_dir, 'runner.log'), recovered_ok_count))
  if recovered_runner_failure and media_metrics_summary is not None:
    media_metrics_summary['host_exit_code_recovered'] = True

  if received_signal is not None:
    host_exit_code = 128 + received_signal
  elif setup_error is not None:
    host_exit_code = 2
  elif runner_timed_out:
    host_exit_code = 124
  elif runner_exit_code is None:
    host_exit_code = 1
  elif runner_exit_code != 0 and not recovered_runner_failure:
    host_exit_code = runner_exit_code
  elif (not csv_summary['csv_present'] or row_count != args.iterations or
        csv_summary['failed_count'] > 0):
    host_exit_code = 1
  else:
    host_exit_code = 0

  audio_sink: Optional[Dict[str, Any]] = None
  startup_phases: Optional[Dict[str, Any]] = None
  field_signature_errors: Optional[Dict[str, Any]] = None
  player_implementation: Optional[Dict[str, Any]] = None
  process_exit_info: Optional[Dict[str, Any]] = None
  if runner_started:
    logcat_file_path = os.path.join(bundle_dir, 'logcat.txt')
    logcat_info['end_marker_written'] = logcat_end_marker is not None
    logcat_info.update(
        check_logcat_capture(logcat_file_path, row_count, logcat_end_marker,
                             (logcat_info.get('buffers_at_end') or
                              {}).get('main')))
    audio_sink = collect_audio_sink_facts(bundle_dir)
    startup_phases = collect_startup_phases(bundle_dir)
    field_signature_errors = count_field_signature_errors(logcat_file_path)
    player_implementation = count_player_implementation_lines(logcat_file_path)
    process_exit_info = classify_process_exit(
        post_exit_info_text,
        pre_text=pre_exit_info_text,
        logcat_path=logcat_file_path,
        iterations_fell_short=(row_count < args.iterations and
                               not bool(csv_summary.get('hung_stop'))),
    )
    if process_exit_info['lmk_killed']:
      print(
          '[endurance] Warning: test process was killed for low memory '
          '(lmk_killed); treat incomplete run as an LMK kill, not a codec '
          'error.',
          file=sys.stderr)
    if logcat_info['complete'] is False:
      print(
          '[endurance] Warning: logcat.txt does not cover the whole test '
          f"(mode={args.logcat_mode}, head_lost={logcat_info['head_lost']}, "
          f"tail_lost={logcat_info['tail_lost']}); counts taken from it are "
          'too low.',
          file=sys.stderr)

  if keep_awake is not None:
    wakefulness.update(keep_awake.describe())
  elif wakefulness:
    wakefulness.update({
        'keep_awake_interval_sec': 0.0,
        'not_awake_during_run': [],
    })
  # True if the device was seen asleep or showing its screensaver while the
  # test ran or right after it: iterations then fail with create_failed for
  # lack of a video surface, which says nothing about the player.
  device_not_awake = bool(
      wakefulness.get('not_awake_during_run') or
      wakefulness.get('at_end') not in (None, 'Awake'))
  wakefulness['device_not_awake'] = device_not_awake
  if device_not_awake:
    print(
        '[endurance] Warning: the device was not awake during or at the end '
        f"of the run (at_end={wakefulness.get('at_end')!r}); failed "
        'iterations may be due to that.',
        file=sys.stderr)

  manifest = {
      'bundle_dir': bundle_dir,
      'start_time_utc': start_utc,
      'end_time_utc': end_utc,
      'wall_duration_sec': wall_duration_sec,
      'seconds_per_iteration_wall': sec_per_iter,
      'host_exit_code': host_exit_code,
      'setup_error': setup_error,
      'runner_command': runner_cmd,
      'runner_exit_code': runner_exit_code,
      'runner_timed_out': runner_timed_out,
      'shard_timeout_sec': shard_timeout_sec,
      'adb_storage_shim_used': bool(adb_shim_path),
      'args': {
          'serial': args.serial,
          'runner': args.runner,
          'iterations': args.iterations,
          'gap_ms': args.gap_ms,
          'video': args.video,
          'audio': args.audio,
          'output_mode': args.output_mode,
          'color_mode': args.color_mode,
          'experimental_features': args.experimental_features,
          'seeks': args.seeks,
          'playback_ms': args.playback_ms,
          'proc_sample_interval_sec': args.proc_sample_interval_sec,
          'keep_awake_interval_sec': args.keep_awake_interval_sec,
          'hang_timeout_ms': args.hang_timeout_ms,
          'runner_timeout': args.runner_timeout,
          'snapshot_every': args.snapshot_every,
          'anomaly_ms': args.anomaly_ms,
          'reboot_before': args.reboot_before,
          'stop_packages': stop_packages,
          'logcat_mode': args.logcat_mode,
          'logcat_buffer_size': args.logcat_buffer_size,
          'max_video_resolution': args.max_video_resolution,
          'feed_first_write_delay_ms': args.feed_first_write_delay_ms,
          'feed_samples_per_write': args.feed_samples_per_write,
          'feed_write_interval_ms': args.feed_write_interval_ms,
          'abort_phase': args.abort_phase,
          'abort_delay_ms': args.abort_delay_ms,
          'abort_every': args.abort_every,
          'present_timeout_ms': args.present_timeout_ms,
          'abandon_retries': args.abandon_retries,
          'seek_zero_every': args.seek_zero_every,
          'memory_ballast_mb': args.memory_ballast_mb,
          'cpu_load_threads': args.cpu_load_threads,
          'cpu_duty_pct': args.cpu_duty_pct,
          'switch_videos': args.switch_videos,
          'switch_every_ms': args.switch_every_ms,
          'concurrent_mode': args.concurrent_mode,
          'holder_video': args.holder_video,
          'holder_recreate_every': args.holder_recreate_every,
          'overlap_ms': args.overlap_ms,
          'min_presented_ratio': args.min_presented_ratio,
          'start_trigger': args.start_trigger,
          'trigger_every': args.trigger_every,
          'trigger_timeout_ms': args.trigger_timeout_ms,
      },
      'device': device_info,
      'apk': apk_info,
      'csv': csv_summary,
      'wakefulness': wakefulness,
      'out_of_process_sampling': (sampler.describe() if sampler else {
          'enabled':
              False,
          'reason':
              ('disabled by --proc-sample-interval-sec=0'
               if args.proc_sample_interval_sec <= 0 else 'run did not start'),
      }),
      'snapshots': {
          'periodic_snapshot_count':
              periodic_count,
          'periodic_iterations':
              (sorted(monitor.periodic_iterations) if monitor else []),
          'anomaly_row_count':
              monitor.anomaly_row_count if monitor else 0,
          'anomaly_snapshot_count':
              anomaly_count,
          'anomaly_snapshots':
              monitor.anomaly_snapshots if monitor else [],
          'final_meminfo_iteration':
              (monitor.final_meminfo_iteration if monitor else None),
          'unavailable_dumpsys_services':
              (list(monitor.unavailable_services) if monitor else []),
      },
      # State of the device before the run; None if the run did not get that
      # far.
      'device_state': device_state,
      'logcat': logcat_info,
      'player_implementation': player_implementation,
      'audio_sink': audio_sink,
      'startup_phases': startup_phases,
      'media_metrics': media_metrics_summary,
      'field_error_count': (field_signature_errors['field_error_count']
                            if field_signature_errors is not None else 0),
      'field_signature_errors': field_signature_errors,
      'process_exit_info': process_exit_info,
  }
  manifest_path = os.path.join(bundle_dir, 'manifest.json')
  with open(manifest_path, 'w', encoding='utf-8') as manifest_file:
    json.dump(
        manifest, manifest_file, indent=2, sort_keys=False, allow_nan=False)
    manifest_file.write('\n')

  print(f'[endurance] Done in {wall_duration_sec:.1f}s: '
        f'host_rc={host_exit_code}, runner_rc={runner_exit_code}, '
        f'rows={row_count}/{args.iterations}, ok={ok_count}, '
        f'failed={failed_count}, periodic_snaps={periodic_count}, '
        f'anomaly_snaps={anomaly_count}')
  return host_exit_code


if __name__ == '__main__':
  sys.exit(main())
