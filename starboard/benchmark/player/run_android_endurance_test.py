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
"""Tests for run_android_endurance.py that need neither adb nor a device."""

import contextlib
import csv
import hashlib
import io
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

# pylint: disable=wrong-import-position
import run_android_endurance as endurance
import run_android_endurance_matrix as matrix

_PS_HEADER = 'PID NAME ARGS\n'
_FILLER_PROCESSES = ''.join(
    f'{pid} proc{pid} /bin/proc{pid}\n' for pid in range(1, 7))


def _stat_line(pid, utime, stime, starttime):
  """Returns a /proc/<pid>/stat line with an awkward command name."""
  return (f'{pid} (media (odd) name) S 1 {pid} 0 0 -1 4194560 100 0 0 0 '
          f'{utime} {stime} 0 0 20 0 9 0 {starttime} 1000000 2500 1844674\n')


class FakeDevice:
  """Stands in for AdbClient: answers shell commands from canned state."""

  serial = 'FAKE'

  def __init__(self):
    self.wakefulness = 'Awake'
    self.resumed_activity = 'ActivityRecord{1 u0 org.example/.Main t1}'
    self.wake_on_key = True
    self.dream_checks_left = 0
    # Checks for which `dumpsys activity` has no resumed activity line; -1
    # for always.
    self.unreadable_activity_checks = 0
    self.processes = {}  # pid -> name
    self.sample_count = 0
    self.commands = []
    self.missing_services = set()

  def shell_text(self, command, timeout=30.0):
    del timeout
    self.commands.append(command)
    if command == 'dumpsys power':
      return 0, (f'  mWakefulness={self.wakefulness}\n'
                 '  lastUserActivityTime=5000 (61000 ms ago)\n'
                 '  lastUserActivityTimeNoChangeLights=65000 (1000 ms ago)\n')
    if command == 'dumpsys activity activities':
      if self.unreadable_activity_checks != 0:
        self.unreadable_activity_checks -= 1
        return 0, '  (nothing recognizable)\n'
      activity = self.resumed_activity
      if self.dream_checks_left > 0:
        self.dream_checks_left -= 1
        activity = 'ActivityRecord{2 u0 android/.DreamActivity t2}'
      return 0, f'    topResumedActivity={activity}\n'
    if command == 'input keyevent KEYCODE_WAKEUP':
      if self.wake_on_key:
        self.wakefulness = 'Awake'
      return 0, ''
    if command.startswith('ps'):
      return 0, self._ps()
    if command.startswith('(echo @@date'):
      return 0, self._sample(command)
    return 0, ''

  def dump_to_file(self, dest_path, commands, timeout=30.0):
    del timeout
    service = commands[0][-1]
    text = (f"Can't find service: {service}\n"
            if service in self.missing_services else f'dump of {service}\n')
    with open(dest_path, 'w', encoding='utf-8') as dump_file:
      dump_file.write(text)

  def _ps(self):
    return _PS_HEADER + _FILLER_PROCESSES + ''.join(
        f'{pid} {name} {name} --flag\n'
        for pid, name in sorted(self.processes.items()))

  def _sample(self, command):
    self.sample_count += 1
    tick = self.sample_count
    out = (f'@@date\n{1700000000 + tick}.250000000\n@@clk_tck\n100\n'
           f'@@uptime\n{1000 + tick}.25 4000.00\n'
           f'@@stat\ncpu  {tick * 400} 0 0 {tick * 300} 0 0 0 0 0 0\n'
           '@@meminfo\nMemTotal:        2000000 kB\n'
           'MemAvailable:     900000 kB\n')
    for pid in sorted(
        int(part.split('/')[2])
        for part in command.split('; ')
        if part.startswith('cat /proc/') and part.endswith('/stat')):
      out += f'@@pid {pid}\n'
      if pid in self.processes:
        out += _stat_line(pid, tick * 10, tick * 5, 100000 + pid)
        out += 'VmRSS:\t   40000 kB\n'
      else:
        out += (f'cat: /proc/{pid}/stat: No such file or directory\n'
                f'grep: /proc/{pid}/status: No such file or directory\n')
    if '@@ps' in command:
      out += '@@ps\n' + self._ps()
    return out + '@@end\n'

  def key_events(self):
    return [c for c in self.commands if c.startswith('input ')]


def _wait_for(predicate, timeout=5.0):
  deadline = time.monotonic() + timeout
  while time.monotonic() < deadline:
    if predicate():
      return True
    time.sleep(0.01)
  return False


class WakeTest(unittest.TestCase):

  def setUp(self):
    patcher = mock.patch.object(endurance, '_WAKE_CHECK_INTERVAL_SEC', 0.0)
    patcher.start()
    self.addCleanup(patcher.stop)
    patcher = mock.patch.object(endurance, '_WAKE_SETTLE_TIMEOUT_SEC', 0.2)
    patcher.start()
    self.addCleanup(patcher.stop)
    self.log = []

  def test_parse_wakefulness(self):
    self.assertEqual(
        endurance.parse_wakefulness(
            '  mWakefulness=Dreaming\n  mWakefulnessChanging=false'),
        'Dreaming')
    self.assertIsNone(endurance.parse_wakefulness("Can't find service: power"))

  def test_dream_activity_detection(self):
    self.assertTrue(
        endurance.is_dream_activity(
            endurance.parse_resumed_activity(
                '  topResumedActivity=ActivityRecord{2 u0 '
                'android/com.android.internal.app.DreamActivity t2}')))
    self.assertTrue(
        endurance.is_dream_activity(
            'ActivityRecord{3 u0 com.example/.dreams.Screensaver t3}'))
    self.assertFalse(
        endurance.is_dream_activity('ActivityRecord{1 u0 org.example/.Main}'))
    self.assertFalse(endurance.is_dream_activity(None))

  def test_awake_device_still_gets_one_wakeup(self):
    device = FakeDevice()
    result = endurance.ensure_awake(device, log=self.log.append)
    self.assertEqual(result['initial'], 'Awake')
    self.assertEqual(result['preflight_wakeups_sent'], 1)
    self.assertIs(result['awake'], True)
    self.assertEqual(device.key_events(), ['input keyevent KEYCODE_WAKEUP'])
    self.assertTrue(any('KEYCODE_WAKEUP' in line for line in self.log))

  def test_waits_until_the_screensaver_activity_is_gone(self):
    device = FakeDevice()
    device.wakefulness = 'Dreaming'
    device.dream_checks_left = 3
    result = endurance.ensure_awake(device, log=self.log.append)
    self.assertEqual(result['initial'], 'Dreaming')
    self.assertIs(result['awake'], True)
    self.assertEqual(result['preflight_wakeups_sent'], 1)
    self.assertNotIn('DreamActivity',
                     result['resumed_activity_after_preflight'])
    # Three checks saw the screensaver, then two in a row did not.
    self.assertEqual(device.commands.count('dumpsys activity activities'), 5)

  def test_reports_a_device_that_does_not_wake(self):
    device = FakeDevice()
    device.wakefulness = 'Dreaming'
    device.wake_on_key = False
    result = endurance.ensure_awake(device, log=self.log.append)
    self.assertIs(result['awake'], False)
    self.assertEqual(result['preflight_wakeups_sent'], 2)
    self.assertEqual(result['after_preflight'], 'Dreaming')

  def test_parse_user_activity(self):
    self.assertEqual(
        endurance.parse_user_activity(
            '  mWakefulness=Awake\n'
            '  mLastUserActivityTime=5000 (61000 ms ago)\n'
            '  mLastUserActivityTimeNoChangeLights=65990 (now)\n'
            '  lastUserActivityTime=7 (9 ms ago)\n'), {
                'last_user_activity_time_ms': 5000,
                'last_user_activity_age_ms': 61000,
                'last_user_activity_no_change_lights_time_ms': 65990,
                'last_user_activity_no_change_lights_age_ms': 0,
            })
    self.assertEqual(
        set(endurance.parse_user_activity('mWakefulness=Awake').values()),
        {None})

  def test_preflight_records_the_last_user_activity(self):
    result = endurance.ensure_awake(FakeDevice(), log=self.log.append)
    self.assertEqual(
        result['user_activity_after_preflight']['last_user_activity_age_ms'],
        61000)
    self.assertEqual(
        result['user_activity_after_preflight']
        ['last_user_activity_no_change_lights_age_ms'], 1000)

  def test_one_of_the_two_checks_must_read_the_resumed_activity(self):
    device = FakeDevice()
    device.unreadable_activity_checks = 2
    result = endurance.ensure_awake(device, log=self.log.append)
    self.assertIs(result['awake'], True)
    self.assertTrue(result['resumed_activity_readable'])
    # Two checks could not read it; the third could, and that was enough
    # together with the one before it.
    self.assertEqual(device.commands.count('dumpsys activity activities'), 3)
    self.assertIsNotNone(result['resumed_activity_after_preflight'])

  def test_awake_is_enough_where_the_activity_is_never_readable(self):
    device = FakeDevice()
    device.unreadable_activity_checks = -1
    result = endurance.ensure_awake(device, log=self.log.append)
    self.assertIs(result['awake'], True)
    self.assertFalse(result['resumed_activity_readable'])
    self.assertEqual(result['preflight_wakeups_sent'], 1)
    self.assertEqual(device.commands.count('dumpsys activity activities'), 3)

  def test_unreadable_wakefulness_is_not_a_failure(self):
    device = FakeDevice()
    device.wakefulness = ''
    with mock.patch.object(endurance, 'parse_wakefulness', return_value=None):
      result = endurance.ensure_awake(device, log=self.log.append)
    self.assertIsNone(result['awake'])
    self.assertEqual(result['preflight_wakeups_sent'], 1)

  def test_keep_awake_pings_at_start_and_records_state_before_each(self):
    device = FakeDevice()
    keep_awake = endurance.KeepAwake(
        adb=device, interval_sec=3600.0, log=self.log.append)
    keep_awake.start()
    # Sent at once, although the interval is an hour.
    self.assertTrue(_wait_for(lambda: len(device.key_events()) == 1))
    keep_awake.stop()
    described = keep_awake.describe()
    self.assertEqual(len(described['keep_awake_pings']), 1)
    self.assertEqual(described['keep_awake_pings'][0]['wakefulness_before'],
                     'Awake')
    self.assertEqual(described['keep_awake_pings'][0]['return_code'], 0)
    self.assertEqual(described['not_awake_during_run'], [])
    self.assertTrue(any('keep-awake' in line for line in self.log))

  def test_keep_awake_records_a_device_found_not_awake(self):
    device = FakeDevice()
    device.wakefulness = 'Dreaming'
    keep_awake = endurance.KeepAwake(
        adb=device, interval_sec=0.02, log=self.log.append)
    keep_awake.start()
    self.assertTrue(_wait_for(lambda: len(device.key_events()) >= 2))
    keep_awake.stop()
    described = keep_awake.describe()
    self.assertEqual(described['keep_awake_pings'][0]['wakefulness_before'],
                     'Dreaming')
    self.assertEqual(described['keep_awake_pings'][1]['wakefulness_before'],
                     'Awake')
    self.assertEqual(len(described['not_awake_during_run']), 1)
    self.assertEqual(
        set(device.key_events()), {'input keyevent KEYCODE_WAKEUP'})


class ProcessSelectionTest(unittest.TestCase):

  def test_matches_the_process_name_not_its_arguments(self):
    listing = (
        _PS_HEADER + '600 media.codec media.codec\n'
        '601 dumpsys dumpsys media.codec\n'
        '602 sh sh -c grep mediaserver\n'
        '900 org.chromium.native_test:test_process x\n')
    selected = endurance.select_sampled_processes(
        endurance.parse_process_list(listing))
    self.assertEqual([(p['pid'], p['role'], p['name']) for p in selected],
                     [(600, 'codec', 'media.codec'),
                      (900, 'test', 'org.chromium.native_test:test_process')])

  def test_audio_hal_service_is_a_media_process(self):
    listing = (
        _PS_HEADER + '300 android.hardware.audio.service /vendor/bin/hw/x\n')
    selected = endurance.select_sampled_processes(
        endurance.parse_process_list(listing))
    self.assertEqual([(p['pid'], p['role']) for p in selected],
                     [(300, 'media')])

  def test_old_ps_format_takes_the_name_from_the_last_column(self):
    listing = ('USER PID PPID VSIZE RSS WCHAN PC NAME\n'
               'media 245 1 123 456 ffffffff 00000000 S /system/bin/mediaserver'
               '\nmediacodec 246 1 123 456 ffffffff 00000000 S media.codec\n')
    selected = endurance.select_sampled_processes(
        endurance.parse_process_list(listing))
    self.assertEqual([(p['pid'], p['role']) for p in selected],
                     [(245, 'media'), (246, 'codec')])


class SampleParsingTest(unittest.TestCase):

  def test_device_epoch_with_and_without_nanoseconds(self):
    self.assertEqual(
        endurance.parse_device_epoch('1700000000.123456789'), 1700000000.123)
    # A `date` that does not expand %N.
    self.assertEqual(endurance.parse_device_epoch('1700000000.%N'), 1700000000)
    self.assertEqual(endurance.parse_device_epoch('1700000000.N'), 1700000000)
    self.assertIsInstance(endurance.parse_device_epoch('1700000000.N'), int)
    self.assertIsNone(endurance.parse_device_epoch('date: bad format'))

  def test_sample_command_asks_for_subsecond_time_and_the_process_list(self):
    command = endurance.build_sample_command([600], 'ps -A -o PID,NAME,ARGS')
    self.assertIn('date +%s.%N', command)
    self.assertIn('echo @@ps; ps -A -o PID,NAME,ARGS', command)
    self.assertNotIn('@@ps', endurance.build_sample_command([600]))

  def test_process_fields_start_time_and_exit(self):
    sample = endurance.parse_sample_output(
        '@@date\n1700000000.5\n@@pid 600\n' + _stat_line(600, 350, 120, 4242) +
        'VmRSS:\t   40200 kB\n'
        '@@pid 900\ncat: /proc/900/stat: No such file or directory\n'
        '@@pid 901\ncat: /proc/901/stat: Permission denied\n'
        '@@ps\n' + _PS_HEADER + '600 media.codec media.codec\n@@end\n')
    self.assertEqual(sample['device_epoch_s'], 1700000000.5)
    self.assertEqual(
        sample['processes'][600], {
            'utime_ticks': 350,
            'stime_ticks': 120,
            'starttime_ticks': 4242,
            'rss_kb': 40200,
            'error': None,
            'exited': False,
        })
    self.assertTrue(sample['processes'][900]['exited'])
    self.assertFalse(sample['processes'][901]['exited'])
    self.assertIn('Permission denied', sample['processes'][901]['error'])
    self.assertEqual(sample['process_list'], [(600, 'media.codec')])

  def test_malformed_stat_does_not_raise(self):
    sample = endurance.parse_sample_output(
        '@@pid 123\n123 (bad\nname) S 1 2\n@@pid\n@@pid x\n@@end\n')
    self.assertIsNone(sample['processes'][123]['utime_ticks'])
    self.assertTrue(sample['complete'])


class ProcessSamplerTest(unittest.TestCase):

  def setUp(self):
    # pylint: disable=consider-using-with
    self.bundle = tempfile.TemporaryDirectory()
    self.addCleanup(self.bundle.cleanup)
    self.device = FakeDevice()
    self.device.processes = {512: 'surfaceflinger', 601: 'media.swcodec'}

  def _rows(self):
    with open(
        os.path.join(self.bundle.name, 'proc_samples.csv'),
        encoding='utf-8') as proc_file:
      return list(csv.DictReader(proc_file))

  def _sampler(self, interval_sec=3600.0):
    sampler = endurance.ProcessSampler(
        adb=self.device, bundle_dir=self.bundle.name, interval_sec=interval_sec)
    self.addCleanup(sampler.stop)
    return sampler

  def test_processes_that_appear_are_sampled_from_the_next_sample(self):
    sampler = self._sampler()
    sampler.start()
    self.assertTrue(_wait_for(lambda: self.device.sample_count == 1))
    # Known codec and media processes exist already; a vendor codec service
    # and the test process start later.
    self.device.processes[700] = 'vendor.acme.media.c2@1.2-service'
    self.device.processes[900] = 'org.chromium.native_test:test_process'
    sampler.sample_once()  # Lists them.
    sampler.sample_once()  # Samples them.
    pids = {int(row['pid']) for row in self._rows()}
    self.assertEqual(pids, {512, 601, 700, 900})
    described = sampler.describe()
    # The arguments are listed once, for proc_list.txt, and not with every
    # sample.
    self.assertEqual(described['ps_command'], 'ps -A -o PID,NAME')
    self.assertEqual(
        sum('PID,NAME,ARGS' in command for command in self.device.commands), 1)
    self.assertTrue(
        all('echo @@ps; ps -A -o PID,NAME; echo @@end' in command
            for command in self.device.commands
            if command.startswith('(echo @@date')))
    with open(
        os.path.join(self.bundle.name, 'proc_list.txt'),
        encoding='utf-8') as list_file:
      process_list = list_file.read()
    self.assertTrue(process_list.startswith('# ps -A -o PID,NAME,ARGS\n'))
    self.assertIn('# sampled processes changed at ', process_list)
    self.assertIn('vendor.acme.media.c2@1.2-service', process_list)
    row = next(r for r in self._rows() if r['pid'] == '700')
    self.assertEqual(row['role'], 'codec')
    self.assertEqual(row['start_uptime_s'], '1007.00')
    self.assertTrue(row['device_epoch_s'].endswith('.25'))

  def test_a_process_that_exited_is_not_an_error(self):
    self.device.processes[900] = 'org.chromium.native_test:test_process'
    sampler = self._sampler()
    sampler.start()
    self.assertTrue(_wait_for(lambda: self.device.sample_count == 1))
    sampler.sample_once()
    del self.device.processes[900]
    sampler.sample_once()
    sampler.sample_once()
    described = sampler.describe()
    self.assertNotIn('test_process', described['last_errors'])
    self.assertEqual(described['failed_sample_count'], 0)
    self.assertEqual([p['pid'] for p in described['exited_processes']], [900])

  def test_request_sample_does_not_wait_for_the_interval(self):
    sampler = self._sampler(interval_sec=3600.0)
    sampler.start()
    self.assertTrue(_wait_for(lambda: self.device.sample_count == 1))
    sampler.request_sample()
    self.assertTrue(_wait_for(lambda: self.device.sample_count == 2))

  def test_csv_monitor_reports_rows(self):
    seen = []
    monitor = endurance.CsvMonitor(
        adb=self.device,
        remote_csv_path='/sdcard/x.csv',
        dumpsys_dir=self.bundle.name,
        snapshot_every=0,
        anomaly_ms=0,
        on_row=seen.append,
    )
    # pylint: disable=protected-access
    monitor._handle_row({'iteration': '4', 'status': 'ok'})
    self.assertEqual(seen, [{'iteration': '4', 'status': 'ok'}])

  def test_dumpsys_of_a_missing_service_is_not_saved(self):
    self.device.missing_services = {'media.codec'}
    monitor = endurance.CsvMonitor(
        adb=self.device,
        remote_csv_path='/sdcard/x.csv',
        dumpsys_dir=self.bundle.name,
        snapshot_every=1,
        anomaly_ms=0,
    )
    # pylint: disable=protected-access
    monitor._handle_row({'iteration': '0', 'status': 'ok'})
    monitor._handle_row({'iteration': '1', 'status': 'create_failed'})
    self.assertEqual(monitor.unavailable_services, ['media.codec'])
    self.assertEqual(
        sorted(os.listdir(self.bundle.name)), [
            'anomaly_iter_00001_create_failed_resource_manager.txt',
            'iter_00001_meminfo_pkg.txt', 'iter_00001_resource_manager.txt',
            'iter_00002_meminfo_pkg.txt', 'iter_00002_resource_manager.txt'
        ])
    self.assertEqual(monitor.anomaly_snapshots[0]['files'],
                     ['anomaly_iter_00001_create_failed_resource_manager.txt'])

  def _monitor_meminfo_files(self, iterations, snapshot_every, row_ms):
    monitor = endurance.CsvMonitor(
        adb=self.device,
        remote_csv_path='/sdcard/x.csv',
        dumpsys_dir=self.bundle.name,
        snapshot_every=snapshot_every,
        anomaly_ms=0,
        iterations=iterations,
    )
    for iteration in range(iterations):
      # pylint: disable=protected-access
      monitor._handle_row({
          'iteration': str(iteration),
          'status': 'ok',
          'start_epoch_ms': str(1700000000000 + iteration * row_ms),
      })
    files = sorted(
        name for name in os.listdir(self.bundle.name)
        if name.endswith('_meminfo_pkg.txt'))
    return monitor, files

  def test_last_meminfo_is_taken_before_the_test_process_exits(self):
    # 100 iterations of 0.3 s: the periodic snapshot at row 100 would find
    # the process gone, so the last meminfo is taken about 10 s before the
    # end, which is 33 rows before it.
    monitor, files = self._monitor_meminfo_files(
        iterations=100, snapshot_every=50, row_ms=300)
    self.assertEqual(
        files, ['iter_00050_meminfo_pkg.txt', 'iter_00067_meminfo_pkg.txt'])
    self.assertEqual(monitor.final_meminfo_iteration, 67)
    # The other snapshots of the last row are still taken.
    self.assertIn('iter_00100_resource_manager.txt',
                  os.listdir(self.bundle.name))

  def test_last_meminfo_of_long_iterations_is_at_the_second_to_last_row(self):
    monitor, files = self._monitor_meminfo_files(
        iterations=4, snapshot_every=2, row_ms=30000)
    self.assertEqual(
        files, ['iter_00002_meminfo_pkg.txt', 'iter_00003_meminfo_pkg.txt'])
    self.assertEqual(monitor.final_meminfo_iteration, 3)

  def test_unexpected_errors_do_not_escape(self):
    sampler = self._sampler()
    with mock.patch.object(
        self.device, 'shell_text', side_effect=ValueError('boom')):
      sampler.start()
      sampler.sample_once()
    self.assertIn('ValueError',
                  sampler.describe()['last_errors'].get('sampler', ''))


_FAKE_ADB = r"""#!/usr/bin/env python3
# Stand-in for adb in tests: answers from files in FAKE_ADB_STATE.
import os
import shlex
import sys
import time

state = os.environ['FAKE_ADB_STATE']
args = sys.argv[1:]


def read(name, default=''):
  try:
    with open(os.path.join(state, name), encoding='utf-8') as f:
      return f.read().strip()
  except OSError:
    return default


if args[:1] == ['devices']:
  print('List of devices attached\nFAKE\tdevice')
  sys.exit(0)
args = args[2:]  # -s SERIAL
command = ' '.join(args)
if args[0] == 'logcat':
  log_path = os.path.join(state, 'device_log')
  with open(os.path.join(state, 'logcat.log'), 'a', encoding='utf-8') as f:
    f.write(command + '\n')
  if '-g' in args:
    print('main: ring buffer is 16 MiB (' + read('log_consumed', '1 MiB') +
          ' consumed), max entry 5120 B, max payload 4068 B')
  elif '-c' in args:
    open(log_path, 'w').close()
  elif '-d' in args:
    try:
      with open(log_path, encoding='utf-8') as f:
        sys.stdout.write(f.read())
    except OSError:
      pass
  elif '-v' in args:
    # A stream: follow the device log until killed.
    offset = 0
    while True:
      try:
        with open(log_path, encoding='utf-8') as f:
          f.seek(offset)
          data = f.read()
          offset = f.tell()
      except OSError:
        data = ''
      if data:
        sys.stdout.write(data)
        sys.stdout.flush()
      time.sleep(0.05)
elif command.startswith('shell log -t '):
  if read('log_fails', '0') == '1':
    sys.exit(1)
  with open(os.path.join(state, 'device_log'), 'a', encoding='utf-8') as f:
    words = shlex.split(args[1])
    f.write('01-01 00:00:09.000     1     1 I ' + words[2] + ': ' +
            ' '.join(words[3:]) + '\n')
elif command == 'exec-out dumpsys display':
  print('Display Devices: size=1')
  print('  DisplayDeviceInfo{"HDMI Screen": uniqueId="local:0", 1920 x 1080, '
        'type EXTERNAL, address {port=0}, deviceProductInfo ' +
        read('product_info', 'null') + ', state ON, FLAG_DEFAULT_DISPLAY}')
elif args[0] == 'pull':
  try:
    with open(os.path.join(state, 'device.csv'), 'rb') as src:
      data = src.read()
  except OSError:
    sys.exit(1)
  with open(args[2], 'wb') as dst:
    dst.write(data)
elif args[0] == 'exec-out' and 'tail -c' in command:
  offset = int(command.split('tail -c +')[1].split()[0])
  try:
    with open(os.path.join(state, 'device.csv'), 'rb') as src:
      sys.stdout.buffer.write(src.read()[offset - 1:])
  except OSError:
    sys.exit(1)
elif command == 'shell dumpsys power':
  print('  mWakefulness=' + read('wakefulness', 'Awake'))
  print('  lastUserActivityTime=5000 (61000 ms ago)')
  print('  lastUserActivityTimeNoChangeLights=65000 (1000 ms ago)')
elif command == 'shell dumpsys activity activities':
  print('  topResumedActivity=ActivityRecord{1 u0 org.example/.Main t1}')
elif command == 'shell input keyevent KEYCODE_WAKEUP':
  with open(os.path.join(state, 'keys.log'), 'a', encoding='utf-8') as f:
    f.write('WAKEUP\n')
  if read('wake_on_key', '1') == '1':
    with open(os.path.join(state, 'wakefulness'), 'w', encoding='utf-8') as f:
      f.write('Awake')
elif command.startswith('shell input'):
  with open(os.path.join(state, 'keys.log'), 'a', encoding='utf-8') as f:
    f.write(command + '\n')
elif command == 'shell getprop ro.build.version.sdk':
  print('28')
elif command == 'shell echo $EXTERNAL_STORAGE':
  print('/sdcard')
elif command.startswith('shell pm path '):
  pm_val = read('pm_path', '/data/app/org.chromium.native_test-1/base.apk')
  if pm_val:
    print('package:' + pm_val)
elif command.startswith('shell sha256sum '):
  if read('deny_device_apk_sha', '0') == '1':
    sys.stderr.write('sha256sum: Permission denied\n')
    sys.exit(1)
  sha_val = read('device_apk_sha', '')
  if sha_val:
    print(sha_val + '  ' + command.split()[-1])
  else:
    sys.exit(1)
elif command.startswith('shell dumpsys package '):
  pkg_dump = read(
      'dumpsys_pkg',
      'Packages:\n  Package [org.chromium.native_test] (abc):\n'
      '    userId=10115\n'
      '    versionCode=1 minSdk=24 targetSdk=34\n'
      '    lastUpdateTime=2026-11-15 21:00:00\n')
  print(pkg_dump)
elif command in ('shell dumpsys media.metrics',
                 'exec-out dumpsys media.metrics'):
  sys.stdout.write(read('media_metrics', ''))
elif command.startswith('shell dumpsys activity exit-info '):
  sys.stdout.write(read('exit_info', ''))
elif command.startswith('shell ps'):
  print('PID NAME ARGS')
  for pid in range(1, 7):
    print(f'{pid} proc{pid} proc{pid}')
  print('600 media.codec media.codec')
elif command.startswith('shell (echo @@date'):
  now = time.time()
  print(f'@@date\n{now:.9f}\n@@clk_tck\n100\n@@uptime\n{now - 1e9:.2f} 1.0')
  print('@@stat\ncpu  100 0 0 300 0 0 0 0 0 0')
  print('@@meminfo\nMemTotal: 2000000 kB\nMemAvailable: 900000 kB')
  if '/proc/600/stat' in command:
    print('@@pid 600\n600 (media.codec) S 1 600 0 0 -1 0 0 0 0 0 7 3 0 0 20 0 '
          '9 0 500 1 1 1\nVmRSS:\t 40000 kB')
  print('@@ps\nPID NAME ARGS')
  for pid in range(1, 7):
    print(f'{pid} proc{pid} proc{pid}')
  print('600 media.codec media.codec\n@@end')
"""

_FAKE_RUNNER = """#!/bin/bash
# Stand-in for run_player_benchmarks: writes the CSV the test would write.
sleep 0.3
log() {
  printf '01-01 00:00:0%s.000   700   701 I starboard: [%s/701:INFO:%s] %s\\n' \\
      "$1" "$2" "$3" "$4" >> "$FAKE_ADB_STATE/device_log"
}
log 0 Thread-2 'player_endurance_test.cc(660)' \\
    'Endurance experimental features: none, color_mode: default'
if [ -n "$FAKE_LOG_WRAPS" ]; then
  # As the Chromium test runner does, and then the buffer wraps.
  : > "$FAKE_ADB_STATE/device_log"
fi
if [ -n "$FAKE_CUSTOM_CSV" ]; then
  printf '%s' "$FAKE_CUSTOM_CSV" > "$FAKE_ADB_STATE/device.csv"
  if [ -n "$FAKE_AFTER_MEDIA_METRICS" ]; then
    printf '%s' "$FAKE_AFTER_MEDIA_METRICS" > "$FAKE_ADB_STATE/media_metrics"
  fi
  if [ -n "$FAKE_RUNNER_STDOUT" ]; then
    printf '%s\\n' "$FAKE_RUNNER_STDOUT"
  fi
  log 1 Thread-2 'player_endurance_test.cc(871)' \\
      'Endurance iteration 0 (clip.dmp): ok'
  log 2 Thread-2 'player_endurance_test.cc(871)' \\
      'Endurance iteration 1 (clip.dmp): ok'
  exit "${FAKE_EXIT_CODE:-0}"
fi
printf 'iteration,status,create_to_presenting_ms,destroy_ms\\n' \\
    > "$FAKE_ADB_STATE/device.csv"
printf '0,%s,100,10\\n' "$FAKE_STATUS" >> "$FAKE_ADB_STATE/device.csv"
log 1 player_worker 'audio_track_audio_sink_type.cc(231)' \\
    'Creating audio sink starts at 0, options={}'
if [ -n "$FAKE_LOG_WRAPS_INSIDE_0" ]; then
  # The buffer wraps inside iteration 0: its sink line is gone, the line
  # logged at its end is not.
  : > "$FAKE_ADB_STATE/device_log"
fi
if [ -z "$FAKE_LOG_WRAPS" ]; then
  log 1 Thread-2 'player_endurance_test.cc(871)' \\
      'Endurance iteration 0 (clip.dmp): ok'
fi
if [ -n "$FAKE_FIELD_ERROR_LOG" ]; then
  printf '%s\\n' "$FAKE_FIELD_ERROR_LOG" >> "$FAKE_ADB_STATE/device_log"
fi
if [ -n "$FAKE_POST_EXIT_INFO" ]; then
  printf '%s' "$FAKE_POST_EXIT_INFO" > "$FAKE_ADB_STATE/exit_info"
fi
if [ -n "$FAKE_STOP_AFTER_ROW_0" ]; then
  sleep 1.0
  exit "${FAKE_EXIT_CODE:-137}"
fi
sleep 0.3
printf '1,%s,100,10\\n' "$FAKE_STATUS" >> "$FAKE_ADB_STATE/device.csv"
log 2 player_worker 'audio_track_audio_sink_type.cc(231)' \\
    'Creating audio sink starts at 0, options={}'
log 2 Thread-2 'player_endurance_test.cc(871)' \\
    'Endurance iteration 1 (clip.dmp): ok'
sleep 1.5
if [ -n "$FAKE_SLEEP_AT_END" ]; then
  printf Dreaming > "$FAKE_ADB_STATE/wakefulness"
fi
exit 0
"""


class EndToEndTest(unittest.TestCase):
  """Runs main() against stand-ins for adb and the test runner."""

  def setUp(self):
    # pylint: disable=consider-using-with
    self.temp = tempfile.TemporaryDirectory()
    self.addCleanup(self.temp.cleanup)
    self.state = os.path.join(self.temp.name, 'state')
    os.makedirs(self.state)
    self.adb = self._script('fake_adb', _FAKE_ADB)
    self.runner = self._script('fake_runner', _FAKE_RUNNER)
    self.bundle = os.path.join(self.temp.name, 'bundle')
    for name, value in (('_WAKE_CHECK_INTERVAL_SEC', 0.0),
                        ('_WAKE_SETTLE_TIMEOUT_SEC', 0.5)):
      patcher = mock.patch.object(endurance, name, value)
      patcher.start()
      self.addCleanup(patcher.stop)

  def _script(self, name, text):
    path = os.path.join(self.temp.name, name)
    with open(path, 'w', encoding='utf-8') as script:
      script.write(text)
    os.chmod(path, 0o755)
    return path

  def _set_state(self, name, value):
    with open(os.path.join(self.state, name), 'w', encoding='utf-8') as f:
      f.write(value)

  def _run(self, status='ok', extra_env=None, extra_args=()):
    env = {'FAKE_ADB_STATE': self.state, 'FAKE_STATUS': status}
    env.update(extra_env or {})
    with mock.patch.dict(os.environ, env):
      return_code = endurance.main([
          '-d', 'FAKE', '--adb', self.adb, '--runner', self.runner,
          '--bundle-dir', self.bundle, '--iterations', '2',
          '--proc-sample-interval-sec', '3600', *extra_args
      ])
    with open(
        os.path.join(self.bundle, 'manifest.json'), encoding='utf-8') as f:
      return return_code, json.load(f)

  def _keys(self):
    try:
      with open(os.path.join(self.state, 'keys.log'), encoding='utf-8') as f:
        return f.read().split('\n')[:-1]
    except OSError:
      return []

  def _read(self, name):
    with open(os.path.join(self.bundle, name), encoding='utf-8') as f:
      return f.read()

  def test_awake_device(self):
    return_code, manifest = self._run()
    self.assertEqual(return_code, 0)
    wakefulness = manifest['wakefulness']
    self.assertEqual(wakefulness['initial'], 'Awake')
    self.assertEqual(wakefulness['preflight_wakeups_sent'], 1)
    self.assertEqual(wakefulness['at_end'], 'Awake')
    self.assertFalse(wakefulness['device_not_awake'])
    for moment in ('user_activity_after_preflight', 'user_activity_at_end'):
      self.assertEqual(wakefulness[moment]['last_user_activity_age_ms'], 61000)
      self.assertEqual(
          wakefulness[moment]['last_user_activity_no_change_lights_age_ms'],
          1000)
    # One wakeup in the preflight and one when the keep-awake thread started,
    # although the run is much shorter than the interval.
    self.assertEqual(self._keys(), ['WAKEUP', 'WAKEUP'])
    self.assertEqual(len(wakefulness['keep_awake_pings']), 1)
    self.assertEqual(wakefulness['keep_awake_pings'][0]['wakefulness_before'],
                     'Awake')
    runner_log = self._read('runner.log')
    self.assertIn('wake preflight: sent KEYCODE_WAKEUP #1 (rc=0)', runner_log)
    self.assertIn('keep-awake: wakefulness=Awake, sent KEYCODE_WAKEUP (rc=0)',
                  runner_log)
    self.assertIn('end of run: wakefulness=Awake', runner_log)
    # With an interval of an hour there would be one sample at the start and
    # one at stop; the third is the one the last CSV row asked for.
    self.assertEqual(len(self._read('sys_samples.csv').splitlines()), 1 + 3)
    sampling = manifest['out_of_process_sampling']
    self.assertTrue(sampling['codec_process_cpu']['available'])
    self.assertEqual(sampling['last_errors'], {})

  def test_device_that_does_not_wake_fails_setup(self):
    self._set_state('wakefulness', 'Dreaming')
    self._set_state('wake_on_key', '0')
    return_code, manifest = self._run()
    self.assertEqual(return_code, 2)
    self.assertIn('not awake', manifest['setup_error'])
    self.assertEqual(manifest['wakefulness']['preflight_wakeups_sent'], 2)
    self.assertEqual(manifest['runner_command'], [])
    self.assertEqual(self._keys(), ['WAKEUP', 'WAKEUP'])

  def test_device_asleep_at_the_end_is_flagged(self):
    return_code, manifest = self._run(
        status='create_failed',
        extra_env={'FAKE_SLEEP_AT_END': '1'},
        extra_args=['--keep-awake-interval-sec', '0'])
    self.assertNotEqual(return_code, 0)
    self.assertEqual(manifest['wakefulness']['at_end'], 'Dreaming')
    self.assertTrue(manifest['wakefulness']['device_not_awake'])
    # Only the preflight wakeup: the pinger is off.
    self.assertEqual(self._keys(), ['WAKEUP'])

  def test_manifest_has_device_state_logcat_and_audio_sink(self):
    self._set_state(
        'product_info', 'DeviceProductInfo{name=TEST TV, manufacturerPnpId='
        'ABC, productId=1, modelYear=null, manufactureDate=ManufactureDate{'
        'week=1, year=2020}, connectionToSinkType=1}')
    return_code, manifest = self._run()
    self.assertEqual(return_code, 0)
    state = manifest['device_state']
    self.assertEqual(state['wakefulness'], 'Awake')
    self.assertIn('org.example/.Main', state['resumed_activity'])
    self.assertEqual(state['hdmi_sink']['name'], 'TEST TV')
    self.assertEqual(state['hdmi_sink']['state'], 'ON')
    self.assertTrue(state['hdmi_sink']['line'].endswith('SinkType=1}'))
    logcat = manifest['logcat']
    self.assertEqual(logcat['mode'], 'stream')
    self.assertEqual(logcat['buffers_at_start']['main']['size_bytes'],
                     16 * 1024 * 1024)
    self.assertTrue(logcat['end_marker_written'])
    self.assertTrue(logcat['end_marker_found'])
    self.assertEqual(logcat['first_iteration_logged'], 0)
    self.assertEqual(logcat['last_iteration_logged'], 1)
    self.assertTrue(logcat['complete'])
    self.assertEqual(manifest['args']['logcat_mode'], 'stream')
    audio = manifest['audio_sink']
    self.assertTrue(audio['available'])
    self.assertEqual(audio['sink'], 'audiotrack')
    self.assertEqual(audio['audiotrack']['player_sinks_created'], 2)
    self.assertEqual(
        json.loads(self._read('audio_sink.json'))['sink'], 'audiotrack')
    self.assertTrue(manifest['startup_phases']['available'])
    self.assertEqual(manifest['args']['feed_samples_per_write'], 0)
    self.assertIn('iteration,audio_codec_start_ms',
                  self._read('startup_phases.csv'))

  def test_dump_mode_opens_no_stream_and_reads_the_buffer_at_the_end(self):
    return_code, manifest = self._run(
        extra_args=['--logcat-mode', 'dump', '--logcat-buffer-size', '32M'])
    self.assertEqual(return_code, 0)
    with open(os.path.join(self.state, 'logcat.log'), encoding='utf-8') as f:
      commands = f.read().splitlines()
    self.assertEqual(commands[:3], ['logcat -G 32M', 'logcat -c', 'logcat -g'])
    self.assertEqual(commands[3:], ['logcat -g', 'logcat -d -v threadtime'])
    logcat = manifest['logcat']
    self.assertEqual(logcat['mode'], 'dump')
    self.assertEqual(logcat['dump_return_code'], 0)
    self.assertTrue(logcat['complete'])
    self.assertFalse(logcat['head_lost'])
    self.assertIn('Endurance iteration 1', self._read('logcat.txt'))
    self.assertEqual(
        manifest['audio_sink']['audiotrack']['player_sinks_created'], 2)

  def test_dump_mode_reports_a_wrapped_buffer(self):
    return_code, manifest = self._run(
        extra_env={'FAKE_LOG_WRAPS': '1'}, extra_args=['--logcat-mode', 'dump'])
    # The run itself is fine; only the log is short.
    self.assertEqual(return_code, 0)
    logcat = manifest['logcat']
    self.assertTrue(logcat['head_lost'])
    self.assertFalse(logcat['tail_lost'])
    self.assertFalse(logcat['complete'])
    self.assertEqual(logcat['first_iteration_logged'], 1)

  def test_dump_that_wrapped_inside_iteration_0_is_not_complete(self):
    # The line of iteration 0 is there, the line from before it is not, and
    # one of the two sink lines is lost.
    _, manifest = self._run(
        extra_env={'FAKE_LOG_WRAPS_INSIDE_0': '1'},
        extra_args=['--logcat-mode', 'dump'])
    logcat = manifest['logcat']
    self.assertEqual(logcat['first_iteration_logged'], 0)
    self.assertFalse(logcat['start_line_found'])
    self.assertTrue(logcat['head_lost'])
    self.assertFalse(logcat['complete'])
    self.assertEqual(
        manifest['audio_sink']['audiotrack']['player_sinks_created'], 1)

  def test_dump_of_a_full_buffer_is_not_complete(self):
    # Every line is there, but the buffer was full when it was read: logd
    # may have dropped lines of another process.
    self._set_state('log_consumed', '15 MiB')
    _, manifest = self._run(extra_args=['--logcat-mode', 'dump'])
    logcat = manifest['logcat']
    self.assertTrue(logcat['start_line_found'])
    self.assertTrue(logcat['buffer_full_at_end'])
    self.assertTrue(logcat['head_lost'])
    self.assertFalse(logcat['complete'])

  def test_stream_mode_ignores_the_buffer_fill(self):
    self._set_state('log_consumed', '15 MiB')
    _, manifest = self._run()
    self.assertIsNone(manifest['logcat']['buffer_full_at_end'])
    self.assertTrue(manifest['logcat']['complete'])

  def test_missing_end_marker_cannot_tell_the_tail(self):
    self._set_state('log_fails', '1')
    _, manifest = self._run()
    logcat = manifest['logcat']
    self.assertFalse(logcat['end_marker_written'])
    self.assertIsNone(logcat['end_marker_found'])
    # The last iteration's line is there, so the tail is still judged.
    self.assertFalse(logcat['tail_lost'])

  def test_startup_phases_exception_does_not_abort_manifest_creation(self):
    with mock.patch.object(
        endurance.endurance_startup_phases,
        'extract_from_file',
        side_effect=IndexError('list index out of range')):
      return_code, manifest = self._run()
    self.assertEqual(return_code, 0)
    self.assertFalse(manifest['startup_phases']['available'])
    self.assertIn('IndexError: list index out of range',
                  manifest['startup_phases']['error'])
    self.assertIn('startup phase extraction failed',
                  manifest['startup_phases']['reason'])

  def test_apk_metadata_recorded_and_handles_unreadable_device_apk(self):
    apk_dir = os.path.join(self.temp.name, 'player_benchmarks_apk')
    os.makedirs(apk_dir)
    apk_path = os.path.join(apk_dir, 'player_benchmarks-debug.apk')
    apk_bytes = b'fake-apk-payload-round2'
    with open(apk_path, 'wb') as apk_file:
      apk_file.write(apk_bytes)
    expected_sha = hashlib.sha256(apk_bytes).hexdigest()

    self._set_state('device_apk_sha', expected_sha)
    return_code, manifest = self._run()
    self.assertEqual(return_code, 0)
    apk = manifest['apk']
    self.assertEqual(apk['package'], 'org.chromium.native_test')
    self.assertEqual(apk['host_apk_path'], apk_path)
    self.assertEqual(apk['host_apk_sha256'], expected_sha)
    self.assertEqual(apk['device_apk_path'],
                     '/data/app/org.chromium.native_test-1/base.apk')
    self.assertEqual(apk['device_apk_sha256'], expected_sha)
    self.assertEqual(apk['version_code'], 1)
    self.assertEqual(apk['last_update_time'], '2026-11-15 21:00:00')

    # On a locked-down user build that denies reading /data/app/..., device
    # sha256sum fails gracefully to None while host sha256 and package info
    # stay recorded.
    self._set_state('deny_device_apk_sha', '1')
    return_code, manifest_denied = self._run()
    self.assertEqual(return_code, 0)
    self.assertEqual(manifest_denied['apk']['host_apk_sha256'], expected_sha)
    self.assertIsNone(manifest_denied['apk']['device_apk_sha256'])
    self.assertEqual(manifest_denied['apk']['version_code'], 1)

  def test_manifest_records_before_and_after_orphan_logcat_reaps(self):
    before_entry = [{
        'pid': 9101,
        'argv': ['adb', '-s', 'FAKE', 'logcat'],
        'sigkill': False
    }]
    after_entry = [{
        'pid': 9102,
        'argv': ['adb', '-s', 'FAKE', 'logcat'],
        'sigkill': True
    }]
    with mock.patch.object(
        endurance,
        'reap_orphan_adb_logcat',
        side_effect=[before_entry, after_entry]) as mock_reap:
      return_code, manifest = self._run()
    self.assertEqual(return_code, 0)
    self.assertEqual(mock_reap.call_count, 2)
    # In stream mode, after_run excludes our own active `logcat_proc.pid`.
    self.assertEqual(mock_reap.call_args_list[0].kwargs['exclude_pids'], set())
    self.assertEqual(len(mock_reap.call_args_list[1].kwargs['exclude_pids']), 1)
    self.assertEqual(manifest['logcat']['reaped_orphan_logcats'], {
        'before_run': before_entry,
        'after_run': after_entry,
    })
    runner_log = self._read('runner.log')
    self.assertIn('reaped orphan adb logcat before run: [9101]', runner_log)
    self.assertIn('reaped orphan adb logcat after run: [9102]', runner_log)

  def test_expected_stress_status_run_exits_zero_without_anomalies(self):
    rc, manifest = self._run(
        status='aborted_preroll',
        extra_args=['--abort-phase', 'preroll', '--abort-delay-ms', '10'],
    )
    self.assertEqual(rc, 0)
    self.assertEqual(manifest['csv']['ok_count'], 0)
    self.assertEqual(manifest['csv']['expected_stress_count'], 2)
    self.assertEqual(manifest['csv']['failed_count'], 0)
    self.assertEqual(manifest['snapshots']['anomaly_row_count'], 0)
    self.assertEqual(manifest['args']['abort_phase'], 'preroll')
    self.assertEqual(manifest['args']['abort_delay_ms'], 10)

  def test_new_low_memory_exit_info_classified_as_lmk_killed(self):
    post_exit = ('Activity Manager Process Exit Info:\n'
                 '  ApplicationExitInfo #0:\n'
                 '    timestamp=2026-11-16 16:00:05.000\n'
                 '    pid=700\n'
                 '    process=org.chromium.native_test:test_process\n'
                 '    reason=3 (LOW_MEMORY)\n'
                 '    subreason=0 (UNKNOWN)\n'
                 '    pss=420MB\n'
                 '    rss=480MB\n'
                 '    description=low memory\n')
    rc, manifest = self._run(
        extra_env={
            'FAKE_POST_EXIT_INFO':
                post_exit,
            'FAKE_STOP_AFTER_ROW_0':
                '1',
            'FAKE_EXIT_CODE':
                '137',
            'FAKE_FIELD_ERROR_LOG': (
                '01-01 00:00:01.500   700   701 E starboard: '
                'Failed to reinitialize codec with error: start failed'),
        })
    self.assertEqual(rc, 137)
    self.assertTrue(os.path.isfile(os.path.join(self.bundle, 'exit_info.txt')))
    self.assertTrue(manifest['process_exit_info']['lmk_killed'])
    self.assertEqual(manifest['field_error_count'], 1)

    inspected = matrix.inspect_bundle(self.bundle, expected_iterations=2)
    self.assertFalse(inspected['complete'])
    self.assertEqual(inspected['incomplete_reason'], 'lmk_killed')
    self.assertTrue(inspected['lmk_killed'])
    self.assertEqual(inspected['field_error_count'], 1)

  def test_preexisting_low_memory_exit_info_ignored_when_run_succeeds(self):
    stale_exit = ('Activity Manager Process Exit Info:\n'
                  '  ApplicationExitInfo #0:\n'
                  '    timestamp=2026-11-16 15:00:00.000\n'
                  '    pid=555\n'
                  '    process=org.chromium.native_test:test_process\n'
                  '    reason=3 (LOW_MEMORY)\n')
    self._set_state('exit_info', stale_exit)
    rc, manifest = self._run()
    self.assertEqual(rc, 0)
    self.assertFalse(manifest['process_exit_info']['lmk_killed'])
    inspected = matrix.inspect_bundle(self.bundle, expected_iterations=2)
    self.assertTrue(inspected['complete'])
    self.assertFalse(inspected['lmk_killed'])

  def test_silent_zero_render_marks_stalled_and_fails_host_exit_code(self):
    # Input consumed 240 on both rows, C++ wrote status=ok, but media.metrics
    # shows 0 frames rendered on iter 0 and 215 on iter 1 -> host_exit_code=1.
    s0 = 1794949434000
    e0 = s0 + 10400
    s1 = e0 + 1
    e1 = s1 + 10400
    custom_csv = (
        '# output_mode: punch_out\n# concurrent_mode: none\n'
        'iteration,start_time,start_epoch_ms,video,status,error_code,'
        'error_message,playback_dropped_video_frames,end_epoch_ms,'
        'playback_video_frames_due,playback_video_frames_presented,'
        'playback_video_first_frame_only,playback_video_samples_written,'
        'playback_video_samples_consumed,'
        'playback_video_samples_consumed_preroll\n'
        f'0,2026-11-17 21:03:54.000,{s0},wide.dmp,ok,,,0,{e0},'
        '223,223,0,240,240,35\n'
        f'1,2026-11-17 21:04:04.401,{s1},wide.dmp,ok,,,0,{e1},'
        '223,223,0,240,240,35\n')
    before_mm = ('Metrics Summary:\n'
                 'Records Discarded: 10 (by Count: 10 by Expiration: 0)\n'
                 '  1: {codec, (11-17 21:00:00.000), (10115, 0, 10115), '
                 '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
                 'android.media.mediacodec.encoder=0, '
                 'android.media.mediacodec.frames-rendered=72, '
                 'android.media.mediacodec.id=100, '
                 'android.media.mediacodec.lifetimeMs=3200, '
                 'android.media.mediacodec.mode=video)}\n')
    after_mm = (
        before_mm + '  2: {codec, (11-17 21:04:04.415), (10115, 0, 10115), '
        '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
        'android.media.mediacodec.encoder=0, '
        'android.media.mediacodec.frames-dropped=0, '
        'android.media.mediacodec.frames-released=1, '
        'android.media.mediacodec.frames-rendered=0, '
        'android.media.mediacodec.id=101, '
        'android.media.mediacodec.latency.n=4, '
        'android.media.mediacodec.latency.unknown=1, '
        'android.media.mediacodec.lifetimeMs=10300, '
        'android.media.mediacodec.mode=video)}\n'
        '  3: {codec, (11-17 21:04:14.810), (10115, 0, 10115), '
        '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
        'android.media.mediacodec.encoder=0, '
        'android.media.mediacodec.frames-dropped=0, '
        'android.media.mediacodec.frames-released=218, '
        'android.media.mediacodec.frames-rendered=215, '
        'android.media.mediacodec.id=102, '
        'android.media.mediacodec.latency.n=218, '
        'android.media.mediacodec.latency.unknown=1, '
        'android.media.mediacodec.lifetimeMs=10300, '
        'android.media.mediacodec.mode=video)}\n')
    self._set_state('media_metrics', before_mm)
    rc, manifest = self._run(
        extra_env={
            'FAKE_CUSTOM_CSV': custom_csv,
            'FAKE_AFTER_MEDIA_METRICS': after_mm,
        },
        extra_args=('--playback-ms', '10000', '--min-presented-ratio', '0.5'),
    )
    self.assertEqual(rc, 1)
    self.assertEqual(manifest['host_exit_code'], 1)
    self.assertEqual(manifest['apk']['uid'], 10115)
    self.assertEqual(manifest['csv']['ok_count'], 1)
    self.assertEqual(manifest['csv']['failed_count'], 1)
    self.assertEqual(manifest['csv']['status_counts'], {
        'playback_video_stalled': 1,
        'ok': 1,
    })
    self.assertEqual(manifest['media_metrics']['rows_marked_stalled'], 1)
    self.assertTrue(
        os.path.isfile(os.path.join(self.bundle, 'media_metrics_before.txt')))
    self.assertTrue(
        os.path.isfile(os.path.join(self.bundle, 'media_metrics_after.txt')))

    with open(
        os.path.join(self.bundle, 'results.csv'), 'r', encoding='utf-8') as f:
      rows = list(
          csv.DictReader([l for l in f if l.strip() and not l.startswith('#')]))
    self.assertEqual(rows[0]['status'], 'playback_video_stalled')
    self.assertEqual(rows[0]['playback_video_frames_rendered'], '0')
    self.assertEqual(rows[0]['playback_video_output_frames'], '0')
    self.assertEqual(rows[1]['status'], 'ok')
    self.assertEqual(rows[1]['playback_video_frames_rendered'], '215')

  def test_sony_vp9_fast_preroll_healthy_stays_exit_zero(self):
    s0 = 1794949434000
    e0 = s0 + 3400
    s1 = e0 + 1
    e1 = s1 + 3400
    custom_csv = (
        '# output_mode: punch_out\n# concurrent_mode: none\n'
        'iteration,start_time,start_epoch_ms,video,status,error_code,'
        'error_message,playback_dropped_video_frames,end_epoch_ms,'
        'playback_video_frames_due,playback_video_frames_presented,'
        'playback_video_first_frame_only,playback_video_samples_written,'
        'playback_video_samples_consumed,'
        'playback_video_samples_consumed_preroll\n'
        f'0,2026-11-17 21:03:54.000,{s0},vp9_24.dmp,ok,,,0,{e0},'
        '71,71,0,72,72,41\n'
        f'1,2026-11-17 21:03:57.401,{s1},vp9_24.dmp,ok,,,0,{e1},'
        '71,71,0,72,72,38\n')
    after_mm = ('Metrics Summary:\n'
                '  2: {codec, (11-17 21:03:57.410), (10115, 0, 10115), '
                '(android.media.mediacodec.codec=c2.mtk.vp9.decoder, '
                'android.media.mediacodec.encoder=0, '
                'android.media.mediacodec.frames-rendered=72, '
                'android.media.mediacodec.id=201, '
                'android.media.mediacodec.lifetimeMs=3300, '
                'android.media.mediacodec.mode=video)}\n'
                '  3: {codec, (11-17 21:04:00.810), (10115, 0, 10115), '
                '(android.media.mediacodec.codec=c2.mtk.vp9.decoder, '
                'android.media.mediacodec.encoder=0, '
                'android.media.mediacodec.frames-rendered=72, '
                'android.media.mediacodec.id=202, '
                'android.media.mediacodec.lifetimeMs=3300, '
                'android.media.mediacodec.mode=video)}\n')
    self._set_state('media_metrics', 'Metrics Summary:\n')
    rc, manifest = self._run(
        extra_env={
            'FAKE_CUSTOM_CSV': custom_csv,
            'FAKE_AFTER_MEDIA_METRICS': after_mm,
        },
        extra_args=('--playback-ms', '3000', '--min-presented-ratio', '0.5'),
    )
    self.assertEqual(rc, 0)
    self.assertEqual(manifest['csv']['ok_count'], 2)
    self.assertEqual(manifest['csv']['failed_count'], 0)
    self.assertEqual(manifest['media_metrics']['rows_marked_stalled'], 0)
    self.assertTrue(manifest['media_metrics']['frames_rendered_supported'])

  def test_kirkwood_frames_rendered_unsupported_exits_zero_and_sets_manifest(
      self):
    """Device emitting rendered=0 and first-render-time-us=0 uses released."""
    s0 = 1794949434000
    e0 = s0 + 3400
    custom_csv = (
        '# output_mode: punch_out\n# concurrent_mode: none\n'
        'iteration,start_time,start_epoch_ms,video,status,error_code,'
        'error_message,playback_dropped_video_frames,end_epoch_ms,'
        'playback_video_frames_due,playback_video_frames_presented,'
        'playback_video_first_frame_only,playback_video_samples_written,'
        'playback_video_samples_consumed,'
        'playback_video_samples_consumed_preroll\n'
        f'0,2026-11-17 21:03:54.000,{s0},vertical_1080p_24_av1.dmp,ok,,,0,{e0},'
        '73,73,0,240,90,17\n')
    before_mm = ('Metrics Summary:\n'
                 '  1: {codec, (11-17 20:00:00.000), (10115, 0, 10115), '
                 '(android.media.mediacodec.codec=c2.mtk.vp9.decoder, '
                 'android.media.mediacodec.encoder=0, '
                 'android.media.mediacodec.first-render-time-us=0, '
                 'android.media.mediacodec.frames-dropped=0, '
                 'android.media.mediacodec.frames-released=298, '
                 'android.media.mediacodec.frames-rendered=0, '
                 'android.media.mediacodec.id=100, '
                 'android.media.mediacodec.latency.n=308, '
                 'android.media.mediacodec.latency.unknown=1, '
                 'android.media.mediacodec.lifetimeMs=12375, '
                 'android.media.mediacodec.mode=video)}\n')
    after_mm = (
        before_mm + '  2: {codec, (11-17 21:03:57.410), (10115, 0, 10115), '
        '(android.media.mediacodec.codec=c2.mtk.av1.decoder, '
        'android.media.mediacodec.encoder=0, '
        'android.media.mediacodec.first-render-time-us=0, '
        'android.media.mediacodec.frames-dropped=0, '
        'android.media.mediacodec.frames-released=75, '
        'android.media.mediacodec.frames-rendered=0, '
        'android.media.mediacodec.id=101, '
        'android.media.mediacodec.latency.n=81, '
        'android.media.mediacodec.latency.unknown=1, '
        'android.media.mediacodec.lifetimeMs=3321, '
        'android.media.mediacodec.mode=video)}\n')
    self._set_state('media_metrics', before_mm)
    rc, manifest = self._run(
        extra_env={
            'FAKE_CUSTOM_CSV': custom_csv,
            'FAKE_AFTER_MEDIA_METRICS': after_mm,
        },
        extra_args=('--iterations', '1', '--playback-ms', '3000',
                    '--min-presented-ratio', '0.5'),
    )
    self.assertEqual(rc, 0)
    self.assertEqual(manifest['host_exit_code'], 0)
    self.assertEqual(manifest['csv']['ok_count'], 1)
    self.assertEqual(manifest['csv']['failed_count'], 0)
    self.assertFalse(manifest['media_metrics']['frames_rendered_supported'])
    self.assertTrue(manifest['media_metrics']['frames_rendered_field_present'])
    self.assertEqual(manifest['media_metrics']['output_source_counts'],
                     {'media_metrics_released': 1})
    with open(
        os.path.join(self.bundle, 'results.csv'), 'r', encoding='utf-8') as f:
      rows = list(
          csv.DictReader([l for l in f if l.strip() and not l.startswith('#')]))
    self.assertEqual(rows[0]['status'], 'ok')
    self.assertEqual(rows[0]['playback_video_first_frame_only'], '0')
    self.assertEqual(rows[0]['playback_video_output_frames'], '75')
    self.assertEqual(rows[0]['playback_video_output_source'],
                     'media_metrics_released')

  def test_f5_recovered_input_stalls_recover_host_exit_code_zero(self):
    """F5: runner_exit_code=1 from input-heuristic stalls recovers to rc=0."""
    s0 = 1794949434000
    e0 = s0 + 3400
    s1 = e0 + 1
    e1 = s1 + 3400
    custom_csv = (
        '# output_mode: punch_out\n# concurrent_mode: none\n'
        'iteration,start_time,start_epoch_ms,video,status,error_code,'
        'error_message,playback_dropped_video_frames,end_epoch_ms,'
        'playback_video_frames_due,playback_video_frames_presented,'
        'playback_video_first_frame_only,playback_video_samples_written,'
        'playback_video_samples_consumed,'
        'playback_video_samples_consumed_preroll\n'
        f'0,2026-11-17 21:03:54.000,{s0},vp9_24.dmp,playback_video_stalled,,'
        f'"video playback stalled: presented=31 due=71",0,{e0},'
        '71,31,0,72,31,31\n'
        f'1,2026-11-17 21:03:57.401,{s1},vp9_24.dmp,playback_video_stalled,,'
        f'"video playback stalled: presented=32 due=71",0,{e1},'
        '71,32,0,72,32,32\n')
    after_mm = ('Metrics Summary:\n'
                '  2: {codec, (11-17 21:03:57.410), (10115, 0, 10115), '
                '(android.media.mediacodec.codec=c2.mtk.vp9.decoder, '
                'android.media.mediacodec.encoder=0, '
                'android.media.mediacodec.frames-rendered=72, '
                'android.media.mediacodec.id=301, '
                'android.media.mediacodec.lifetimeMs=3300, '
                'android.media.mediacodec.mode=video)}\n'
                '  3: {codec, (11-17 21:04:00.810), (10115, 0, 10115), '
                '(android.media.mediacodec.codec=c2.mtk.vp9.decoder, '
                'android.media.mediacodec.encoder=0, '
                'android.media.mediacodec.frames-rendered=72, '
                'android.media.mediacodec.id=302, '
                'android.media.mediacodec.lifetimeMs=3300, '
                'android.media.mediacodec.mode=video)}\n')
    self._set_state('media_metrics', 'Metrics Summary:\n')
    rc, manifest = self._run(
        extra_env={
            'FAKE_CUSTOM_CSV':
                custom_csv,
            'FAKE_AFTER_MEDIA_METRICS':
                after_mm,
            'FAKE_EXIT_CODE':
                '1',
            'FAKE_RUNNER_STDOUT': ('Expected equality of these values:\n'
                                   '  failed_iterations\n'
                                   '    Which is: 2\n'
                                   '  0'),
        },
        extra_args=('--playback-ms', '3000', '--min-presented-ratio', '0.5'),
    )
    self.assertEqual(manifest['runner_exit_code'], 1)
    self.assertEqual(rc, 0)
    self.assertEqual(manifest['host_exit_code'], 0)
    self.assertEqual(manifest['csv']['ok_count'], 2)
    self.assertEqual(manifest['csv']['failed_count'], 0)
    self.assertEqual(manifest['media_metrics']['rows_recovered_ok'], 2)
    self.assertTrue(manifest['media_metrics'].get('host_exit_code_recovered'))

    # With an unrelated gtest failure (holder teardown), exit code MUST stay 1.
    self._set_state('media_metrics', 'Metrics Summary:\n')
    rc2, manifest2 = self._run(
        extra_env={
            'FAKE_CUSTOM_CSV':
                custom_csv,
            'FAKE_AFTER_MEDIA_METRICS':
                after_mm,
            'FAKE_EXIT_CODE':
                '1',
            'FAKE_RUNNER_STDOUT':
                'Background holder teardown failed: codec error',
        },
        extra_args=('--playback-ms', '3000', '--min-presented-ratio', '0.5'),
    )
    self.assertEqual(rc2, 1)
    self.assertEqual(manifest2['host_exit_code'], 1)
    self.assertFalse(manifest2['media_metrics'].get('host_exit_code_recovered',
                                                    False))

  def test_f8_media_metrics_exception_still_writes_manifest(self):
    """F8: exception inside media.metrics enrichment still writes manifest."""
    with mock.patch.object(
        endurance.endurance_media_metrics,
        'collect_bundle_media_metrics',
        side_effect=csv.Error('line contains NUL')):
      rc, manifest = self._run()
    self.assertEqual(rc, 0)
    self.assertTrue(os.path.isfile(os.path.join(self.bundle, 'manifest.json')))
    self.assertFalse(manifest['media_metrics']['available'])
    self.assertFalse(manifest['media_metrics']['csv_enriched'])
    self.assertIn('line contains NUL', manifest['media_metrics']['error'])


class LogcatAndDeviceStateParsingTest(unittest.TestCase):

  def test_logcat_buffers_in_both_formats(self):
    android14 = endurance.parse_logcat_buffers(
        'main: ring buffer is 16 MiB (4 MiB consumed, 7 MiB readable), '
        'max entry is 5120 B, max payload is 4068 B\n'
        'system: ring buffer is 16 MiB (68 KiB consumed, 68 KiB readable), '
        'max entry is 5120 B, max payload is 4068 B\n'
        'crash: ring buffer is 16 MiB (0 B consumed, 0 B readable), '
        'max entry is 5120 B, max payload is 4068 B\n')
    self.assertEqual(android14['main'], {
        'size_bytes': 16 * 1024**2,
        'consumed_bytes': 4 * 1024**2,
    })
    self.assertEqual(android14['system']['consumed_bytes'], 68 * 1024)
    self.assertEqual(android14['crash']['consumed_bytes'], 0)
    new = endurance.parse_logcat_buffers(
        'main: ring buffer is 16 MiB (3 MiB consumed), max entry is 5120 B, '
        'max payload is 4068 B\n'
        'system: ring buffer is 256 KiB (10 KiB consumed), max entry is '
        '5120 B, max payload is 4068 B\n')
    self.assertEqual(new['main'], {
        'size_bytes': 16 * 1024**2,
        'consumed_bytes': 3 * 1024**2
    })
    self.assertEqual(new['system']['size_bytes'], 256 * 1024)
    old = endurance.parse_logcat_buffers(
        'main: ring buffer is 256Kb (255Kb consumed), max entry is 5120b, '
        'max payload is 4068b\ncrash: ring buffer is 64Kb (0b consumed), '
        'max entry is 5120b, max payload is 4068b\n')
    self.assertEqual(old['main'], {
        'size_bytes': 256 * 1024,
        'consumed_bytes': 255 * 1024
    })
    self.assertEqual(old['crash']['consumed_bytes'], 0)
    self.assertEqual(endurance.parse_logcat_buffers('logcat: not allowed'), {})

  def test_hdmi_sink_null_named_and_unreadable(self):
    null = endurance.parse_hdmi_sink(
        'Display Devices: size=1\n  DisplayDeviceInfo{"Built-in Screen": '
        'uniqueId="local:53", 1920 x 1080, type INTERNAL, address {port=53}, '
        'deviceProductInfo null, state ON, FLAG_DEFAULT_DISPLAY}\n'
        '    mDisplayInfo=DisplayInfo{deviceProductInfo=null}\n')
    self.assertEqual(
        null, {
            'readable': True,
            'display': 'Built-in Screen',
            'line': 'null',
            'name': None,
            'state': 'ON'
        })
    named = endurance.parse_hdmi_sink(
        '  DisplayDeviceInfo{"HDMI": type EXTERNAL, deviceProductInfo '
        'DeviceProductInfo{name=LG TV SSCR2, manufacturerPnpId=GSM, '
        'productId=1, modelYear=2021, manufactureDate=ManufactureDate{week=1, '
        'year=2021}, connectionToSinkType=1}, state OFF, FLAG_SECURE}')
    self.assertEqual(named['name'], 'LG TV SSCR2')
    self.assertEqual(named['state'], 'OFF')
    self.assertTrue(named['line'].startswith('DeviceProductInfo{name=LG'))
    # Only the equals form, outside a DisplayDeviceInfo line.
    other = endurance.parse_hdmi_sink('mInfo{deviceProductInfo=null}')
    self.assertTrue(other['readable'])
    self.assertIsNone(other['display'])
    self.assertFalse(endurance.parse_hdmi_sink('no displays')['readable'])

  def test_check_logcat_capture_without_rows(self):
    with tempfile.TemporaryDirectory() as temp:
      path = os.path.join(temp, 'logcat.txt')
      with open(path, 'w', encoding='utf-8') as log:
        log.write('01-01 00:00:00.000 1 1 I x: cell-end abc\n')
      result = endurance.check_logcat_capture(path, 0, 'cell-end abc')
      self.assertTrue(result['end_marker_found'])
      self.assertIsNone(result['head_lost'])
      self.assertIsNone(result['complete'])
      missing = endurance.check_logcat_capture(
          os.path.join(temp, 'none.txt'), 2, None)
      self.assertIsNone(missing['bytes'])
      self.assertIsNone(missing['complete'])


def _log_line(pid, tag, message, stamp='11-15 08:38:44.668'):
  return f'{stamp} {pid:5d} {pid + 1:5d} I {tag}: {message}\n'


def _starboard(pid, thread, source, message):
  return _log_line(
      pid, 'starboard',
      f'[{thread}/{pid + 1}:1115/163844.668764(UTC):INFO:{source}] {message}')


class AudioSinkFactsTest(unittest.TestCase):
  """endurance_audio_facts, on lines in the format the devices log."""

  facts = endurance.endurance_audio_facts

  def _aaudio_stream(self, pid, xrun, burst=882, buffer_size=17408):
    return [
        _starboard(pid, 'player_worker', 'player_components_factory.cc(241)',
                   '`ndk_audio_mode` is set to pull_sink'),
        _starboard(
            pid, 'player_worker', 'aaudio_audio_sink.cc(779)',
            'AaudioAudioSink (Pull Mode) creating asynchronously: channels=2, '
            f'rate=44100, buffer_size={buffer_size}'),
        _starboard(
            pid, 'aaudio_worker', 'aaudio_audio_sink.cc(631)',
            'AaudioAudioSink (Pull Mode) created: channels=2, rate=44100, '
            f'burst={burst}, open_ms=32, start_ms=1'),
        _starboard(pid, 'aaudio_worker', 'aaudio_audio_sink.cc(663)',
                   f'AAudio stream closed in 26 ms, xrun_count={xrun}'),
    ]

  def _test_line(self, pid=100):
    return _starboard(pid, 'Thread-2', 'player_endurance_test.cc(871)',
                      'Endurance iteration 0 (clip.dmp): ok')

  def test_legacy_aaudio_streams_with_xruns(self):
    lines = [self._test_line()]
    for xrun in (0, 4, 65):
      lines += self._aaudio_stream(100, xrun)
      lines += [
          _log_line(357, 'AAudioServiceEndpointMMAP',
                    'open() - openMmapStream() returned status -38'),
          _log_line(100, 'AudioStreamTrack',
                    'open(), request notificationFrames = -8, frameCount = 0'),
          _log_line(100, 'AudioStreamTrack',
                    'open() perfMode changed from 12 to 10'),
          _log_line(
              100, 'AudioTrack', 'createTrack_l(0): AUDIO_OUTPUT_FLAG_FAST '
              'denied by server; frameCount 0 -> 3770'),
      ]
    # The sinks of the minimum-frames test are not the player's.
    lines.append(
        _starboard(100, 'min_frames_test',
                   'audio_track_audio_sink_type.cc(231)',
                   'Creating audio sink starts at 0, options={}'))
    facts = self.facts.extract_audio_sink_facts(lines)
    self.assertEqual(facts['sink'], 'aaudio_pull')
    self.assertEqual(facts['ndk_audio_mode_lines'], {'pull_sink': 3})
    aaudio = facts['aaudio']
    self.assertEqual(aaudio['pull_sinks_created'], 3)
    self.assertEqual(aaudio['burst_frames'], {'882': 3})
    self.assertEqual(aaudio['requested_buffer_sizes'], {'17408': 3})
    self.assertTrue(aaudio['xruns_logged'])
    self.assertEqual(aaudio['streams_closed'], 3)
    self.assertEqual(aaudio['streams_with_xruns'], 2)
    self.assertEqual(aaudio['xruns_per_stream']['max'], 65)
    self.assertEqual(aaudio['xruns_per_stream']['sum'], 69)
    self.assertEqual(facts['audiotrack']['player_sinks_created'], 0)
    self.assertEqual(facts['audiotrack']['other_sinks_created_by_thread'],
                     {'min_frames_test': 1})
    self.assertEqual(facts['audiotrack']['fast_track_denied'], 3)
    mmap = facts['mmap']
    self.assertEqual(mmap['path'], 'legacy')
    self.assertEqual(mmap['open_mmap_stream_status'], {'-38': 3})
    self.assertEqual(mmap['legacy_client_open'], 3)
    self.assertEqual(mmap['perf_mode_changed'], {'12->10': 3})
    self.assertEqual(facts['fallback']['total'], 0)
    self.assertIn('AAudio pull x3 (burst 882, legacy)',
                  self.facts.describe(facts))

  def test_mmap_streams_despite_failed_attempts(self):
    # A device that tries two formats before the third opens as MMAP.
    lines = [self._test_line()]
    for _ in range(10):
      lines += self._aaudio_stream(100, 0, burst=192)
      lines += [
          _log_line(2820, 'AAudioServiceEndpointMMAP',
                    'openWithFormat() - openMmapStream() returned status -38')
      ] * 2
      lines += [
          _log_line(
              2820, 'AAudioServiceEndpointMMAP',
              'openWithFormat() createMmapBuffer() buffer_size = 3072 fr, '
              'burst_size 192 fr, Sharable FD: No'),
          _log_line(2820, 'AAudioServiceStreamBase',
                    'run() MMAP entering >>>>>>>>>>>>>> TIMESTAMPS'),
          _log_line(
              100, 'AudioStreamInternal_Client',
              'open() original HW burst = 192, minMicros = 1000 => SW burst '
              '= 192'),
      ]
    mmap = self.facts.extract_audio_sink_facts(lines)['mmap']
    self.assertEqual(mmap['path'], 'mmap')
    self.assertEqual(mmap['create_mmap_buffer'], 10)
    self.assertEqual(mmap['mmap_burst_frames'], {'192': 10})
    self.assertEqual(mmap['mmap_entering'], 10)
    self.assertEqual(mmap['mmap_client_open'], 10)
    self.assertEqual(mmap['open_mmap_stream_status'], {'-38': 20})

  def test_path_classification(self):
    classify = self.facts.classify_aaudio_path
    self.assertEqual(classify(0, 0, 0), 'no_aaudio_stream')
    self.assertEqual(classify(100, 0, 100), 'legacy')
    # No audioserver debug lines on this build: not called legacy.
    self.assertEqual(classify(100, 0, 0), 'unknown')
    # Not every stream has its createMmapBuffer line: lines lost, or legacy
    # streams on a build without the legacy line; the verdict says so.
    self.assertEqual(classify(100, 100, 0), 'mmap')
    self.assertEqual(classify(100, 99, 0), 'mostly_mmap')
    self.assertEqual(classify(100, 92, 0), 'mostly_mmap')
    self.assertEqual(classify(100, 89, 0), 'mixed')
    self.assertEqual(classify(100, 92, 1), 'mixed')
    self.assertEqual(classify(100, 50, 50), 'mixed')
    self.assertEqual(classify(100, 100, 100), 'mixed')

  def test_audiotrack_cell_and_other_processes(self):
    lines = [self._test_line()]
    for _ in range(4):
      lines += [
          _starboard(100, 'player_worker', 'player_components_factory.cc(241)',
                     '`ndk_audio_mode` is set to disabled'),
          _starboard(100, 'player_worker',
                     'audio_track_audio_sink_type.cc(231)',
                     'Creating audio sink starts at 0, options={}'),
      ]
    # Another app with Starboard's log tag is not the test.
    lines += self._aaudio_stream(900, 7)
    facts = self.facts.extract_audio_sink_facts(lines)
    self.assertEqual(facts['test_process_pids'], [100])
    self.assertEqual(facts['sink'], 'audiotrack')
    self.assertEqual(facts['audiotrack']['player_sinks_created'], 4)
    self.assertFalse(facts['audiotrack']['xruns_logged'])
    self.assertEqual(facts['aaudio']['pull_sinks_created'], 0)
    self.assertFalse(facts['aaudio']['xruns_logged'])
    self.assertIsNone(facts['aaudio']['xruns_per_stream'])
    self.assertEqual(facts['mmap']['path'], 'no_aaudio_stream')
    self.assertEqual(self.facts.describe(facts), 'AudioTrack x4')

  def test_fallback_reopen_and_unreadable_xrun(self):
    lines = [self._test_line()]
    lines += self._aaudio_stream(100, -1)
    lines += [
        _starboard(100, 'aaudio_worker', 'aaudio_audio_sink.cc(97)',
                   'AAUDIO_FALLBACK reason=open_failed'),
        _starboard(
            100, 'aaudio_worker', 'aaudio_audio_sink.cc(399)',
            'Falling back to AudioTrack for channels=2, rate=44100 for 60 s.'),
        _starboard(100, 'aaudio_worker', 'aaudio_audio_sink.cc(482)',
                   'AAudio stream disconnected, reopening (reopen 1/3).'),
        _starboard(100, 'aaudio_worker', 'aaudio_audio_sink.cc(510)',
                   'AAudio stream reopened after disconnect in 40 ms.'),
        _starboard(
            100, 'player_worker', 'aaudio_audio_sink.cc(976)',
            'AAudio timestamps are unavailable, reporting frames as written'),
        _starboard(100, 'player_worker', 'audio_track_audio_sink_type.cc(231)',
                   'Creating audio sink starts at 0, options={}'),
    ]
    facts = self.facts.extract_audio_sink_facts(lines)
    self.assertEqual(facts['sink'], 'both')
    self.assertEqual(facts['fallback']['aaudio_fallback_reasons'],
                     {'open_failed': 1})
    self.assertEqual(facts['fallback']['fallback_to_audiotrack'], 1)
    self.assertEqual(facts['fallback']['total'], 2)
    self.assertEqual(len(facts['fallback']['example_lines']), 2)
    self.assertEqual(facts['aaudio']['reopen_started'], 1)
    self.assertEqual(facts['aaudio']['reopen_completed'], 1)
    self.assertEqual(facts['aaudio']['timestamps_unavailable'], 1)
    self.assertEqual(facts['aaudio']['xrun_count_unreadable'], 1)
    self.assertIsNone(facts['aaudio']['xruns_per_stream'])
    description = self.facts.describe(facts)
    self.assertIn('FALLBACK x2', description)
    self.assertIn('reopen x1', description)

  def test_fallback_of_every_player_is_not_called_aaudio(self):
    # The first AAudio open fails; every player then plays on AudioTrack.
    lines = [self._test_line()]
    lines += [
        _starboard(
            100, 'player_worker', 'aaudio_audio_sink.cc(779)',
            'AaudioAudioSink (Pull Mode) creating asynchronously: channels=2, '
            'rate=44100, buffer_size=17408'),
        _starboard(100, 'aaudio_worker', 'aaudio_audio_sink.cc(545)',
                   'Failed to open AAudio stream: AAUDIO_ERROR_UNAVAILABLE'),
        _starboard(100, 'aaudio_worker', 'aaudio_audio_sink.cc(97)',
                   'AAUDIO_FALLBACK reason=open_failed'),
    ]
    for _ in range(99):
      lines += [
          _starboard(100, 'player_worker', 'aaudio_audio_sink.cc(760)',
                     'AAudio recently failed with channels=2, rate=44100.'),
          _starboard(100, 'player_worker',
                     'audio_track_audio_sink_type.cc(231)',
                     'Creating audio sink starts at 0, options={}'),
      ]
    facts = self.facts.extract_audio_sink_facts(lines)
    self.assertEqual(facts['sink'], 'both')
    self.assertEqual(facts['audiotrack']['player_sinks_created'], 99)
    self.assertEqual(facts['aaudio']['pull_sinks_created'], 0)
    self.assertEqual(facts['aaudio']['pull_sinks_requested'], 1)
    self.assertEqual(facts['fallback']['total'], 100)
    description = self.facts.describe(facts)
    self.assertIn('AudioTrack x99', description)
    self.assertIn('AAudio pull x0 of 1 requested', description)
    self.assertIn('FALLBACK x100', description)

  def test_sink_classification(self):
    classify = self.facts.classify_sink
    self.assertEqual(classify(100, 0, 0), 'audiotrack')
    self.assertEqual(classify(0, 100, 100), 'aaudio_pull')
    self.assertEqual(classify(0, 100, 0), 'aaudio_pull')
    self.assertEqual(classify(1, 99, 100), 'both')
    self.assertEqual(classify(99, 0, 1), 'both')
    self.assertEqual(classify(0, 0, 3), 'aaudio_requested_none_created')
    self.assertEqual(classify(0, 0, 0), 'none_logged')

  def test_mmap_verdict_carries_its_counts(self):
    lines = [self._test_line()]
    for index in range(10):
      lines += self._aaudio_stream(100, 0, burst=192)
      if index < 9:
        lines.append(
            _log_line(
                2820, 'AAudioServiceEndpointMMAP',
                'openWithFormat() createMmapBuffer() buffer_size = 3072 fr, '
                'burst_size 192 fr, Sharable FD: No'))
    facts = self.facts.extract_audio_sink_facts(lines)
    self.assertEqual(facts['mmap']['path'], 'mostly_mmap')
    self.assertIn('mostly_mmap 9/10', self.facts.describe(facts))

  def test_empty_log(self):
    facts = self.facts.extract_audio_sink_facts([])
    self.assertEqual(facts['sink'], 'none_logged')
    self.assertEqual(self.facts.describe(facts), 'no sink line')
    self.assertEqual(self.facts.describe(None), 'n/a')
    json.dumps(facts, allow_nan=False)

  def test_open_mmap_stream_status_matches_legacy_and_android14_formats(self):
    lines = [
        self._test_line(),
        _log_line(542, 'AAudioServiceEndpointMMAP',
                  'openMmapStream() returned status -38'),
        _log_line(
            542, 'AAudioServiceEndpointMMAP',
            'openWithFormat() - openMmapStream() returned status=-38, '
            'suggested format=0x5, sample_rate=44100, channel_mask=0x3'),
        _log_line(
            542, 'AAudioServiceEndpointMMAP',
            'openWithFormat() - openMmapStream() returned status=0, '
            'suggested format=0x1, sample_rate=48000, channel_mask=0x3'),
    ]
    facts = self.facts.extract_audio_sink_facts(lines)
    self.assertEqual(facts['mmap']['open_mmap_stream_status'], {
        '-38': 2,
        '0': 1,
    })


class ScreenMatrixTest(unittest.TestCase):
  """The --arm expansion of run_android_endurance_matrix.py."""

  screening = os.path.join(
      os.path.dirname(os.path.abspath(__file__)),
      'endurance_matrix_screening.json')

  def test_screening_matrix_is_valid_and_small(self):
    cells = matrix.load_and_validate_matrix(self.screening)
    self.assertEqual([(c['name'], c['iterations'], c.get(
        'seeks', 0), c.get('playback_ms', 0))
                      for c in cells], [('churn_aac', 40, 0, 0),
                                        ('churn_opus', 40, 0, 0),
                                        ('seek5', 20, 5, 0),
                                        ('play20s', 6, 0, 20000)])
    self.assertIn('opus', cells[1]['audio'])

  def test_arm_specs(self):
    self.assertEqual(
        matrix.parse_arm_specs(['base', 'x=Media.A=1,Media.B=0', 'y=']),
        [('base', ''), ('x', 'Media.A=1,Media.B=0'), ('y', '')])
    self.assertEqual(matrix.parse_arm_specs([]), [])
    for bad in (['only'], ['a',
                           'a'], ['a',
                                  'b.c'], ['a',
                                           'b=Media.A'], ['a', '=Media.A=1']):
      with self.assertRaises(ValueError, msg=bad):
        matrix.parse_arm_specs(bad)

  def test_cells_are_expanded_per_arm_with_rotating_order(self):
    cells = matrix.load_and_validate_matrix(self.screening)
    arms = [('base', ''), ('a', 'Media.A=1'), ('b', 'Media.B=1')]
    expanded = matrix.expand_screen_arms(cells, arms)
    self.assertEqual([c['name'] for c in expanded], [
        'churn_aac.base', 'churn_aac.a', 'churn_aac.b', 'churn_opus.a',
        'churn_opus.b', 'churn_opus.base', 'seek5.b', 'seek5.base', 'seek5.a',
        'play20s.base', 'play20s.a', 'play20s.b'
    ])
    by_name = {c['name']: c for c in expanded}
    self.assertEqual(by_name['seek5.a']['experimental_features'], 'Media.A=1')
    self.assertEqual(by_name['seek5.a']['seeks'], 5)
    self.assertEqual(by_name['seek5.a']['screen_group'], 'seek5')
    self.assertEqual(by_name['seek5.a']['screen_arm'], 'a')
    self.assertFalse(by_name['seek5.a']['screen_baseline'])
    self.assertTrue(by_name['seek5.base']['screen_baseline'])
    self.assertEqual(by_name['seek5.base']['experimental_features'], '')

  def test_arm_features_are_added_to_the_cells_own(self):
    expanded = matrix.expand_screen_arms([{
        'name': 'c',
        'experimental_features': 'Media.Z=1'
    }], [('base', ''), ('a', 'Media.A=1')])
    self.assertEqual([c['experimental_features'] for c in expanded],
                     ['Media.Z=1', 'Media.Z=1,Media.A=1'])

  def test_arms_cannot_be_combined_with_pairs_or_repeats(self):
    arms = [('base', ''), ('a', 'Media.A=1')]
    with self.assertRaisesRegex(ValueError, 'repeat'):
      matrix.expand_screen_arms([{'name': 'c', 'repeat': 3}], arms)

  def test_logcat_mode_of_a_cell_overrides_the_command_line(self):
    args = matrix._parse_args([  # pylint: disable=protected-access
        '--matrix', 'm.json', '-d', 'S', '--out-dir', 'out', '--logcat-mode',
        'stream', '--logcat-buffer-size', '64M'
    ])

    def command(cell):
      return matrix.build_cell_command(
          endurance_script='run.py', args=args, cell=cell, bundle_dir='b')

    plain = command({'name': 'c'})
    self.assertEqual(plain[plain.index('--logcat-mode') + 1], 'stream')
    self.assertEqual(plain[plain.index('--logcat-buffer-size') + 1], '64M')
    dump = command({'name': 'c', 'logcat_mode': 'dump'})
    self.assertEqual(dump[dump.index('--logcat-mode') + 1], 'dump')
    default_args = matrix._parse_args(  # pylint: disable=protected-access
        ['--matrix', 'm.json', '-d', 'S', '--out-dir', 'out'])
    self.assertNotIn(
        '--logcat-mode',
        matrix.build_cell_command(
            endurance_script='run.py',
            args=default_args,
            cell={'name': 'c'},
            bundle_dir='b'))

  def test_dry_run_prints_one_command_per_cell_and_arm(self):
    with tempfile.TemporaryDirectory() as temp, \
        mock.patch('builtins.print') as printed:
      return_code = matrix.main([
          '--matrix', self.screening, '-d', 'S', '--out-dir',
          os.path.join(temp, 'out'), '--dry-run', '--arm', 'base', '--arm',
          'a=Media.A=1'
      ])
      self.assertFalse(os.path.exists(os.path.join(temp, 'out')))
    self.assertEqual(return_code, 0)
    commands = [call.args[0] for call in printed.call_args_list]
    self.assertEqual(len(commands), 8)
    self.assertIn('out/churn_aac.base', commands[0])
    self.assertNotIn('--experimental-features', commands[0])
    self.assertIn('--experimental-features Media.A=1', commands[1])


def _stamped(ms, pid, tag, message):
  """A threadtime line `ms` after 23:59:59.900, to cross midnight."""
  total = (23 * 3600 + 59 * 60 + 59) * 1000 + 900 + ms
  total %= 24 * 3600 * 1000
  hours, rest = divmod(total, 3600 * 1000)
  minutes, rest = divmod(rest, 60 * 1000)
  seconds, millis = divmod(rest, 1000)
  return (f'11-15 {hours:02d}:{minutes:02d}:{seconds:02d}.{millis:03d} '
          f'{pid:5d} {pid + 1:5d} I {tag}: {message}\n')


def _player_lines(start_ms, pid=700, iteration=0, audio='aac', timeout=False):
  """The lines of one player, at made-up offsets after `start_ms`."""

  def star(offset, source, message, thread='player_worker'):
    return _stamped(
        start_ms + offset, pid, 'starboard',
        f'[{thread}/{pid + 1}:1115/1.0(UTC):INFO:{source}] {message}')

  def java(offset, message):
    return _stamped(start_ms + offset, pid, 'starboard_media', message)

  lines = [star(0, 'player_create.cc(102)', 'SbPlayerCreate() called with x')]
  if audio == 'aac':
    lines += [
        java(13, 'Creating "c2.android.aac.decoder" decoder.'),
        star(51, 'media_codec_bridge.cc(96)', 'CreateAudioMediaCodec: x'),
    ]
  lines += [
      java(54, 'Creating "c2.mtk.av1.decoder" decoder.'),
      star(133, 'media_codec_bridge.cc(175)', 'CreateVideoMediaCodec: x'),
      star(135, 'media_codec_decoder.cc(1160)',
           'MediaCodec first input queued: type=video, since_created(msec)=2',
           'video_decoder'),
      star(140, 'media_codec_decoder.cc(1160)',
           'MediaCodec first input queued: type=audio, since_created(msec)=90',
           'audio_decoder'),
      star(166, 'audio_track_audio_sink_type.cc(231)',
           'Creating audio sink starts at 0, options={}'),
      star(180, 'filter_based_player_worker_handler.cc(481)',
           'Audio prerolled.'),
      star(
          190, 'media_codec_decoder.cc(1310)',
          'MediaCodec first output available: type=video, '
          'since_created(msec)=57', 'Thread-9'),
  ]
  if timeout:
    lines.append(
        star(
            288, 'video_renderer_impl_internal.cc(514)',
            'Video preroll timeout: elapsed_since_seek(msec)=250, '
            'elapsed_since_first_input(msec)=150, input_buffers_sent=240, '
            'decoded_frames=3'))
  else:
    lines.append(
        star(
            288, 'video_renderer_impl_internal.cc(416)',
            'Video preroll complete: elapsed(msec)=1,233, '
            'elapsed_since_seek(msec)=240, input_buffers_sent=240, '
            'decoded_frames=8', 'video_decoder'))
  lines += [
      star(289, 'filter_based_player_worker_handler.cc(484)',
           'Video prerolled.'),
      # A second preroll, of a seek, is not the start.
      star(900, 'filter_based_player_worker_handler.cc(484)',
           'Video prerolled.'),
      star(1000, 'player_internal.cc(211)',
           'Destroying SbPlayerPrivateImpl. There are 0 players.', 'Thread-2'),
      star(
          1010, 'media_codec_video_decoder.cc(1033)',
          'Video codec teardown: inputs_written=240, '
          'decoded_frames_since_flush=1'),
  ]
  if iteration is not None:
    lines.append(
        star(1100, 'player_endurance_test.cc(871)',
             f'Endurance iteration {iteration} (clip.dmp): ok', 'Thread-2'))
  return lines


class StartupPhasesTest(unittest.TestCase):
  """endurance_startup_phases, on lines in the format the devices log."""

  phases = endurance.endurance_startup_phases

  def test_phases_of_a_player_across_midnight(self):
    # The player starts 100 ms before midnight.
    players = self.phases.extract_players(_player_lines(0))
    self.assertEqual(len(players), 1)
    player = players[0]
    self.assertEqual(player['iteration'], 0)
    self.assertEqual(
        (player['audio_codec_start_ms'], player['audio_codec_end_ms']),
        (13, 51))
    self.assertEqual(player['audio_codec'], 'c2.android.aac.decoder')
    self.assertEqual(
        (player['video_codec_start_ms'], player['video_codec_end_ms']),
        (54, 133))
    self.assertEqual(player['video_codec'], 'c2.mtk.av1.decoder')
    self.assertEqual(player['video_first_input_ms'], 135)
    self.assertEqual(player['audio_first_input_ms'], 140)
    self.assertEqual(player['video_first_output_ms'], 190)
    self.assertIsNone(player['audio_first_output_ms'])
    self.assertEqual(player['audio_sink'], 'audiotrack')
    self.assertEqual(player['audio_sink_created_ms'], 166)
    self.assertEqual(player['audio_prerolled_ms'], 180)
    self.assertEqual(player['video_prerolled_ms'], 289)
    self.assertEqual(player['preroll_outcome'], 'complete')
    self.assertEqual(player['preroll_decoded_frames'], 8)
    self.assertEqual(player['preroll_elapsed_since_seek_ms'], 240)
    self.assertEqual(player['destroy_start_ms'], 1000)
    self.assertEqual(player['teardown_decoded_frames'], 1)
    self.assertEqual(player['teardown_inputs_written'], 240)
    durations = self.phases.derived_durations(player)
    self.assertEqual(durations['audio_codec_create_ms'], 38)
    self.assertEqual(durations['create_to_video_codec_start_ms'], 54)
    self.assertEqual(durations['video_codec_create_ms'], 79)
    self.assertEqual(durations['video_codec_to_first_input_ms'], 2)
    self.assertEqual(durations['video_first_input_to_output_ms'], 55)
    self.assertEqual(durations['create_to_video_first_output_ms'], 190)
    self.assertEqual(durations['video_first_output_to_prerolled_ms'], 99)
    self.assertEqual(durations['video_codec_to_prerolled_ms'], 156)
    self.assertEqual(durations['create_to_video_prerolled_ms'], 289)

  def test_opus_player_has_no_audio_codec_phase(self):
    player = self.phases.extract_players(
        _player_lines(5000, audio='opus', timeout=True))[0]
    self.assertIsNone(player['audio_codec_start_ms'])
    self.assertIsNone(player['audio_codec'])
    self.assertEqual(player['video_codec_start_ms'], 54)
    self.assertEqual(player['preroll_outcome'], 'timeout')
    self.assertEqual(player['preroll_decoded_frames'], 3)
    self.assertEqual(player['preroll_input_buffers_sent'], 240)
    self.assertIsNone(
        self.phases.derived_durations(player)['audio_codec_create_ms'])

  def test_lost_lines_do_not_shift_other_players(self):
    lines = _player_lines(0, iteration=0)
    # Player 1 lost its iteration line and its video codec lines.
    lines += [
        line for line in _player_lines(2000, iteration=None)
        if 'c2.mtk' not in line and 'CreateVideoMediaCodec' not in line
    ]
    lines += _player_lines(4000, iteration=2, timeout=True)
    # Another process with the same lines is not the test.
    lines += _player_lines(4100, pid=900, iteration=7)[1:]
    players = self.phases.extract_players(lines)
    self.assertEqual([p['iteration'] for p in players], [0, None, 2])
    self.assertIsNone(players[1]['video_codec_end_ms'])
    self.assertEqual(players[1]['audio_codec_end_ms'], 51)
    self.assertEqual(players[2]['video_codec_end_ms'], 133)
    summary = self.phases.summarize_players(players)
    self.assertEqual(summary['players'], 3)
    self.assertEqual(summary['players_without_iteration'], 1)
    # Iteration 0 is cold and left out, so only iteration 2 is used.
    self.assertEqual(summary['players_used'], 1)
    self.assertEqual(summary['preroll']['timeout'], 1)
    self.assertEqual(summary['preroll']['decoded_frames_at_timeout'], {'3': 1})
    self.assertEqual(summary['teardown'], {
        'logged': 1,
        'decoded_frames_le_1': 1,
        'decoded_frames_median': 1.0
    })
    self.assertEqual(
        self.phases.summarize_players(players, [0])['players_used'], 0)

  def test_summary_medians_and_groups(self):
    lines = []
    for iteration in range(5):
      lines += _player_lines(
          iteration * 2000, iteration=iteration, timeout=iteration % 2 == 1)
    summary = self.phases.summarize_players(self.phases.extract_players(lines))
    self.assertEqual(summary['players_used'], 4)
    self.assertEqual(summary['durations']['video_codec_create_ms'], {
        'label': 'video codec creation',
        'n': 4,
        'median': 79.0
    })
    preroll = summary['preroll']
    self.assertEqual((preroll['complete'], preroll['timeout']), (2, 2))
    self.assertEqual(preroll['create_to_video_prerolled_ms_timeout'], 289.0)
    # Frames decoded when the video prerolled, over both outcomes: 3, 8, 3, 8.
    self.assertEqual(preroll['decoded_frames'], {
        'n': 4,
        'median': 5.5,
        'exactly_1': 0
    })
    # Video prerolled 109 ms after audio in every player.
    self.assertEqual(preroll['last'], {
        'audio': 0,
        'video': 4,
        'slack_ms_median': 109.0
    })
    self.assertEqual(summary['video_codecs'], {'c2.mtk.av1.decoder': 4})
    json.dumps(summary, allow_nan=False)

  def test_log_of_an_earlier_binary(self):
    # Without the lines added later the columns are empty, nothing fails.
    lines = [
        line for line in _player_lines(0, iteration=1)
        if 'MediaCodec first' not in line and 'teardown' not in line
    ]
    player = self.phases.extract_players(lines)[0]
    self.assertIsNone(player['video_first_input_ms'])
    self.assertIsNone(player['teardown_decoded_frames'])
    summary = self.phases.summarize_players([player])
    self.assertEqual(summary['teardown']['logged'], 0)
    self.assertEqual(
        summary['durations']['video_first_input_to_output_ms']['n'], 0)

  def test_csv_has_one_row_per_player(self):
    with tempfile.TemporaryDirectory() as temp:
      path = os.path.join(temp, 'phases.csv')
      with open(path, 'w', encoding='utf-8', newline='') as out:
        self.phases.write_csv(
            self.phases.extract_players(
                _player_lines(0) + _player_lines(2000, iteration=1)), out)
      with open(path, encoding='utf-8', newline='') as csv_file:
        rows = list(csv.DictReader(csv_file))
    self.assertEqual([row['iteration'] for row in rows], ['0', '1'])
    self.assertEqual(rows[0]['video_codec_end_ms'], '133')
    self.assertEqual(rows[0]['audio_first_output_ms'], '')
    self.assertEqual(rows[0]['preroll_outcome'], 'complete')
    self.assertEqual(rows[0]['preroll_path'], '')
    self.assertEqual(rows[0]['audio_codec_on_worker'], 'true')

  def test_iteration_without_create_lost_create_and_watchdog_do_not_raise(self):
    # E1: 1) iteration 1 never calls SbPlayerCreate; 2) iteration 3 lost its
    # SbPlayerCreate() called line; 3) iteration 4 logs a watchdog hang line
    # before its normal end-of-iteration line.
    lines = _player_lines(0, iteration=0)
    lines.append(
        _stamped(
            1500, 700, 'starboard',
            '[Thread-2/701:INFO:x] Endurance iteration 1 (clip.dmp): '
            'output_mode_not_supported'))
    lines += _player_lines(2000, iteration=2)
    lines += _player_lines(4000, iteration=3)[1:]
    lines += _player_lines(6000, iteration=None)
    lines.append(
        _stamped(
            7050, 700, 'starboard',
            '[watchdog/799:ERROR:x] Endurance iteration 4: presenting '
            'has not returned after 30000 ms'))
    lines.append(
        _stamped(
            7100, 700, 'starboard',
            '[Thread-2/701:INFO:x] Endurance iteration 4 (clip.dmp): '
            'presenting_hung'))
    players = self.phases.extract_players(lines)
    self.assertEqual([p['iteration'] for p in players], [0, 2, 4])

  def test_interleaved_async_audio_codec_pick_b_and_pick_p_preroll_path(self):
    # E2 + Pick B + Pick P: AAC codec created on aud_codec_prep (tid 750) while
    # player_worker (tid 701) creates the AV1 codec; video finishes first on
    # worker (at 94 ms), then OnCodecPrepared attaches audio (at 96 ms).
    def line(ms, tid, tag, msg):
      return (f'11-15 12:00:{ms // 1000:02d}.{ms % 1000:03d} '
              f'{700:5d} {tid:5d} I {tag}: {msg}\n')

    def star(ms, tid, thread, msg):
      return line(ms, tid, 'starboard', f'[{thread}/{tid}:INFO:x.cc(1)] {msg}')

    def build_player(base, iteration, path):
      return [
          star(base + 0, 702, 'Thread-2', 'SbPlayerCreate() called with x'),
          star(base + 2, 701, 'player_worker',
               '`ndk_audio_mode` is set to disabled'),
          star(base + 10, 701, 'player_worker', 'Audio codec prepare started.'),
          star(base + 12, 701, 'player_worker',
               'Seek to 0, and media time provider is 0x1'),
          line(base + 13, 750, 'starboard_media',
               'Creating "c2.android.aac.decoder" decoder.'),
          line(base + 15, 701, 'starboard_media',
               'Creating "c2.mtk.av1.decoder" decoder.'),
          star(
              base + 38, 750, 'aud_codec_prep',
              'Audio codec prepared: create(msec)=20, configure(msec)=5, '
              'ok=true'),
          star(base + 94, 701, 'player_worker', 'CreateVideoMediaCodec: av1'),
          star(
              base + 96, 701, 'player_worker',
              'Audio codec attached: start(msec)=2, '
              'waited_for_worker(msec)=56, since_prepare_started(msec)=86, '
              'parked_buffers=1, parked_end_of_stream=false, '
              'fallback=false, ok=true'),
          star(base + 96, 701, 'player_worker',
               'CreateAudioMediaCodec: audio_stream_info=aac'),
          star(base + 180, 701, 'player_worker', 'Audio prerolled.'),
          star(
              base + 260, 701, 'player_worker',
              'Video preroll timeout: elapsed_since_seek(msec)=248, '
              'elapsed_since_first_input(msec)=160, input_buffers_sent=12, '
              f'decoded_frames=2, path={path}'),
          star(base + 261, 701, 'player_worker', 'Video prerolled.'),
          star(base + 500, 702, 'Thread-2',
               f'Endurance iteration {iteration} (clip.dmp): ok'),
      ]

    lines = (
        build_player(0, 0, 'timer') + build_player(1000, 1, 'event') +
        build_player(2000, 2, 'event') + build_player(3000, 3, 'fallback'))
    players = self.phases.extract_players(lines)
    p1 = players[1]
    self.assertEqual(p1['audio_codec'], 'c2.android.aac.decoder')
    self.assertEqual((p1['audio_codec_start_ms'], p1['audio_codec_end_ms']),
                     (13, 96))
    self.assertIs(p1['audio_codec_on_worker'], False)
    self.assertEqual(p1['video_codec'], 'c2.mtk.av1.decoder')
    self.assertEqual((p1['video_codec_start_ms'], p1['video_codec_end_ms']),
                     (15, 94))
    self.assertIs(p1['video_codec_on_worker'], True)
    self.assertEqual(p1['audio_prepare_started_ms'], 10)
    self.assertEqual(p1['audio_prepared_ms'], 38)
    self.assertEqual(p1['audio_attached_ms'], 96)
    self.assertEqual((p1['audio_prepare_create_ms'],
                      p1['audio_prepare_configure_ms'], p1['audio_prepare_ok']),
                     (20, 5, True))
    self.assertEqual(
        (p1['audio_attach_start_ms'], p1['audio_waited_for_worker_ms'],
         p1['audio_since_prepare_started_ms'], p1['audio_parked_buffers'],
         p1['audio_parked_eos'], p1['audio_async_fallback'],
         p1['audio_attach_ok']), (2, 56, 86, 1, False, False, True))
    self.assertEqual(p1['preroll_outcome'], 'timeout')
    self.assertEqual(p1['preroll_path'], 'event')

    summary = self.phases.summarize_players(players)
    self.assertEqual(summary['audio_codec_on_worker'], {
        'on_worker': 0,
        'off_worker': 3,
    })
    self.assertEqual(summary['video_codec_on_worker'], {
        'on_worker': 3,
        'off_worker': 0,
    })
    self.assertEqual(summary['preroll']['paths'], {'event': 2, 'fallback': 1})
    self.assertEqual(summary['audio_async']['prepare_started'], 3)
    self.assertEqual(summary['audio_async']['prepared_ok'], 3)
    self.assertEqual(summary['audio_async']['attach_ok'], 3)
    self.assertEqual(summary['audio_async']['fallback'], 0)
    self.assertEqual(summary['audio_async']['parked_buffers_gt_0'], 3)
    self.assertEqual(summary['audio_async']['waited_for_worker_ms_median'],
                     56.0)
    self.assertEqual(summary['durations']['create_to_video_codec_start_ms'], {
        'label': 'create -> video codec creation',
        'n': 3,
        'median': 15.0,
    })
    self.assertEqual(summary['durations']['video_codec_create_ms'], {
        'label': 'video codec creation',
        'n': 3,
        'median': 79.0,
    })

    # Also verify Dolby AC3 vs Dolby Vision and unknown decoder fallback slot.
    self.assertEqual(
        self.phases.classify_decoder_name('c2.dolby.ac3.decoder'), 'audio')
    self.assertEqual(
        self.phases.classify_decoder_name('OMX.dolby.vision.decoder'), 'video')
    self.assertIsNone(
        self.phases.classify_decoder_name('vendor.custom.mystery.decoder'))

    with tempfile.TemporaryDirectory() as temp:
      csv_path = os.path.join(temp, 'phases.csv')
      with open(csv_path, 'w', encoding='utf-8', newline='') as out:
        self.phases.write_csv(players, out)
      with open(csv_path, encoding='utf-8', newline='') as in_file:
        csv_rows = list(csv.DictReader(in_file))
    self.assertEqual(csv_rows[1]['preroll_path'], 'event')
    self.assertEqual(csv_rows[1]['audio_codec_on_worker'], 'false')
    self.assertEqual(csv_rows[1]['audio_waited_for_worker_ms'], '56')

  def test_late_sink_and_teardown_lines_from_previous_player_are_ignored(self):
    # E3: Player 1 starts at 2000 ms, logs ndk_audio_mode at +2 ms, and then
    # receives late teardown (+3 ms) and late AAudio created (+4 ms) from
    # player 0 before player 1 seeks or creates its own video codec.
    def line(ms, tid, msg):
      return (f'11-15 12:00:{ms // 1000:02d}.{ms % 1000:03d} '
              f'{700:5d} {tid:5d} I starboard: {msg}\n')

    lines = _player_lines(0, pid=700, iteration=0, audio='opus')
    lines += [
        line(2000, 702, '[Thread-2/702:INFO:x] SbPlayerCreate() called with x'),
        line(2002, 710,
             '[player_worker/710:INFO:x] `ndk_audio_mode` is set to pull_sink'),
        line(
            2003, 705, '[video_decoder/705:INFO:x] Video codec teardown: '
            'inputs_written=5, decoded_frames_since_flush=1'),
        line(
            2004, 777,
            '[aaudio_worker/777:INFO:x] AaudioAudioSink (Pull Mode) created: '
            'channels=2, rate=48000, burst=192, open_ms=40, start_ms=2'),
        line(
            2020, 710,
            '[player_worker/710:INFO:x] Seek to 0, and media time provider '
            'is 0x1'),
        line(2054, 720, 'Creating "c2.mtk.av1.decoder" decoder.'),
        line(2133, 720, '[video_decoder/720:INFO:x] CreateVideoMediaCodec: x'),
        line(
            2180, 778,
            '[aaudio_worker/778:INFO:x] AaudioAudioSink (Pull Mode) created: '
            'channels=2, rate=48000, burst=192, open_ms=35, start_ms=2'),
        line(2500, 702,
             '[Thread-2/702:INFO:x] Endurance iteration 1 (clip.dmp): ok'),
    ]
    players = self.phases.extract_players(lines)
    p1 = players[1]
    # Late +4 ms sink was ignored; player 1's own sink at +180 ms was kept.
    self.assertEqual(p1['audio_sink'], 'aaudio_pull')
    self.assertEqual(p1['audio_sink_created_ms'], 180)
    # Late +3 ms teardown before CreateVideoMediaCodec was ignored.
    self.assertIsNone(p1['teardown_decoded_frames'])
    # Dual-thread Opus video decoder ran on tid 720 != player_worker tid 710.
    self.assertIs(p1['video_codec_on_worker'], False)

  def test_same_millisecond_preroll_tie_breaks_by_log_line_order(self):
    # E4: Video prerolled then Audio prerolled in the same ms -> audio is last;
    # Audio prerolled then Video prerolled in the same ms -> video is last.
    def star(ms, msg):
      return _stamped(ms, 700, 'starboard',
                      f'[player_worker/701:INFO:x.cc(1)] {msg}')

    lines = [
        star(0, 'SbPlayerCreate() called with x'),
        star(200, 'Audio prerolled.'),
        star(200, 'Video prerolled.'),
        star(400, 'Endurance iteration 0 (clip.dmp): ok'),
        star(1000, 'SbPlayerCreate() called with x'),
        star(1250, 'Video prerolled.'),
        star(1250, 'Audio prerolled.'),
        # A later seek's Video prerolled must not clobber startup tie order.
        star(1600, 'Video prerolled.'),
        star(1800, 'Endurance iteration 1 (clip.dmp): ok'),
        star(2000, 'SbPlayerCreate() called with x'),
        star(2300, 'Audio prerolled.'),
        star(2300, 'Video prerolled.'),
        star(2800, 'Endurance iteration 2 (clip.dmp): ok'),
    ]
    players = self.phases.extract_players(lines)
    self.assertEqual(players[1]['last_prerolled'], 'audio')
    self.assertEqual(players[2]['last_prerolled'], 'video')
    summary = self.phases.summarize_players(players)
    self.assertEqual(summary['preroll']['last'], {
        'audio': 1,
        'video': 1,
        'slack_ms_median': 0.0,
    })


class FeedOptionsTest(unittest.TestCase):

  def _command(self, extra):
    # pylint: disable=protected-access
    args = endurance._parse_args(['-d', 'S', '--bundle-dir', 'b'] + extra)
    return endurance._build_runner_command(
        runner_path='runner',
        args=args,
        shard_timeout_sec=10,
        remote_csv_path='/sdcard/x.csv',
        adb_path='adb')

  def test_feed_flags_are_passed_only_when_set(self):
    self.assertFalse([flag for flag in self._command([]) if 'feed' in flag])
    command = self._command([
        '--feed-first-write-delay-ms', '150', '--feed-samples-per-write', '6',
        '--feed-write-interval-ms', '40'
    ])
    self.assertIn('--endurance_feed_first_write_delay_ms=150', command)
    self.assertIn('--endurance_feed_samples_per_write=6', command)
    self.assertIn('--endurance_feed_write_interval_ms=40', command)

  def test_matrix_cell_feed_keys(self):
    args = matrix._parse_args(  # pylint: disable=protected-access
        ['--matrix', 'm.json', '-d', 'S', '--out-dir', 'out'])
    cells = matrix.validate_matrix([{
        'name': 'fed',
        'feed_first_write_delay_ms': 150,
        'feed_samples_per_write': 6,
        'feed_write_interval_ms': 40
    }])
    command = matrix.build_cell_command(
        endurance_script='run.py', args=args, cell=cells[0], bundle_dir='b')
    self.assertEqual(command[command.index('--feed-first-write-delay-ms') + 1],
                     '150')
    self.assertEqual(command[command.index('--feed-samples-per-write') + 1],
                     '6')
    self.assertEqual(command[command.index('--feed-write-interval-ms') + 1],
                     '40')
    with self.assertRaisesRegex(ValueError, 'feed_samples_per_write'):
      matrix.validate_matrix([{'name': 'x', 'feed_samples_per_write': -1}])

  def test_max_video_resolution_is_passed_only_when_set(self):
    self.assertFalse(
        [flag for flag in self._command([]) if 'max_video' in flag])
    self.assertIn('--endurance_max_video_resolution=1920x1920',
                  self._command(['--max-video-resolution', '1920x1920']))
    with self.assertRaises(SystemExit), mock.patch('sys.stderr'):
      self._command(['--max-video-resolution', 'width=1920; height=1920'])

  def test_matrix_cell_max_video_resolution(self):
    args = matrix._parse_args(  # pylint: disable=protected-access
        ['--matrix', 'm.json', '-d', 'S', '--out-dir', 'out'])
    cells = matrix.validate_matrix([{
        'name': 'capped',
        'max_video_resolution': '1920x1920'
    }])
    command = matrix.build_cell_command(
        endurance_script='run.py', args=args, cell=cells[0], bundle_dir='b')
    self.assertEqual(command[command.index('--max-video-resolution') + 1],
                     '1920x1920')
    for bad in ('1920', 'width=1920', 1920):
      with self.assertRaisesRegex(ValueError, 'max_video_resolution'):
        matrix.validate_matrix([{'name': 'x', 'max_video_resolution': bad}])


class StartupScreeningMatrixTest(unittest.TestCase):
  """endurance_matrix_startup_screening.json, the groups of the loop plan."""

  def setUp(self):
    self.cells = matrix.load_and_validate_matrix(
        os.path.join(
            os.path.dirname(os.path.abspath(__file__)),
            'endurance_matrix_startup_screening.json'))
    self.groups = {}
    for cell in self.cells:
      self.groups.setdefault(cell['screen_group'], []).append(cell)

  def test_groups_and_arms(self):
    self.assertEqual(
        {
            group: [cell['screen_arm'] for cell in cells]
            for group, cells in self.groups.items()
        }, {
            'g1_churn_aac':
                ['base', 'A', 'B', 'P2', 'C', 'D', 'B_D', 'base_again'],
            'g2_churn_opus': ['base', 'B', 'P2', 'C', 'N_gap0'],
            'g3_churn_aac_slow_feed': ['base', 'A', 'B', 'P1', 'P2', 'B_P2'],
            'g4_start_aac': ['base', 'B', 'P2'],
            'g5_churn_opus_ndk': ['audiotrack_gap300', 'N_gap300'],
        })
    self.assertEqual(len(self.cells), 24)

  def test_the_baseline_of_the_first_group_runs_first_and_again_last(self):
    group = self.groups['g1_churn_aac']
    first, last = group[0], group[-1]
    self.assertTrue(first['screen_baseline'])
    self.assertFalse(last['screen_baseline'])
    # The repeat runs exactly what the baseline runs: a control.
    for key in ('iterations', 'video', 'audio'):
      self.assertEqual(first[key], last[key])
    self.assertNotIn('experimental_features', first)
    self.assertNotIn('experimental_features', last)

  def test_arms_that_are_harness_options(self):
    by_name = {cell['name']: cell for cell in self.cells}
    capped = by_name['g1_churn_aac.C']
    self.assertEqual(capped['max_video_resolution'], '1920x1920')
    self.assertNotIn('experimental_features', capped)
    slow = by_name['g3_churn_aac_slow_feed.base']
    self.assertEqual(
        (slow['feed_first_write_delay_ms'], slow['feed_samples_per_write'],
         slow['feed_write_interval_ms']), (150, 12, 10))
    start = by_name['g4_start_aac.base']
    self.assertEqual((start['iterations'], start['playback_ms']), (12, 2000))
    self.assertNotIn('gap_ms', by_name['g2_churn_opus.N_gap0'])
    self.assertEqual(by_name['g2_churn_opus.N_gap0']['experimental_features'],
                     'Media.NdkAudioMode=1')
    self.assertEqual(by_name['g5_churn_opus_ndk.audiotrack_gap300']['gap_ms'],
                     300)
    self.assertEqual(by_name['g5_churn_opus_ndk.N_gap300']['gap_ms'], 300)
    self.assertEqual(
        by_name['g3_churn_aac_slow_feed.B_P2']['experimental_features'],
        'Media.AsyncAudioCodecCreation=1,Media.VideoPrerollTimeoutMode=2')

  def test_startup_screening_matrix_cli_logcat_mode_and_buffer_size(self):
    matrix_path = os.path.join(
        os.path.dirname(os.path.abspath(__file__)),
        'endurance_matrix_startup_screening.json')
    with tempfile.TemporaryDirectory() as temp, \
        mock.patch('builtins.print') as printed:
      rc = matrix.main([
          '--matrix', matrix_path, '-d', 'S', '--out-dir',
          os.path.join(temp, 'out'), '--logcat-mode', 'dump',
          '--logcat-buffer-size', '32M', '--dry-run'
      ])
    self.assertEqual(rc, 0)
    commands = [call.args[0] for call in printed.call_args_list]
    self.assertEqual(len(commands), 24)
    for cmd in commands:
      self.assertIn('--logcat-mode dump', cmd)
      self.assertIn('--logcat-buffer-size 32M', cmd)
    with self.assertRaises(SystemExit), mock.patch('sys.stderr'):
      matrix._parse_args([  # pylint: disable=protected-access
          '--matrix', matrix_path, '-d', 'S', '--out-dir', 'out',
          '--logcat-buffer-size', '16MiB'
      ])


class OrphanLogcatReaperTest(unittest.TestCase):
  """Tests H1 orphan `adb -s <serial> logcat` reaper and PGID cleanup."""

  def setUp(self):
    # pylint: disable=consider-using-with
    self.temp = tempfile.TemporaryDirectory()
    self.addCleanup(self.temp.cleanup)
    self.proc_root = os.path.join(self.temp.name, 'proc')
    os.makedirs(self.proc_root)

  def _write_proc(self, pid, argv, pgrp=None, state='S'):
    pid_dir = os.path.join(self.proc_root, str(pid))
    os.makedirs(pid_dir, exist_ok=True)
    with open(os.path.join(pid_dir, 'cmdline'), 'wb') as cmd_file:
      cmd_file.write(b'\x00'.join(a.encode('utf-8') for a in argv) + b'\x00')
    pgrp = pid if pgrp is None else pgrp
    with open(
        os.path.join(pid_dir, 'stat'), 'w', encoding='utf-8') as stat_file:
      stat_file.write(f'{pid} (adb) {state} 1 {pgrp} {pgrp} 0 -1\n')
    return pid_dir

  def test_reaps_only_matching_serial_logcat_and_protects_others(self):
    # (a) Orphan `adb -s MY_SER logcat ...` (exits on SIGTERM) + stubborn one
    #     that requires SIGKILL after grace_sec.
    self._write_proc(
        1001,
        ['/usr/bin/adb', '-s', 'MY_SER', 'logcat', '-v', 'threadtime', '*:V'])
    self._write_proc(
        1002, ['adb', '-P', '5037', '-s', 'MY_SER', 'logcat', 'chromium:v'])
    # (b) Other device serial -> NEVER touched.
    self._write_proc(
        2001, ['/usr/bin/adb', '-s', 'OTHER_SER', 'logcat', '-v', 'threadtime'])
    # (c) adb server (`adb -L tcp:5037 fork-server server`) and non-logcat
    #     subcommands -> NEVER touched.
    self._write_proc(
        3001, ['/usr/bin/adb', '-L', 'tcp:5037', 'fork-server', 'server'])
    self._write_proc(3002, ['/usr/bin/adb', '-s', 'MY_SER', 'shell', 'logcat'])
    self._write_proc(3003, ['/usr/bin/adb', 'logcat', '-s', 'MY_SER'])
    # (d) Active `logcat_proc.pid` of this run -> NEVER touched.
    self._write_proc(
        4001, ['/usr/bin/adb', '-s', 'MY_SER', 'logcat', '-v', 'threadtime'])

    signals_sent = []

    def fake_kill(pid, sig):
      signals_sent.append((pid, sig))
      if pid == 1001 and sig == signal.SIGTERM:
        shutil.rmtree(os.path.join(self.proc_root, '1001'))
      elif pid == 1002 and sig == signal.SIGKILL:
        shutil.rmtree(os.path.join(self.proc_root, '1002'))

    reaped = endurance.reap_orphan_adb_logcat(
        'MY_SER',
        exclude_pids={4001},
        adb_bin='/usr/bin/adb',
        grace_sec=0.05,
        proc_root=self.proc_root,
        uid=os.getuid(),
        kill_fn=fake_kill,
    )
    self.assertEqual([entry['pid'] for entry in reaped], [1001, 1002])
    self.assertFalse(reaped[0]['sigkill'])
    self.assertTrue(reaped[1]['sigkill'])
    self.assertEqual(signals_sent, [
        (1001, signal.SIGTERM),
        (1002, signal.SIGTERM),
        (1002, signal.SIGKILL),
    ])
    for untouched_pid in (2001, 3001, 3002, 3003, 4001):
      self.assertTrue(
          os.path.isdir(os.path.join(self.proc_root, str(untouched_pid))),
          untouched_pid)

  def test_processes_owned_by_other_uid_are_never_touched(self):
    self._write_proc(
        5001, ['/usr/bin/adb', '-s', 'MY_SER', 'logcat', '-v', 'threadtime'])
    signals_sent = []
    reaped = endurance.reap_orphan_adb_logcat(
        'MY_SER',
        exclude_pids=set(),
        proc_root=self.proc_root,
        uid=os.getuid() + 1,
        kill_fn=lambda pid, sig: signals_sent.append((pid, sig)),
    )
    self.assertEqual(reaped, [])
    self.assertEqual(signals_sent, [])

  def test_pgid_cleanup_signals_runner_pgid_even_when_runner_exited_zero(self):
    # (e) runner_proc (pid 6000) already exited with rc == 0 (`poll() == 0`),
    #     leaving child pid 6055 alive in `pgrp == 6000`.
    self._write_proc(
        6055, ['/usr/bin/adb', '-s', 'MY_SER', 'logcat'], pgrp=6000, state='S')
    pg_signals = []

    def fake_killpg(pgid, sig):
      pg_signals.append((pgid, sig))
      if sig == signal.SIGKILL:
        shutil.rmtree(os.path.join(self.proc_root, '6055'))

    # pylint: disable=protected-access
    survivors = endurance._reap_process_group(
        6000,
        grace_sec=0.05,
        proc_root=self.proc_root,
        killpg_fn=fake_killpg,
    )
    self.assertEqual(survivors, [6055])
    self.assertEqual(pg_signals, [
        (6000, signal.SIGTERM),
        (6000, signal.SIGKILL),
    ])

    # Also verify `_terminate_process_group` calls `_reap_process_group` even
    # when `proc.poll() == 0`.
    fake_proc = mock.Mock()
    fake_proc.pid = 6000
    fake_proc.poll.return_value = 0
    with mock.patch.object(endurance, '_reap_process_group') as mock_reap:
      rc = endurance._terminate_process_group(fake_proc, grace_sec=1.0)
    self.assertEqual(rc, 0)
    mock_reap.assert_called_once_with(6000, grace_sec=1.0)

  def test_real_subprocess_orphan_in_runner_pgid_is_reaped_on_rc_zero(self):
    pid_file = os.path.join(self.temp.name, 'grandchild.pid')
    # Session leader spawns a background grandchild in the same PGID and exits 0
    # immediately, mimicking test_runner.py + devil logcat_monitor.
    script = (f'"{sys.executable}" -c "import time; time.sleep(60)" &\n'
              f'printf "%s" "$!" > "{pid_file}"\n'
              'exit 0\n')
    # pylint: disable=consider-using-with
    leader = subprocess.Popen(['/bin/sh', '-c', script], start_new_session=True)
    self.assertEqual(leader.wait(timeout=5.0), 0)
    self.assertEqual(leader.poll(), 0)
    self.assertTrue(_wait_for(lambda: os.path.isfile(pid_file), timeout=2.0))
    with open(pid_file, 'r', encoding='utf-8') as f:
      grandchild_pid = int(f.read().strip())
    self.addCleanup(lambda: self._kill_quietly(grandchild_pid))
    # Grandchild is still alive after leader exited with rc == 0.
    # pylint: disable=protected-access
    self.assertIn(grandchild_pid, endurance._pids_in_process_group(leader.pid))
    reaped = endurance._reap_process_group(leader.pid, grace_sec=1.0)
    self.assertIn(grandchild_pid, reaped)
    self.assertTrue(
        _wait_for(
            lambda: not endurance._pid_alive_in_proc(grandchild_pid),
            timeout=2.0))

  @staticmethod
  def _kill_quietly(pid):
    try:
      os.kill(pid, signal.SIGKILL)
    except OSError:
      pass


class AudioBackpressurePhasesTest(unittest.TestCase):
  """Tests H2 per-player and cell-level audio backpressure log parsing."""

  phases = endurance.endurance_startup_phases

  def test_parses_decoder_renderer_c2_discards_and_seek_creates(self):

    def line(ms, pid, tid, tag, msg):
      return (f'11-15 12:00:{ms // 1000:02d}.{ms % 1000:03d} '
              f'{pid:5d} {tid:5d} I {tag}: {msg}\n')

    def star(ms, msg, pid=700, tid=701):
      return line(ms, pid, tid, 'starboard',
                  f'[player_worker/{tid}:INFO:x.cc(1)] {msg}')

    lines = [
        # Cold iteration 0: floods to frame index 1702, excluded from steady
        # medians/maxes but included in cell_* totals.
        star(0, 'SbPlayerCreate() called with x'),
        star(20, 'CreateAudioMediaCodec: aac'),
        line(50, 476, 999, 'SimpleC2Component', 'unknown frame index: 1702'),
        line(
            60, 700, 755, 'CCodecBufferChannel',
            '[c2.android.aac.decoder#10] Discard frames from previous '
            'generation.'),
        star(
            100, 'Audio decoder summary: reason=destroy, decode_calls=7, '
            'inputs_written=1792, outputs_read=90, peak_pending_work=1702, '
            'consumed_deferred=6'),
        star(
            101, 'Audio renderer summary: reason=destroy, write_calls=7, '
            'samples_written=1792, pre_first_output_samples=1536, '
            'frames_decoded=92160'),
        star(120, 'Endurance iteration 0 (clip.dmp): ok'),

        # Steady iteration 1: 2 seeks with recreate (3 CreateAudioMediaCodec),
        # 2 reset + 1 destroy decoder summaries, 2 seek + 1 destroy renderer
        # summaries, SimpleC2Component from media.swcodec pid 476, and AV1
        # discard that must NOT count as AAC discard.
        star(1000, 'SbPlayerCreate() called with x'),
        star(1020, 'CreateAudioMediaCodec: aac'),
        star(
            1100, 'Audio decoder summary: reason=reset, decode_calls=10, '
            'inputs_written=120, outputs_read=100, peak_pending_work=48, '
            'consumed_deferred=2'),
        star(
            1101, 'Audio renderer summary: reason=seek, write_calls=10, '
            'samples_written=120, pre_first_output_samples=24, '
            'frames_decoded=102400'),
        star(1120, 'CreateAudioMediaCodec: aac'),
        line(1150, 476, 999, 'SimpleC2Component', 'unknown frame index: 88'),
        line(1160, 476, 999, 'SimpleC2Component', 'unknown frame index: 145'),
        line(
            1170, 700, 755, 'CCodecBufferChannel',
            '[c2.mtk.av1.decoder#99] Discard frames from previous '
            'generation.'),
        line(1175, 476, 999, 'C2SoftAacDec',
             'AAC decoder discarding output from previous generation'),
        star(
            1200, 'Audio decoder summary: reason=reset, decode_calls=12, '
            'inputs_written=144, outputs_read=130, peak_pending_work=64, '
            'consumed_deferred=4'),
        star(
            1201, 'Audio renderer summary: reason=seek, write_calls=12, '
            'samples_written=144, pre_first_output_samples=36, '
            'frames_decoded=133120'),
        star(1220, 'CreateAudioMediaCodec: aac'),
        star(
            1500, 'Audio decoder summary: reason=destroy, decode_calls=20, '
            'inputs_written=240, outputs_read=235, peak_pending_work=52, '
            'consumed_deferred=3'),
        star(
            1501, 'Audio renderer summary: reason=destroy, write_calls=20, '
            'samples_written=240, pre_first_output_samples=12, '
            'frames_decoded=240640'),
        star(1600, 'Endurance iteration 1 (clip.dmp): ok'),

        # Steady iteration 2: 2 seeks with in-place flush (only 1
        # CreateAudioMediaCodec!), zero C2 unknown frames, zero AAC discards.
        star(2000, 'SbPlayerCreate() called with x'),
        star(2020, 'CreateAudioMediaCodec: aac'),
        star(
            2100, 'Audio decoder summary: reason=reset, decode_calls=8, '
            'inputs_written=96, outputs_read=96, peak_pending_work=32, '
            'consumed_deferred=0'),
        star(
            2101, 'Audio renderer summary: reason=seek, write_calls=8, '
            'samples_written=96, pre_first_output_samples=12, '
            'frames_decoded=98304'),
        star(
            2200, 'Audio decoder summary: reason=reset, decode_calls=8, '
            'inputs_written=96, outputs_read=96, peak_pending_work=36, '
            'consumed_deferred=1'),
        star(
            2201, 'Audio renderer summary: reason=seek, write_calls=8, '
            'samples_written=96, pre_first_output_samples=12, '
            'frames_decoded=98304'),
        star(
            2500, 'Audio decoder summary: reason=destroy, decode_calls=10, '
            'inputs_written=120, outputs_read=120, peak_pending_work=40, '
            'consumed_deferred=1'),
        star(
            2501, 'Audio renderer summary: reason=destroy, write_calls=10, '
            'samples_written=120, pre_first_output_samples=12, '
            'frames_decoded=122880'),
        star(2600, 'Endurance iteration 2 (clip.dmp): ok'),
    ]

    players = self.phases.extract_players(lines)
    self.assertEqual(len(players), 3)
    p1, p2 = players[1], players[2]
    self.assertEqual(p1['audio_decoder_creates'], 3)
    self.assertEqual(p1['audio_decoder_summaries'], 3)
    self.assertEqual(p1['audio_decoder_resets'], 2)
    self.assertEqual(p1['audio_decode_calls'], 42)
    self.assertEqual(p1['audio_inputs_written'], 504)
    self.assertEqual(p1['audio_outputs_read'], 465)
    self.assertEqual(p1['audio_peak_pending_work'], 64)
    self.assertEqual(p1['audio_consumed_deferred'], 9)
    self.assertEqual(p1['audio_renderer_summaries'], 3)
    self.assertEqual(p1['audio_renderer_seeks'], 2)
    self.assertEqual(p1['audio_renderer_write_calls'], 42)
    self.assertEqual(p1['audio_renderer_samples_written'], 504)
    self.assertEqual(p1['audio_pre_first_output_samples'], 36)
    self.assertEqual(p1['audio_renderer_frames_decoded'], 476160)
    self.assertEqual(p1['c2_unknown_frame_index_count'], 2)
    self.assertEqual(p1['c2_unknown_frame_index_max'], 145)
    self.assertEqual(p1['aac_prev_gen_discards'], 1)

    self.assertEqual(p2['audio_decoder_creates'], 1)
    self.assertEqual(p2['audio_inputs_written'], 312)
    self.assertEqual(p2['audio_peak_pending_work'], 40)
    self.assertEqual(p2['audio_pre_first_output_samples'], 12)
    self.assertEqual(p2['c2_unknown_frame_index_count'], 0)
    self.assertIsNone(p2['c2_unknown_frame_index_max'])
    self.assertEqual(p2['aac_prev_gen_discards'], 0)

    bp = self.phases.summarize_players(players)['audio_backpressure']
    self.assertEqual(bp['decoder_summary_players'], 2)
    self.assertEqual(bp['renderer_summary_players'], 2)
    self.assertEqual(bp['audio_decoder_creates_total'], 4)
    self.assertEqual(bp['audio_decoder_creates_per_player_median'], 2.0)
    self.assertEqual(bp['audio_inputs_written_median'], 408.0)
    self.assertEqual(bp['audio_inputs_written_max'], 504)
    self.assertEqual(bp['audio_peak_pending_work_median'], 52.0)
    self.assertEqual(bp['audio_peak_pending_work_max'], 64)
    self.assertEqual(bp['audio_pre_first_output_samples_median'], 24.0)
    self.assertEqual(bp['audio_pre_first_output_samples_max'], 36)
    self.assertEqual(bp['c2_unknown_frame_index_count'], 2)
    self.assertEqual(bp['c2_unknown_frame_index_max'], 145)
    self.assertEqual(bp['aac_prev_gen_discards'], 1)
    # Cell-wide counts include cold iteration 0 (1702 max, +1 discard).
    self.assertEqual(bp['cell_c2_unknown_frame_index_count'], 3)
    self.assertEqual(bp['cell_c2_unknown_frame_index_max'], 1702)
    self.assertEqual(bp['cell_aac_prev_gen_discards'], 2)


class StressModesRunnerAndMatrixTest(unittest.TestCase):
  """Tests stress CLI flags, matrix keys, expected statuses, field logs, LMK."""

  # pylint: disable=protected-access
  def test_default_stress_flags_omitted_from_runner_command(self):
    args = endurance._parse_args(['-d', 'SER', '--bundle-dir', '/tmp/b'])
    cmd = endurance._build_runner_command(
        runner_path='/bin/run_player_benchmarks',
        args=args,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb',
    )
    joined = ' '.join(cmd)
    for flag in (
        '--endurance_abort_phase=',
        '--endurance_abort_delay_ms=',
        '--endurance_abort_every=',
        '--endurance_present_timeout_ms=',
        '--endurance_abandon_retries=',
        '--endurance_seek_zero_every=',
        '--endurance_memory_ballast_mb=',
        '--endurance_cpu_load_threads=',
        '--endurance_cpu_duty_pct=',
    ):
      self.assertNotIn(flag, joined)
    self.assertEqual(endurance._compute_runner_timeout(args), 5300)

  def test_non_default_stress_flags_plumbed_and_timeout_scaled(self):
    args = endurance._parse_args([
        '-d',
        'SER',
        '--bundle-dir',
        '/tmp/b',
        '--iterations',
        '200',
        '--abort-phase',
        'cycle',
        '--abort-delay-ms',
        '35',
        '--abort-every',
        '3',
        '--present-timeout-ms',
        '8000',
        '--abandon-retries',
        '2',
        '--seek-zero-every',
        '4',
        '--memory-ballast-mb',
        '384',
        '--cpu-load-threads',
        '2',
        '--cpu-duty-pct',
        '60',
    ])
    cmd = endurance._build_runner_command(
        runner_path='/bin/run_player_benchmarks',
        args=args,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb',
    )
    for expected in (
        '--endurance_abort_phase=cycle',
        '--endurance_abort_delay_ms=35',
        '--endurance_abort_every=3',
        '--endurance_present_timeout_ms=8000',
        '--endurance_abandon_retries=2',
        '--endurance_seek_zero_every=4',
        '--endurance_memory_ballast_mb=384',
        '--endurance_cpu_load_threads=2',
        '--endurance_cpu_duty_pct=60',
    ):
      self.assertIn(expected, cmd)
    # Retries consume subsequent iterations out of --iterations (no multiplier):
    # 200 * (8 + 1) + 300 = 2100 > default 1800.
    self.assertEqual(endurance._compute_runner_timeout(args), 2100)
    args_no_retries = endurance._parse_args([
        '-d',
        'SER',
        '--bundle-dir',
        '/tmp/b',
        '--iterations',
        '200',
        '--present-timeout-ms',
        '8000',
        '--abandon-retries',
        '0',
    ])
    self.assertEqual(
        endurance._compute_runner_timeout(args),
        endurance._compute_runner_timeout(args_no_retries),
    )

  def test_cli_stress_flag_validation_rejects_out_of_bounds(self):
    bad_argvs = (
        ['--abort-phase', 'surface'],
        ['--abort-delay-ms', '-1'],
        ['--abort-delay-ms', '5001'],
        ['--abort-every', '0'],
        ['--present-timeout-ms', '-1'],
        ['--present-timeout-ms', '30001'],
        ['--abandon-retries', '-1'],
        ['--abandon-retries', '6'],
        ['--seek-zero-every', '-1'],
        ['--memory-ballast-mb', '-1'],
        ['--memory-ballast-mb', '2049'],
        ['--cpu-load-threads', '-1'],
        ['--cpu-load-threads', '9'],
        ['--cpu-duty-pct', '0'],
        ['--cpu-duty-pct', '101'],
    )
    for extra in bad_argvs:
      with self.subTest(extra=extra):
        with mock.patch('sys.stderr'):
          with self.assertRaises(SystemExit):
            endurance._parse_args(
                ['-d', 'SER', '--bundle-dir', '/tmp/b', *extra])

  def test_matrix_stress_keys_validation_and_command_plumbing(self):
    valid_cells = matrix.validate_matrix([
        {
            'name': 'stress_defaults',
            'iterations': 10,
            'abort_phase': 'none',
            'abort_delay_ms': 0,
            'abort_every': 1,
            'present_timeout_ms': 0,
            'abandon_retries': 0,
            'seek_zero_every': 0,
            'memory_ballast_mb': 0,
            'cpu_load_threads': 0,
            'cpu_duty_pct': 75,
        },
        {
            'name': 'stress_active',
            'iterations': 50,
            'abort_phase': 'preroll',
            'abort_delay_ms': 25,
            'abort_every': 2,
            'present_timeout_ms': 1200,
            'abandon_retries': 3,
            'seek_zero_every': 2,
            'memory_ballast_mb': 256,
            'cpu_load_threads': 3,
            'cpu_duty_pct': 80,
        },
    ])
    m_args = matrix._parse_args(
        ['--matrix', 'm.json', '-d', 'SER', '--out-dir', '/tmp/o'])
    default_cmd = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=valid_cells[0],
        bundle_dir='/tmp/o/stress_defaults',
    )
    for cli_flag in (
        '--abort-phase',
        '--abort-delay-ms',
        '--abort-every',
        '--present-timeout-ms',
        '--abandon-retries',
        '--seek-zero-every',
        '--memory-ballast-mb',
        '--cpu-load-threads',
        '--cpu-duty-pct',
    ):
      self.assertNotIn(cli_flag, default_cmd)

    active_cmd = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=valid_cells[1],
        bundle_dir='/tmp/o/stress_active',
    )
    expected_pairs = [
        ('--abort-phase', 'preroll'),
        ('--abort-delay-ms', '25'),
        ('--abort-every', '2'),
        ('--present-timeout-ms', '1200'),
        ('--abandon-retries', '3'),
        ('--seek-zero-every', '2'),
        ('--memory-ballast-mb', '256'),
        ('--cpu-load-threads', '3'),
        ('--cpu-duty-pct', '80'),
    ]
    for flag_name, flag_val in expected_pairs:
      idx = active_cmd.index(flag_name)
      self.assertEqual(active_cmd[idx + 1], flag_val)

    invalid_specs = (
        {
            'abort_phase': 'surface'
        },
        {
            'abort_delay_ms': 5001
        },
        {
            'abort_delay_ms': True
        },
        {
            'abort_every': 0
        },
        {
            'present_timeout_ms': 30001
        },
        {
            'abandon_retries': 6
        },
        {
            'seek_zero_every': -1
        },
        {
            'memory_ballast_mb': 2049
        },
        {
            'cpu_load_threads': 9
        },
        {
            'cpu_duty_pct': 0
        },
        {
            'cpu_duty_pct': 101
        },
    )
    for bad in invalid_specs:
      with self.subTest(bad=bad):
        with self.assertRaises(ValueError):
          matrix.validate_matrix([{'name': 'bad_cell', **bad}])

  def test_expected_stress_statuses_not_counted_as_failures_or_anomalies(self):
    with tempfile.TemporaryDirectory() as tmp:
      monitor = endurance.CsvMonitor(
          adb=mock.MagicMock(),
          remote_csv_path='/sdcard/Download/r.csv',
          dumpsys_dir=tmp,
          snapshot_every=0,
          anomaly_ms=1500.0,
      )
      for st in (
          'aborted_creating',
          'aborted_initialized',
          'aborted_preroll',
          'aborted_seeking',
          'abandoned',
          'seek_abandoned',
      ):
        self.assertIsNone(monitor._detect_anomaly({'status': st}))
      self.assertEqual(monitor._detect_anomaly({'status': 'error'}), 'error')

      csv_path = os.path.join(tmp, 'results.csv')
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('iteration,status,create_to_presenting_ms,destroy_ms,'
                'stress_action,mem_available_kb\n')
        f.write('0,ok,120.0,15.0,,512000\n')
        f.write('1,aborted_creating,,8.0,abort_creating,510000\n')
        f.write('2,aborted_initialized,,9.0,abort_initialized,509000\n')
        f.write('3,aborted_preroll,,12.0,abort_preroll,508000\n')
        f.write('4,aborted_seeking,110.0,14.0,abort_seeking,507000\n')
        f.write('5,abandoned,,20.0,abandon_timeout,506000\n')
        f.write('6,seek_abandoned,115.0,16.0,seek_zero,505000\n')
      summary = endurance._summarize_csv(csv_path)
      self.assertEqual(summary['row_count'], 7)
      self.assertEqual(summary['ok_count'], 1)
      self.assertEqual(summary['expected_stress_count'], 6)
      self.assertEqual(summary['failed_count'], 0)

      with open(os.path.join(tmp, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 0,
                'host_exit_code': 0,
                'args': {
                    'iterations': 7
                },
                'csv': summary,
            }, f)
      inspected = matrix.inspect_bundle(tmp, expected_iterations=7)
      self.assertTrue(inspected['complete'])
      self.assertEqual(inspected['failed_count'], 0)
      self.assertEqual(inspected['expected_stress_count'], 6)

  def test_count_player_implementation_lines(self):
    with tempfile.TemporaryDirectory() as tmp:
      missing = endurance.count_player_implementation_lines(
          os.path.join(tmp, 'missing.txt'))
      self.assertFalse(missing['available'])
      self.assertEqual(missing['exoplayer_library_init_lines'], 0)

      exo_path = os.path.join(tmp, 'exo.txt')
      with open(exo_path, 'w', encoding='utf-8') as f:
        f.writelines([
            '12-09 14:00:29.100  3230  3273 I starboard: [player_worker/1:INFO:'
            'exoplayer_bridge.cc(110)] New instance of ExoPlayerBridge is '
            'created. We have 1 instances in total.\n',
            '12-09 14:00:29.130  3230  3273 I ExoPlayerImpl: Init 30bc8dd '
            '[AndroidXMedia3/1.2.0] [kirkwood, Google TV Streamer, Google, 34]'
            '\n',
            '12-09 14:00:29.592  3230  3274 I ExoPlayerImpl: Release 30bc8dd '
            '[AndroidXMedia3/1.2.0]\n',
            '12-09 14:50:33.281  5617  7504 E starboard_media: ExoPlayer '
            'release timed out!\n',
            'logcat: Unexpected EOF!\n',
        ])
      exo = endurance.count_player_implementation_lines(exo_path)
      self.assertTrue(exo['available'])
      self.assertEqual(exo['exoplayer_library_init_lines'], 1)
      self.assertEqual(exo['exoplayer_bridge_created_lines'], 1)
      self.assertEqual(exo['default_player_lines'], 0)
      self.assertEqual(exo['exoplayer_release_timeout_lines'], 1)
      self.assertTrue(exo['logcat_unexpected_eof'])

      default_path = os.path.join(tmp, 'default.txt')
      with open(default_path, 'w', encoding='utf-8') as f:
        f.write('12-09 14:58:54.100  6600  6643 I starboard: [player_worker/1:'
                'INFO:media_codec_decoder.cc(1)] video_decoder_poll_interval('
                'msec)=1, use_dual_threads=false\n')
      default = endurance.count_player_implementation_lines(default_path)
      self.assertEqual(default['default_player_lines'], 1)
      self.assertEqual(default['exoplayer_library_init_lines'], 0)
      self.assertEqual(default['exoplayer_bridge_created_lines'], 0)
      self.assertFalse(default['logcat_unexpected_eof'])

      # Another app's ExoPlayer is not counted once the test process is known,
      # and an EOF notice glued to a cut-off line is still seen.
      mixed_path = os.path.join(tmp, 'mixed.txt')
      with open(mixed_path, 'w', encoding='utf-8') as f:
        f.writelines([
            '12-09 14:00:00.100  1000  1010 I ActivityManager: Start proc '
            '700:org.chromium.native_test:test_process/u0a123\n',
            '12-09 14:00:01.000   700   710 I starboard: [player_worker/1:'
            'INFO:media_codec_decoder.cc(1)] video_decoder_poll_interval('
            'msec)=1, use_dual_threads=false\n',
            '12-09 14:00:02.000  4321  4330 I ExoPlayerImpl: Init 1a2b3c4 '
            '[AndroidXMedia3/1.4.1] [launcher]\n',
            '12-09 14:00:03.000   700   710 I starboard: [player_worker/1:'
            'INFO:media_codec_decoder.cc(1)] video_decoder_poll_interlogcat: '
            'Unexpected EOF!\n',
        ])
      mixed = endurance.count_player_implementation_lines(mixed_path)
      self.assertEqual(mixed['default_player_lines'], 1)
      self.assertEqual(mixed['exoplayer_library_init_lines'], 0)
      self.assertTrue(mixed['logcat_unexpected_eof'])

  def test_count_field_signature_errors(self):
    with tempfile.TemporaryDirectory() as tmp:
      logcat_path = os.path.join(tmp, 'logcat.txt')
      lines = [
          '11-16 12:00:00.100  1000  1010 I ActivityManager: '
          'Start proc 700:org.chromium.native_test:test_process/u0a123\n',
          # Test process reinit start failed -> 1 line, matches 3 sub-patterns.
          '11-16 12:00:01.000   700   712 E starboard: '
          'Failed to reinitialize codec with error: '
          'java.lang.IllegalStateException: start failed\n',
          # Test process init start failed.
          '11-16 12:00:01.100   700   712 E starboard: '
          'Failed to initialize video decoder with error: start failed\n',
          # Out-of-process OMX hardware + insufficient resources errors.
          '11-16 12:00:01.200   600   620 E ACodec  : '
          '[OMX.MTK.VIDEO.DECODER.AVC] signalError(omxError 0x80001009)\n',
          '11-16 12:00:01.300   600   620 E ACodec  : '
          'configureCodec returning error 0x80001000 (-2147479552)\n',
          # Test process queueInputBuffer status 10.
          '11-16 12:00:01.400   700   712 E MediaCodecBridge: '
          'queueInputBuffer failed: status=10\n',
          # Unrelated non-codec service logging "start failed": ignored.
          '11-16 12:00:01.500  1200  1210 W WifiService: scan start failed\n',
          # 64-bit hex addresses/masks starting with 0x80001000.. or
          # 0x80001009.. must not match 32-bit OMX error codes.
          '11-16 12:00:01.600   600   620 E DEBUG   : '
          'x0 0x8000100000 x1 0x80001009ff\n',
          # Benign MediaTek mma map virtual-address line (exact device false
          # positive) and va:/pa: address lines must never match hex errors.
          '11-16 12:00:01.650   500   505 I mma_drv : '
          'mma map, pid: 500, pa: 0x207bfd000, va: 0x80001000\n',
          '11-16 12:00:01.660   600   620 E OMXNodeInstance: '
          'error mapping pa: 0x207bfd000, va: 0x80001000\n',
          # Non-error OMX buffer log and non-codec error with 0x80001000.
          '11-16 12:00:01.670   600   620 I OMXNodeInstance: '
          'allocated handle 0x80001000\n',
          '11-16 12:00:01.680  1200  1210 E DisplayDriver: '
          'ioctl failed with 0x80001000\n',
          # Additional Sony mt5895 / MediaTek device failure signatures.
          '11-16 12:00:01.700   700   712 E starboard: '
          'OnMediaCodecError (video): CodecException\n',
          '11-16 12:00:01.710   700   712 E MediaCodec: '
          'onError error_neg_-2147483648\n',
          '11-16 12:00:01.720   600   620 E MediaCodec: '
          'Codec reported err 0x80000000, actionCode 0\n',
          '11-16 12:00:01.730   600   620 E OMXNodeInstance: '
          'NotifyEvent FatalError\n',
          '11-16 12:00:01.740   600   620 E MtkOmxVdec: '
          'Decode Fatal Error\n',
      ]
      with open(logcat_path, 'w', encoding='utf-8') as f:
        f.writelines(lines)
      res = endurance.count_field_signature_errors(logcat_path)
      self.assertTrue(res['available'])
      self.assertEqual(res['field_error_count'], 10)
      by_sig = res['by_signature']
      self.assertEqual(by_sig['reinit_start_failed'], 1)
      self.assertEqual(by_sig['reinit_failed'], 1)
      self.assertEqual(by_sig['init_start_failed'], 1)
      self.assertEqual(by_sig['start_failed'], 2)
      self.assertEqual(by_sig['omx_hardware_0x80001009'], 1)
      self.assertEqual(by_sig['omx_insufficient_resources_0x80001000'], 1)
      self.assertEqual(by_sig['queue_input_status_10'], 1)
      self.assertEqual(by_sig['on_media_codec_error'], 1)
      self.assertEqual(by_sig['error_neg_int_min'], 1)
      self.assertEqual(by_sig['codec_reported_err_0x80000000'], 1)
      self.assertEqual(by_sig['notify_event_fatal_error'], 1)
      self.assertEqual(by_sig['decode_fatal_error'], 1)

  def test_lmk_requires_short_iterations_and_matching_test_process_pid(self):
    with tempfile.TemporaryDirectory() as tmp:
      # 1) Completed run (2/2 rows, status=error, runner_exit_code=1) with an
      # LMK exit on the idle main process (or even :test_process post-run) must
      # remain complete and report real failures, never `lmk_killed`.
      done_dir = os.path.join(tmp, 'completed_with_errors')
      os.makedirs(done_dir)
      csv_path = os.path.join(done_dir, 'results.csv')
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('iteration,status,create_to_presenting_ms,destroy_ms\n')
        f.write('0,error,,10.0\n')
        f.write('1,error,,11.0\n')
      logcat_done = os.path.join(done_dir, 'logcat.txt')
      with open(logcat_done, 'w', encoding='utf-8') as f:
        f.write('11-16 12:00:00.100  1000  1010 I ActivityManager: '
                'Start proc 700:org.chromium.native_test:test_process/u0a1\n'
                '11-16 12:00:02.000   400   400 I lowmemorykiller: '
                'Kill \'org.chromium.native_test\' (699), uid 10123\n')
      exit_text_main_and_test = (
          'Activity Manager Process Exit Info:\n'
          '  ApplicationExitInfo #0:\n'
          '    timestamp=2026-11-16 12:00:03.000\n'
          '    pid=700\n'
          '    process=org.chromium.native_test:test_process\n'
          '    reason=3 (LOW_MEMORY)\n'
          '  ApplicationExitInfo #1:\n'
          '    timestamp=2026-11-16 12:00:02.000\n'
          '    pid=699\n'
          '    process=org.chromium.native_test\n'
          '    reason=3 (LOW_MEMORY)\n')
      with open(
          os.path.join(done_dir, 'exit_info.txt'), 'w', encoding='utf-8') as f:
        f.write(exit_text_main_and_test)
      cls_done = endurance.classify_process_exit(
          exit_text_main_and_test,
          logcat_path=logcat_done,
          iterations_fell_short=False,
      )
      self.assertFalse(cls_done['lmk_killed'])
      with open(
          os.path.join(done_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 1,
                'host_exit_code': 1,
                'args': {
                    'iterations': 2
                },
                'csv': endurance._summarize_csv(csv_path),
                'process_exit_info': {
                    'lmk_killed': True
                },
            }, f)
      inspected_done = matrix.inspect_bundle(done_dir, expected_iterations=2)
      self.assertTrue(inspected_done['complete'])
      self.assertIsNone(inspected_done['incomplete_reason'])
      self.assertFalse(inspected_done['lmk_killed'])
      self.assertEqual(inspected_done['failed_count'], 2)

      # 2) Incomplete run (1/2 rows) where logcat identifies pid=700 for
      # `:test_process`, while exit_info/logcat only show LMK for main process
      # `org.chromium.native_test` (pid=699) or stale `:test_process` pid=555.
      short_dir = os.path.join(tmp, 'short_unmatched')
      os.makedirs(short_dir)
      short_csv = os.path.join(short_dir, 'results.csv')
      with open(short_csv, 'w', encoding='utf-8') as f:
        f.write('iteration,status,create_to_presenting_ms,destroy_ms\n')
        f.write('0,ok,100.0,10.0\n')
      short_logcat = os.path.join(short_dir, 'logcat.txt')
      with open(short_logcat, 'w', encoding='utf-8') as f:
        f.write('11-16 12:00:00.100  1000  1010 I ActivityManager: '
                'Start proc 700:org.chromium.native_test:test_process/u0a1\n'
                '11-16 12:00:01.000   400   400 I lmkd: '
                'Kill 699:org.chromium.native_test\n'
                '11-16 12:00:01.100   400   400 I lmkd: '
                'Kill 555:org.chromium.native_test:test_process\n')
      unmatched_exit = ('Activity Manager Process Exit Info:\n'
                        '  ApplicationExitInfo #0:\n'
                        '    timestamp=2026-11-16 12:00:01.200\n'
                        '    pid=699\n'
                        '    process=org.chromium.native_test\n'
                        '    reason=3 (LOW_MEMORY)\n'
                        '  ApplicationExitInfo #1:\n'
                        '    timestamp=2026-11-16 11:55:00.000\n'
                        '    pid=555\n'
                        '    process=org.chromium.native_test:test_process\n'
                        '    reason=3 (LOW_MEMORY)\n')
      with open(
          os.path.join(short_dir, 'exit_info.txt'), 'w', encoding='utf-8') as f:
        f.write(unmatched_exit)
      cls_unmatched = endurance.classify_process_exit(
          unmatched_exit,
          logcat_path=short_logcat,
          iterations_fell_short=True,
      )
      self.assertFalse(cls_unmatched['lmk_killed'])
      self.assertFalse(cls_unmatched['logcat_lmk'])
      with open(
          os.path.join(short_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 1,
                'host_exit_code': 1,
                'args': {
                    'iterations': 2
                },
                'csv': endurance._summarize_csv(short_csv),
            }, f)
      inspected_short = matrix.inspect_bundle(short_dir, expected_iterations=2)
      self.assertFalse(inspected_short['complete'])
      self.assertFalse(inspected_short['lmk_killed'])
      self.assertNotEqual(inspected_short['incomplete_reason'], 'lmk_killed')

  def test_stress_cli_help_documents_seek_zero_flush_and_retry_contract(self):
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
      with self.assertRaises(SystemExit):
        endurance._parse_args(['--help'])
    help_text = ' '.join(buf.getvalue().split())
    self.assertIn('Media.EnableFlushDuringSeek=1', help_text)
    self.assertIn('following iterations', help_text)
    self.assertIn('cleared on ok', help_text)
    self.assertIn('kSbPlayerErrorCapabilityChanged', help_text)
    self.assertIn('--max-video-resolution', help_text)

  def test_video_switch_flags_plumbing_validation_and_playback_error(self):
    # Default OFF: flags omitted from runner command and matrix command.
    default_args = endurance._parse_args(
        ['-d', 'SER', '--bundle-dir', '/tmp/b'])
    default_cmd = endurance._build_runner_command(
        runner_path='/bin/run_player_benchmarks',
        args=default_args,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb',
    )
    joined_default = ' '.join(default_cmd)
    self.assertNotIn('--endurance_switch_videos=', joined_default)
    self.assertNotIn('--endurance_switch_every_ms=', joined_default)

    ladder = ('vertical_1080p_24_fps_399_av1.dmp,'
              'vertical_480p_24_fps_397_av1.dmp,'
              'vertical_720p_24_fps_398_av1.dmp')
    active_args = endurance._parse_args([
        '-d',
        'SER',
        '--bundle-dir',
        '/tmp/b',
        '--playback-ms',
        '30000',
        '--switch-videos',
        ladder,
        '--switch-every-ms',
        '5000',
    ])
    active_cmd = endurance._build_runner_command(
        runner_path='/bin/run_player_benchmarks',
        args=active_args,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb',
    )
    self.assertIn(f'--endurance_switch_videos={ladder}', active_cmd)
    self.assertIn('--endurance_switch_every_ms=5000', active_cmd)

    # CLI validation rejects unpaired or malformed switch options.
    bad_cli_cases = (
        ['--switch-videos', ladder],
        ['--switch-videos', ladder, '--switch-every-ms', '0'],
        ['--switch-every-ms', '5000'],
        ['--switch-every-ms', '-1'],
        ['--switch-videos', 'a.dmp,,b.dmp', '--switch-every-ms', '5000'],
        ['--switch-videos', 'a.dmp, b.dmp', '--switch-every-ms', '5000'],
    )
    for extra in bad_cli_cases:
      with self.subTest(extra=extra):
        with mock.patch('sys.stderr'):
          with self.assertRaises(SystemExit):
            endurance._parse_args(
                ['-d', 'SER', '--bundle-dir', '/tmp/b', *extra])

    # Matrix JSON validation and command plumbing.
    cells = matrix.validate_matrix([
        {
            'name': 'switch_off',
            'iterations': 5,
            'switch_videos': '',
            'switch_every_ms': 0,
        },
        {
            'name': 'switch_on',
            'iterations': 5,
            'playback_ms': 30000,
            'switch_videos': ladder,
            'switch_every_ms': 5000,
        },
    ])
    m_args = matrix._parse_args(
        ['--matrix', 'm.json', '-d', 'SER', '--out-dir', '/tmp/o'])
    off_cmd = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=cells[0],
        bundle_dir='/tmp/o/switch_off',
    )
    self.assertNotIn('--switch-videos', off_cmd)
    self.assertNotIn('--switch-every-ms', off_cmd)

    on_cmd = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=cells[1],
        bundle_dir='/tmp/o/switch_on',
    )
    self.assertEqual(on_cmd[on_cmd.index('--switch-videos') + 1], ladder)
    self.assertEqual(on_cmd[on_cmd.index('--switch-every-ms') + 1], '5000')

    for bad_cell in (
        {
            'switch_videos': ladder
        },
        {
            'switch_videos': ladder,
            'switch_every_ms': 0
        },
        {
            'switch_every_ms': 5000
        },
        {
            'switch_every_ms': -1
        },
        {
            'switch_every_ms': True
        },
        {
            'switch_videos': ['a.dmp'],
            'switch_every_ms': 5000
        },
        {
            'switch_videos': 'a.dmp,,b.dmp',
            'switch_every_ms': 5000
        },
        {
            'switch_videos': 'a.dmp, b.dmp',
            'switch_every_ms': 5000
        },
    ):
      with self.subTest(bad_cell=bad_cell):
        with self.assertRaises(ValueError):
          matrix.validate_matrix([{'name': 'bad_switch', **bad_cell}])

    # playback_error during ABR switching remains a real failure with
    # playback_video_switches appended at the end.
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('iteration,status,error_code,error_message,'
                'create_to_presenting_ms,destroy_ms,stress_action,'
                'mem_available_kb,playback_video_switches\n')
        f.write('0,ok,,,120.0,15.0,,510000,6\n')
        f.write('1,playback_error,1,"Video frame size exceeds max '
                'resolution.",115.0,14.0,,508000,1\n')
      summary = endurance._summarize_csv(csv_path)
      self.assertEqual(summary['row_count'], 2)
      self.assertEqual(summary['ok_count'], 1)
      self.assertEqual(summary['expected_stress_count'], 0)
      self.assertEqual(summary['failed_count'], 1)
      with open(os.path.join(tmp, 'manifest.json'), 'w', encoding='utf-8') as f:
        json.dump(
            {
                'setup_error': None,
                'runner_timed_out': False,
                'runner_exit_code': 1,
                'host_exit_code': 1,
                'args': {
                    'iterations': 2,
                    'switch_videos': ladder,
                    'switch_every_ms': 5000,
                },
                'csv': summary,
            }, f)
      inspected = matrix.inspect_bundle(tmp, expected_iterations=2)
      self.assertTrue(inspected['complete'])
      self.assertEqual(inspected['failed_count'], 1)

  def test_concurrent_decoder_flags_matrix_and_failures(self):
    # Default OFF omits all concurrent-mode flags from the runner command.
    default_args = endurance._parse_args(
        ['-d', 'SER1', '--bundle-dir', '/tmp/c_off'])
    default_cmd = endurance._build_runner_command(
        runner_path='out/bin/run_player_benchmarks',
        args=default_args,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/out.csv',
        adb_path='adb',
    )
    joined_default = ' '.join(default_cmd)
    self.assertNotIn('--endurance_concurrent_mode=', joined_default)
    self.assertNotIn('--endurance_holder_video=', joined_default)
    self.assertNotIn('--endurance_holder_recreate_every=', joined_default)
    self.assertNotIn('--endurance_overlap_ms=', joined_default)

    # Mode A (holder) plumbing + timeout budget.
    holder_args = endurance._parse_args([
        '-d',
        'SER1',
        '--bundle-dir',
        '/tmp/c_holder',
        '--iterations',
        '20',
        '--concurrent-mode',
        'holder',
        '--holder-video',
        'vertical_1080p_24_fps_399_av1.dmp',
        '--holder-recreate-every',
        '5',
    ])
    holder_cmd = endurance._build_runner_command(
        runner_path='out/bin/run_player_benchmarks',
        args=holder_args,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/out.csv',
        adb_path='adb',
    )
    self.assertIn('--endurance_concurrent_mode=holder', holder_cmd)
    self.assertIn('--endurance_holder_video=vertical_1080p_24_fps_399_av1.dmp',
                  holder_cmd)
    self.assertIn('--endurance_holder_recreate_every=5', holder_cmd)
    self.assertNotIn('--endurance_overlap_ms=', ' '.join(holder_cmd))

    # Mode B (overlap): positive, zero, and negative overlap_ms (both forms).
    for raw_overlap, expect_flag in (
        ('250', '--endurance_overlap_ms=250'),
        ('0', None),
        ('-1', '--endurance_overlap_ms=-1'),
        ('-25', '--endurance_overlap_ms=-25'),
    ):
      with self.subTest(raw_overlap=raw_overlap):
        ov_args = endurance._parse_args([
            '-d',
            'SER1',
            '--bundle-dir',
            '/tmp/c_ov',
            '--concurrent-mode',
            'overlap',
            f'--overlap-ms={raw_overlap}',
        ])
        ov_cmd = endurance._build_runner_command(
            runner_path='out/bin/run_player_benchmarks',
            args=ov_args,
            shard_timeout_sec=1800,
            remote_csv_path='/sdcard/Download/out.csv',
            adb_path='adb',
        )
        self.assertIn('--endurance_concurrent_mode=overlap', ov_cmd)
        if expect_flag is None:
          self.assertNotIn('--endurance_overlap_ms=', ' '.join(ov_cmd))
        else:
          self.assertIn(expect_flag, ov_cmd)

    # Space-separated negative value also parses cleanly in argparse.
    neg_space_args = endurance._parse_args([
        '-d',
        'SER1',
        '--bundle-dir',
        '/tmp/c_neg',
        '--concurrent-mode',
        'overlap',
        '--overlap-ms',
        '-20',
    ])
    self.assertEqual(neg_space_args.overlap_ms, -20)

    # Positive overlap_ms expands the automatic runner timeout budget.
    long_ov_args = endurance._parse_args([
        '-d',
        'SER1',
        '--bundle-dir',
        '/tmp/c_ov_long',
        '--iterations',
        '500',
        '--concurrent-mode',
        'overlap',
        '--overlap-ms',
        '2000',
    ])
    base_long_args = endurance._parse_args([
        '-d',
        'SER1',
        '--bundle-dir',
        '/tmp/c_base_long',
        '--iterations',
        '500',
    ])
    self.assertGreater(
        endurance._compute_runner_timeout(long_ov_args),
        endurance._compute_runner_timeout(base_long_args),
    )

    # F3 regression: negative overlap_ms < -1 sleeps |overlap_ms| ms per
    # iteration and must expand the runner timeout; -1 has 0 ms stagger.
    neg_stagger_args = endurance._parse_args([
        '-d',
        'SER1',
        '--bundle-dir',
        '/tmp/c_ov_neg_long',
        '--iterations',
        '1000',
        '--concurrent-mode',
        'overlap',
        '--overlap-ms=-5000',
    ])
    neg_race_args = endurance._parse_args([
        '-d',
        'SER1',
        '--bundle-dir',
        '/tmp/c_ov_neg1',
        '--iterations',
        '1000',
        '--concurrent-mode',
        'overlap',
        '--overlap-ms=-1',
    ])
    base_1000_args = endurance._parse_args([
        '-d',
        'SER1',
        '--bundle-dir',
        '/tmp/c_base_1000',
        '--iterations',
        '1000',
    ])
    base_1000_timeout = endurance._compute_runner_timeout(base_1000_args)
    self.assertEqual(
        endurance._compute_runner_timeout(neg_race_args), base_1000_timeout)
    self.assertEqual(
        endurance._compute_runner_timeout(neg_stagger_args),
        base_1000_timeout + 5000)

    # Invalid CLI flag combinations are rejected.
    for bad_argv in (
        ['--holder-video', 'a.dmp'],
        ['--concurrent-mode', 'overlap', '--holder-video', 'a.dmp'],
        ['--concurrent-mode', 'holder', '--holder-video', 'a.dmp,b.dmp'],
        ['--concurrent-mode', 'holder', '--holder-video', 'a .dmp'],
        ['--holder-recreate-every', '5'],
        ['--concurrent-mode', 'holder', '--holder-recreate-every', '-1'],
        ['--overlap-ms', '100'],
        ['--concurrent-mode', 'holder', '--overlap-ms', '100'],
        ['--concurrent-mode', 'overlap', '--overlap-ms=-5001'],
        ['--concurrent-mode', 'overlap', '--overlap-ms', '30001'],
        ['--concurrent-mode', 'overlap', '--color-mode', 'hdr10'],
    ):
      with self.subTest(bad_argv=bad_argv):
        with mock.patch('sys.stderr'):
          with self.assertRaises(SystemExit):
            endurance._parse_args(['-d', 'SER1', '--bundle-dir', '/tmp/c_bad'] +
                                  bad_argv)

    # Matrix validation + build_cell_command round-trips cleanly.
    cells = matrix.validate_matrix([
        {
            'name': 'c_off',
            'iterations': 5,
            'concurrent_mode': 'none',
            'holder_video': '',
            'holder_recreate_every': 0,
            'overlap_ms': 0,
        },
        {
            'name': 'c_holder',
            'iterations': 5,
            'concurrent_mode': 'holder',
            'holder_video': 'vertical_1080p_24_fps_399_av1.dmp',
            'holder_recreate_every': 3,
        },
        {
            'name': 'c_overlap_neg',
            'iterations': 5,
            'concurrent_mode': 'overlap',
            'overlap_ms': -25,
        },
    ])
    m_args = matrix._parse_args([
        '--matrix',
        '/tmp/m.json',
        '-d',
        'SER1',
        '--out-dir',
        '/tmp/o',
    ])
    off_cmd = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=cells[0],
        bundle_dir='/tmp/o/c_off',
    )
    self.assertNotIn('--concurrent-mode', off_cmd)
    self.assertNotIn('--holder-video', off_cmd)
    self.assertNotIn('--holder-recreate-every', off_cmd)
    self.assertFalse(any(a.startswith('--overlap-ms') for a in off_cmd))

    holder_m_cmd = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=cells[1],
        bundle_dir='/tmp/o/c_holder',
    )
    self.assertEqual(holder_m_cmd[holder_m_cmd.index('--concurrent-mode') + 1],
                     'holder')
    self.assertEqual(holder_m_cmd[holder_m_cmd.index('--holder-video') + 1],
                     'vertical_1080p_24_fps_399_av1.dmp')
    self.assertEqual(
        holder_m_cmd[holder_m_cmd.index('--holder-recreate-every') + 1], '3')

    ov_m_cmd = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=cells[2],
        bundle_dir='/tmp/o/c_overlap_neg',
    )
    self.assertIn('--overlap-ms=-25', ov_m_cmd)
    reparsed = endurance._parse_args(ov_m_cmd[2:])
    self.assertEqual(reparsed.concurrent_mode, 'overlap')
    self.assertEqual(reparsed.overlap_ms, -25)

    for bad_cell in (
        {
            'concurrent_mode': 'bogus'
        },
        {
            'holder_video': 'a.dmp'
        },
        {
            'concurrent_mode': 'holder',
            'holder_video': 'a.dmp,b.dmp'
        },
        {
            'holder_recreate_every': 2
        },
        {
            'concurrent_mode': 'holder',
            'holder_recreate_every': True
        },
        {
            'overlap_ms': 100
        },
        {
            'concurrent_mode': 'overlap',
            'overlap_ms': -5001
        },
        {
            'concurrent_mode': 'overlap',
            'overlap_ms': 30001
        },
        {
            'concurrent_mode': 'overlap',
            'overlap_ms': False
        },
        {
            'concurrent_mode': 'overlap',
            'color_mode': 'hdr10'
        },
    ):
      with self.subTest(bad_cell=bad_cell):
        with self.assertRaises(ValueError):
          matrix.validate_matrix([{'name': 'bad_conc', **bad_cell}])

    # holder_error and overlap_error are counted as real failures, and new
    # field signatures (0x80001013 and NO_MEMORY / 0xfffffff4) are matched with
    # word boundaries.
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('iteration,status,error_code,error_message,'
                'create_to_presenting_ms,destroy_ms,stress_action,'
                'mem_available_kb,playback_video_switches,'
                'concurrent_mode,concurrent_alive,concurrent_overlap_ms\n')
        f.write('0,ok,,,120.0,15.0,,510000,0,holder,1,210.500\n')
        f.write('1,holder_error,1,"[holder] OMX_ErrorResourcesPreempted '
                '0x80001013",118.0,14.0,,508000,0,holder,1,195.000\n')
        f.write('2,overlap_error,1,"[prev_overlap] NO_MEMORY 0xfffffff4",'
                '119.0,16.0,,506000,0,overlap,1,42.250\n')
      summary = endurance._summarize_csv(csv_path)
      self.assertEqual(summary['row_count'], 3)
      self.assertEqual(summary['ok_count'], 1)
      self.assertEqual(summary['expected_stress_count'], 0)
      self.assertEqual(summary['failed_count'], 2)

      log_path = os.path.join(tmp, 'logcat.txt')
      with open(log_path, 'w', encoding='utf-8') as f:
        f.write('11-17 10:00:01.000 1000 1001 E ACodec: '
                'OMX_ErrorResourcesPreempted 0x80001013\n'
                '11-17 10:00:02.000 1000 1001 E MediaCodec: create failed '
                'NO_MEMORY (0xfffffff4)\n'
                '11-17 10:00:03.000 9999 9999 I UnrelatedTag: 0x800010130 '
                '0xfffffff40\n')
      sig = endurance.count_field_signature_errors(log_path)
      self.assertEqual(
          sig['by_signature']['omx_resources_preempted_0x80001013'], 1)
      self.assertEqual(sig['by_signature']['no_memory_0xfffffff4'], 1)
      self.assertEqual(sig['field_error_count'], 2)

      # F5 regression: slow prev_overlap_destroy_ms counts as a stall in matrix
      # inspection and triggers an overlap_destroy_slow anomaly even when the
      # row's own destroy_ms is empty (deferred) or fast (final row).
      ov_csv = os.path.join(tmp, 'overlap_results.csv')
      with open(ov_csv, 'w', encoding='utf-8') as f:
        f.write('iteration,status,error_code,error_message,'
                'create_to_presenting_ms,destroy_ms,stress_action,'
                'mem_available_kb,playback_video_switches,'
                'concurrent_mode,concurrent_alive,concurrent_overlap_ms,'
                'prev_overlap_destroy_ms\n')
        f.write('0,ok,,,120.0,,,510000,0,overlap,0,,\n')
        f.write('1,ok,,,125.0,18.0,,508000,0,overlap,1,200.0,1850.0\n')
      ov_dir = os.path.join(tmp, 'ov_bundle')
      os.makedirs(ov_dir)
      shutil.copy(ov_csv, os.path.join(ov_dir, 'results.csv'))
      with open(
          os.path.join(ov_dir, 'manifest.json'), 'w', encoding='utf-8') as f:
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
                'csv': endurance._summarize_csv(ov_csv),
            }, f)
      inspected_ov = matrix.inspect_bundle(
          ov_dir, expected_iterations=2, stall_ms=1500.0)
      self.assertTrue(inspected_ov['complete'])
      self.assertEqual(inspected_ov['stall_count'], 1)
      self.assertIn(('prev_overlap_destroy_ms', 'overlap_destroy_slow'),
                    endurance._LATENCY_COLUMNS)

  def test_min_presented_ratio_cli_matrix_and_failure_accounting(self):
    # Default-off omits --endurance_min_presented_ratio from runner command.
    default_args = endurance._parse_args(
        ['-d', 'SER', '--bundle-dir', '/tmp/o', '--playback-ms', '5000'])
    self.assertEqual(default_args.min_presented_ratio, 0.0)
    default_cmd = endurance._build_runner_command(
        runner_path='out/bin/run_player_benchmarks',
        args=default_args,
        shard_timeout_sec=120,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb')
    self.assertFalse(
        any('--endurance_min_presented_ratio=' in tok for tok in default_cmd))

    # Positive ratio passes --endurance_min_presented_ratio.
    enabled_args = endurance._parse_args([
        '-d',
        'SER',
        '--bundle-dir',
        '/tmp/o',
        '--playback-ms',
        '5000',
        '--min-presented-ratio',
        '0.5',
    ])
    self.assertAlmostEqual(enabled_args.min_presented_ratio, 0.5)
    enabled_cmd = endurance._build_runner_command(
        runner_path='out/bin/run_player_benchmarks',
        args=enabled_args,
        shard_timeout_sec=120,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb')
    self.assertIn('--endurance_min_presented_ratio=0.5', enabled_cmd)

    # Out-of-range or non-finite values are rejected by CLI parser.
    for bad in ('-0.1', '1.01', 'nan', 'inf'):
      with self.assertRaises(SystemExit):
        endurance._parse_args([
            '-d',
            'SER',
            '--bundle-dir',
            '/tmp/o',
            '--min-presented-ratio',
            bad,
        ])

    # Matrix validation accepts [0, 1] int/float and rejects bool / bad values.
    valid_cells = matrix.validate_matrix([
        {
            'name': 'play_off',
            'playback_ms': 5000,
            'min_presented_ratio': 0,
        },
        {
            'name': 'play_on',
            'playback_ms': 5000,
            'min_presented_ratio': 0.5,
        },
    ])
    matrix_args = matrix._parse_args([
        '--matrix',
        '/tmp/m.json',
        '-d',
        'SER',
        '--out-dir',
        '/tmp/o',
    ])
    cmd_off = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=matrix_args,
        cell=valid_cells[0],
        bundle_dir='/tmp/o/play_off',
    )
    self.assertNotIn('--min-presented-ratio', cmd_off)
    cmd_on = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=matrix_args,
        cell=valid_cells[1],
        bundle_dir='/tmp/o/play_on',
    )
    idx = cmd_on.index('--min-presented-ratio')
    self.assertEqual(cmd_on[idx + 1], '0.5')
    reparsed = endurance._parse_args(cmd_on[2:])
    self.assertAlmostEqual(reparsed.min_presented_ratio, 0.5)

    for bad_val in (True, -0.01, 1.5, float('nan'), '0.5'):
      with self.assertRaises(ValueError):
        matrix.validate_matrix([{
            'name': 'bad_ratio',
            'min_presented_ratio': bad_val,
        }])

    # playback_video_stalled is counted as a real failure in _summarize_csv
    # and triggers an anomaly in the CSV monitor.
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write(
            'iteration,start_time,start_epoch_ms,video,gap_ms,create_ms,'
            'create_to_initialized_ms,create_to_presenting_ms,seeks_completed,'
            'seek_median_ms,seek_max_ms,destroy_ms,status,error_code,'
            'error_message,startup_wall_ms,startup_cpu_ms,playback_wall_ms,'
            'playback_cpu_ms,playback_media_ms,playback_loops,'
            'playback_total_video_frames,playback_dropped_video_frames,rss_kb,'
            'rss_peak_kb,end_epoch_ms,playback_written_video_frames,'
            'playback_steady_media_ms,playback_steady_wall_ms,'
            'playback_steady_spans,playback_early_dropped_video_frames,'
            'playback_steady_rate,playback_steady_max_residual_ms,'
            'seek_wall_ms,seek_cpu_ms,stress_action,mem_available_kb,'
            'playback_video_switches,concurrent_mode,concurrent_alive,'
            'concurrent_overlap_ms,prev_overlap_destroy_ms,'
            'playback_video_frames_due,playback_video_frames_presented,'
            'playback_video_first_frame_only,playback_video_samples_written,'
            'playback_video_samples_consumed,'
            'playback_video_samples_consumed_preroll\n')
        # Fast decoder (Sony OMX 3 s VP9): 41 consumed in preroll + 31 in play
        # = 72/72 written, 71/71 presented -> status=ok.
        f.write(
            '0,2026-11-17 00:00:00.000,1000,vp9_3s.dmp,,10.0,15.0,100.0,0,,,'
            '20.0,ok,,,105.0,20.0,3000.0,50.0,3000.0,0,71,0,1000,1200,4000,0,'
            '2000.0,2000.0,1,0,1.0,10.0,0.0,0.0,,500000,0,,,,,71,71,0,72,72,'
            '41\n')
        # Decoder stops after N=8 frames (preroll=8, play=0) -> stalled.
        f.write(
            '1,2026-11-17 00:00:06.000,7000,av1_10s.dmp,0.0,10.0,15.0,100.0,0,'
            ',,20.0,playback_video_stalled,,"video playback stalled: '
            'presented=8 due=120 written=240 consumed=8 (preroll=8 play=0) '
            'dropped=0 ratio=0.067 < min_presented_ratio=0.500 '
            'first_frame_only=1",105.0,20.0,5000.0,50.0,5000.0,0,120,0,1000,'
            '1200,12000,0,3000.0,3000.0,1,0,1.0,10.0,0.0,0.0,,500000,0,,,,,120,'
            '8,1,240,8,8\n')
      summary = endurance._summarize_csv(csv_path)
      self.assertEqual(summary['row_count'], 2)
      self.assertEqual(summary['ok_count'], 1)
      self.assertEqual(summary['expected_stress_count'], 0)
      self.assertEqual(summary['failed_count'], 1)
      self.assertEqual(summary['status_counts'], {
          'ok': 1,
          'playback_video_stalled': 1,
      })
      monitor = endurance.CsvMonitor(
          adb=mock.MagicMock(),
          remote_csv_path='/sdcard/Download/r.csv',
          dumpsys_dir=tmp,
          snapshot_every=0,
          anomaly_ms=1500.0,
          iterations=2)
      self.assertEqual(
          monitor._detect_anomaly({'status': 'playback_video_stalled'}),
          'playback_video_stalled')


class StartTriggerAndSurfaceLostTest(unittest.TestCase):
  """Tests start-trigger flags, timeout scaling, surface_lost, and phases."""

  # pylint: disable=protected-access

  def test_default_omits_start_trigger_flags(self):
    args = endurance._parse_args(
        ['-d', 'SER', '--bundle-dir', '/tmp/b', '--iterations', '5'])
    self.assertEqual(args.start_trigger, 'none')
    self.assertEqual(args.trigger_every, 0)
    self.assertEqual(args.trigger_timeout_ms, 120000)
    cmd = endurance._build_runner_command(
        runner_path='/bin/run_player_benchmarks',
        args=args,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb',
    )
    joined = ' '.join(cmd)
    for flag in (
        '--endurance_start_trigger=',
        '--endurance_trigger_every=',
        '--endurance_trigger_timeout_ms=',
    ):
      self.assertNotIn(flag, joined)

  def test_start_trigger_plumbing_and_timeout_scaling(self):
    args_surface = endurance._parse_args([
        '-d',
        'SER',
        '--bundle-dir',
        '/tmp/b',
        '--iterations',
        '5',
        '--start-trigger',
        'surface',
    ])
    cmd_surface = endurance._build_runner_command(
        runner_path='/bin/run_player_benchmarks',
        args=args_surface,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb',
    )
    self.assertIn('--endurance_start_trigger=surface', cmd_surface)
    self.assertNotIn('--endurance_trigger_every=0', cmd_surface)
    self.assertNotIn('--endurance_trigger_timeout_ms=120000', cmd_surface)

    args_file = endurance._parse_args([
        '-d',
        'SER',
        '--bundle-dir',
        '/tmp/b',
        '--iterations',
        '10',
        '--start-trigger',
        'file:/sdcard/Download/go.flag',
        '--trigger-every',
        '1',
        '--trigger-timeout-ms',
        '240000',
    ])
    cmd_file = endurance._build_runner_command(
        runner_path='/bin/run_player_benchmarks',
        args=args_file,
        shard_timeout_sec=1800,
        remote_csv_path='/sdcard/Download/r.csv',
        adb_path='adb',
    )
    self.assertIn('--endurance_start_trigger=file:/sdcard/Download/go.flag',
                  cmd_file)
    self.assertIn('--endurance_trigger_every=1', cmd_file)
    self.assertIn('--endurance_trigger_timeout_ms=240000', cmd_file)
    # 10 triggers * (240 + 5) = 2450 s + 50 s + 300 s = 2800 s > 1800 s floor.
    self.assertEqual(endurance._compute_runner_timeout(args_file), 2800)

    # trigger_every=3 across 10 iterations -> 4 triggers (0, 3, 6, 9).
    args_every3 = endurance._parse_args([
        '-d',
        'SER',
        '--bundle-dir',
        '/tmp/b',
        '--iterations',
        '10',
        '--start-trigger',
        'surface',
        '--trigger-every',
        '3',
        '--trigger-timeout-ms',
        '600000',
    ])
    # 4 * 605 + 50 + 300 = 2770 s.
    self.assertEqual(endurance._compute_runner_timeout(args_every3), 2770)

  def test_start_trigger_cli_rejects_invalid_values(self):
    bad_argvs = (
        ['--start-trigger', 'bogus'],
        ['--start-trigger', 'file:'],
        ['--start-trigger', 'file:relative.flag'],
        ['--start-trigger', 'file:/tmp/has space'],
        ['--trigger-every', '1'],
        ['--trigger-every', '-1', '--start-trigger', 'surface'],
        ['--trigger-timeout-ms', '60000'],
        ['--start-trigger', 'surface', '--trigger-timeout-ms', '0'],
        ['--start-trigger', 'surface', '--trigger-timeout-ms', '3600001'],
    )
    for extra in bad_argvs:
      with self.subTest(extra=extra):
        with mock.patch('sys.stderr'):
          with self.assertRaises(SystemExit):
            endurance._parse_args(
                ['-d', 'SER', '--bundle-dir', '/tmp/b', *extra])

  def test_matrix_start_trigger_validation_and_command(self):
    valid = matrix.validate_matrix([
        {
            'name': 'trig_off',
            'iterations': 5,
            'start_trigger': 'none',
            'trigger_every': 0,
            'trigger_timeout_ms': 120000,
        },
        {
            'name': 'trig_surface',
            'iterations': 5,
            'start_trigger': 'surface',
            'trigger_every': 1,
            'trigger_timeout_ms': 90000,
        },
        {
            'name': 'trig_file',
            'iterations': 1,
            'start_trigger': 'file:/sdcard/Download/go.flag',
        },
    ])
    m_args = matrix._parse_args(
        ['--matrix', 'm.json', '-d', 'SER', '--out-dir', '/tmp/o'])
    cmd_off = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=valid[0],
        bundle_dir='/tmp/o/trig_off',
    )
    self.assertNotIn('--start-trigger', cmd_off)
    self.assertNotIn('--trigger-every', cmd_off)
    self.assertNotIn('--trigger-timeout-ms', cmd_off)

    cmd_surf = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=valid[1],
        bundle_dir='/tmp/o/trig_surface',
    )
    self.assertIn('--start-trigger', cmd_surf)
    self.assertEqual(cmd_surf[cmd_surf.index('--start-trigger') + 1], 'surface')
    self.assertEqual(cmd_surf[cmd_surf.index('--trigger-every') + 1], '1')
    self.assertEqual(cmd_surf[cmd_surf.index('--trigger-timeout-ms') + 1],
                     '90000')

    cmd_file = matrix.build_cell_command(
        endurance_script='run_android_endurance.py',
        args=m_args,
        cell=valid[2],
        bundle_dir='/tmp/o/trig_file',
    )
    self.assertEqual(cmd_file[cmd_file.index('--start-trigger') + 1],
                     'file:/sdcard/Download/go.flag')
    self.assertNotIn('--trigger-every', cmd_file)
    self.assertNotIn('--trigger-timeout-ms', cmd_file)

    bad_cells = (
        {
            'name': 'b1',
            'start_trigger': 'unknown'
        },
        {
            'name': 'b2',
            'start_trigger': 'file:rel.flag'
        },
        {
            'name': 'b3',
            'start_trigger': 'file:/tmp/bad path'
        },
        {
            'name': 'b4',
            'trigger_every': 1
        },
        {
            'name': 'b5',
            'trigger_timeout_ms': 60000
        },
        {
            'name': 'b6',
            'start_trigger': 'surface',
            'trigger_timeout_ms': 0
        },
        {
            'name': 'b7',
            'start_trigger': 'surface',
            'trigger_every': -1
        },
    )
    for cell in bad_cells:
      with self.subTest(cell=cell):
        with self.assertRaises(ValueError):
          matrix.validate_matrix([cell])

  def test_surface_lost_is_expected_status_and_not_field_error(self):
    with tempfile.TemporaryDirectory() as tmp:
      csv_path = os.path.join(tmp, 'results.csv')
      with open(csv_path, 'w', encoding='utf-8') as f:
        f.write('iteration,status,error_code,error_message,trigger_wait_ms,'
                'trigger_to_create_ms,trigger_to_initialized_ms,'
                'trigger_to_presenting_ms\n')
        f.write('0,ok,,,2500.000,12.500,85.000,145.000\n')
        f.write('1,surface_lost,1,"Video surface is not available now",,,,\n')
        f.write('2,trigger_timeout,,"start trigger timed out",120000.000,,,\n')
      summary = endurance._summarize_csv(csv_path)
      self.assertEqual(summary['row_count'], 3)
      self.assertEqual(summary['ok_count'], 1)
      self.assertEqual(summary['expected_stress_count'], 1)
      self.assertEqual(summary['failed_count'], 1)
      self.assertEqual(summary['status_counts'], {
          'ok': 1,
          'surface_lost': 1,
          'trigger_timeout': 1,
      })
      monitor = endurance.CsvMonitor(
          adb=mock.MagicMock(),
          remote_csv_path='/sdcard/Download/r.csv',
          dumpsys_dir=tmp,
          snapshot_every=0,
          anomaly_ms=1500.0,
          iterations=3)
      self.assertIsNone(monitor._detect_anomaly({'status': 'surface_lost'}))
      self.assertEqual(
          monitor._detect_anomaly({'status': 'trigger_timeout'}),
          'trigger_timeout')

      # Background surface-loss reinit line must not false-positive
      # reinit_failed in field_error_count, while real reinit errors still do.
      log_path = os.path.join(tmp, 'logcat.txt')
      with open(log_path, 'w', encoding='utf-8') as f:
        f.write(
            '11-18 02:10:00.100  1000  1000 I ActivityManager: Start proc '
            '4242:org.chromium.native_test:test_process/u0a99\n'
            '11-18 02:10:01.100  4242  4250 E starboard: Failed to '
            'reinitialize codec with error: Video surface does not exist.\n')
      bg_counts = endurance.count_field_signature_errors(log_path)
      self.assertEqual(bg_counts['field_error_count'], 0)

      with open(log_path, 'a', encoding='utf-8') as f:
        f.write('11-18 02:10:02.100  4242  4250 E starboard: Failed to '
                'reinitialize codec with error: MediaCodec configure failed\n')
      real_counts = endurance.count_field_signature_errors(log_path)
      self.assertEqual(real_counts['field_error_count'], 1)
      self.assertEqual(real_counts['by_signature']['reinit_failed'], 1)

  def test_startup_phases_extracts_trigger_to_create_and_video_codec(self):
    phases = endurance.endurance_startup_phases
    lines = [
        '11-18 02:15:00.000  4242  4250 I starboard: Endurance trigger armed '
        '(iter=0, mode=surface, surface_available=1, rss_kb=42000)\n',
        '11-18 02:15:10.000  4242  4250 I starboard: Endurance trigger fired '
        '(iter=0, mode=surface, wait_ms=10000.000)\n',
        '11-18 02:15:10.015  4242  4250 I starboard: SbPlayerCreate() called '
        'with audio mime ""\n',
        '11-18 02:15:10.025  4242  4260 I starboard: Creating '
        '"OMX.mtk.video.decoder.av1" decoder.\n',
        '11-18 02:15:10.095  4242  4260 I starboard: CreateVideoMediaCodec: '
        'ok\n',
        '11-18 02:15:10.200  4242  4250 I starboard: Endurance iteration 0 '
        '(av1.dmp): ok\n',
    ]
    players = phases.extract_players(lines)
    self.assertEqual(len(players), 1)
    p0 = players[0]
    self.assertEqual(p0['iteration'], 0)
    self.assertEqual(p0['trigger_to_create_ms'], 15)
    self.assertEqual(p0['video_codec_start_ms'], 10)
    self.assertEqual(p0['video_codec_end_ms'], 80)
    self.assertEqual(p0['trigger_to_video_codec_start_ms'], 25)
    self.assertEqual(p0['trigger_to_video_codec_end_ms'], 95)

    summary = phases.summarize_players(players)
    self.assertEqual(summary['trigger']['players'], 1)
    self.assertEqual(summary['trigger']['trigger_to_create_ms_median'], 15.0)
    self.assertEqual(
        summary['trigger']['trigger_to_video_codec_start_ms_median'], 25.0)
    self.assertEqual(summary['trigger']['trigger_to_video_codec_end_ms_median'],
                     95.0)


class MediaMetricsPackageUidTest(unittest.TestCase):
  """Verifies dumpsys package UID parsing and adaptive media.metrics cadence."""

  def test_parse_dumpsys_package_uid(self):
    self.assertEqual(
        endurance.parse_dumpsys_package_info(
            'userId=10115 versionCode=1\nlastUpdateTime=2026-11-18 01:00:00\n')
        ['uid'], 10115)
    self.assertEqual(
        endurance.parse_dumpsys_package_info(
            'appId=10222 versionCode=2\nlastUpdateTime=2026-11-18 01:00:00\n')
        ['uid'], 10222)

  def test_f7_adaptive_media_metrics_snapshot_cadence(self):
    """F7: CsvMonitor snapshots at 25 then adapts down from Accepted delta."""
    with tempfile.TemporaryDirectory() as tmp:
      accepted_counter = [1000]

      def _fake_dump_to_file(dest_path, commands, timeout=15.0):
        del commands, timeout
        # Simulate 50 records/iter: 25 iters -> +1250 accepted, next step 20.
        accepted_counter[0] += 1250
        with open(dest_path, 'wb') as f:
          f.write(f'Metrics Summary:\nAccepted: {accepted_counter[0]}\n'.encode(
              'utf-8'))

      fake_adb = mock.MagicMock()
      fake_adb.dump_to_file.side_effect = _fake_dump_to_file
      monitor = endurance.CsvMonitor(
          adb=fake_adb,
          remote_csv_path='/sdcard/Download/r.csv',
          dumpsys_dir=tmp,
          snapshot_every=0,
          anomaly_ms=0.0,
          iterations=60,
          initial_media_metrics_accepted=1000,
      )
      for i in range(55):
        # pylint: disable=protected-access
        monitor._handle_row({'iteration': str(i), 'status': 'ok'})
      # First snapshot at completed_count=25 (50 rec/iter -> step=20),
      # second snapshot at 45 (62.5 rec/iter -> step=16 -> next at 61).
      self.assertEqual(monitor.media_metrics_snapshot_iterations, [25, 45])
      self.assertTrue(
          os.path.isfile(os.path.join(tmp, 'iter_00025_media_metrics.txt')))
      self.assertTrue(
          os.path.isfile(os.path.join(tmp, 'iter_00045_media_metrics.txt')))


if __name__ == '__main__':
  unittest.main()
