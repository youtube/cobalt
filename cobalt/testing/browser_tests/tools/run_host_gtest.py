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
"""Host-side runner and XML result converter for Android GTest suites."""

from __future__ import annotations

import argparse
from collections.abc import Sequence
import contextlib
import fcntl
import hashlib
import json
import logging
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

_BROWSER_SUITES = frozenset(
    {'cobalt_browsertests', 'cobalt_browsertests_loader'})
_ILLEGAL_XML_RE = re.compile(r'[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]')
_XML_SUITE_RE = re.compile(
    r'^(?!(?:out|results?|test_detail)\.xml$)'
    r'(.+?)(?:_shard_?\d+)?(?:_(?:testoutput|results?))?(?:_shard_?\d+)?\.xml$')
_MAX_CACHED_DEPOT_TOOLS = 3
_DT_KEY_FILES = ('cipd_manifest.versions', 'cipd_manifest.txt',
                 'python3_bin_reldir.txt', 'vpython3')
_DEFAULT_SRC_DIR = str(Path(__file__).resolve().parents[4])


class RunnerError(Exception):
  """Raised when test setup or execution cannot proceed."""


def infer_suite(explicit_suite: str | None, apk_path: str | None,
                result_xml: str | None,
                passthrough_args: Sequence[str]) -> str | None:
  """Infers the GTest suite name from CLI flags or passthrough arguments."""
  if explicit_suite:
    return explicit_suite
  base = os.path.basename(apk_path or '')
  if base and base not in ('build.apk', 'test.apk'):
    for sfx in ('-debug_incremental.apk', '-debug.apk', '.apk'):
      if base.endswith(sfx) and len(base) > len(sfx):
        return base[:-len(sfx)]
  match = _XML_SUITE_RE.match(os.path.basename(result_xml or ''))
  if match:
    return match.group(1)
  return next((a for a in passthrough_args if a in _BROWSER_SUITES), None)


def _strip_wrapper_args(raw_args: Sequence[str],
                        suite: str | None) -> list[str]:
  out, it = [], iter(raw_args)
  for arg in it:
    if arg in _BROWSER_SUITES or (suite and arg == suite):
      continue
    if arg in ('--gtest_output', '--gtest-output'):
      nxt = next(it, None)
      if nxt is not None and nxt.startswith('-'):
        out.append(nxt)
    elif not arg.startswith(('--gtest_output=', '--gtest-output=')):
      out.append(arg)
  return out


def stage_shared_depot_tools(local_dt: str) -> str:
  """Stages depot_tools in a shared host cache for warm vpython3 reuse."""
  src = Path(local_dt)
  if not any((src / f).is_file() for f in _DT_KEY_FILES[:2]):
    return local_dt
  h = hashlib.sha256()
  for rel in _DT_KEY_FILES:
    with contextlib.suppress(OSError):
      h.update(rel.encode() + b'\0' + (src / rel).read_bytes() + b'\0')
  entry = f'depot_tools_{h.hexdigest()[:16]}'
  tmp = Path(tempfile.gettempdir(), f'cobalt_depot_tools.{os.getuid()}')
  home = os.path.expanduser('~')
  dft = (
      Path(home, '.cache', tmp.name)
      if home not in ('', '/') and not home.startswith('~') else tmp)
  root = Path(os.environ.get('COBALT_DEPOT_TOOLS_CACHE_DIR') or dft)
  shared = root / entry
  try:
    for cand in (root, tmp):
      try:
        cand.mkdir(parents=True, exist_ok=True)
        root = Path(os.path.abspath(str(cand)))
        break
      except OSError:
        if cand == tmp:
          raise
    shared = root / entry
    if not (shared / 'vpython3').is_file():
      with open(root / '.lock', 'ab') as lock:
        fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
        if not (shared / 'vpython3').is_file():
          shutil.rmtree(shared, ignore_errors=True)
          with tempfile.TemporaryDirectory(prefix='.staging_', dir=root) as st:
            shutil.copytree(src, Path(st, 'dt'), symlinks=True)
            os.replace(Path(st, 'dt'), shared)
        os.utime(shared, None)
        dirs = sorted(
            root.glob('depot_tools_*'),
            key=lambda p: p.stat().st_mtime,
            reverse=True)
        for stale in dirs[_MAX_CACHED_DEPOT_TOOLS:]:
          if stale.name != entry:
            shutil.rmtree(stale, ignore_errors=True)
        return str(shared)
    with contextlib.suppress(OSError):
      os.utime(shared, None)
    return str(shared)
  except OSError as exc:
    logging.warning('Falling back to local depot_tools (%s)', exc)
    return str(shared) if (shared / 'vpython3').is_file() else local_dt


def _set_counts(el: ET.Element, tests: int, fail: int, skip: int,
                sec: float) -> None:
  for k, v in (('tests', str(tests)), ('failures', str(fail)), ('errors', '0'),
               ('skipped', str(skip)), ('time', f'{sec:.3f}')):
    el.set(k, v)


def convert_launcher_summary_to_xml(summary_json: str,
                                    output_file: str,
                                    *,
                                    exit_code: int = 0) -> bool:
  """Converts a Chromium test launcher summary JSON file into GTest XML."""
  data = json.loads(Path(summary_json).read_text(encoding='utf-8'))
  latest = {
      n: r[-1] for it in (data.get('per_iteration_data') or [])
      for n, r in it.items()
      if r
  }
  for name in data.get('all_tests') or []:
    latest.setdefault(name, {'status': 'NOTRUN', 'elapsed_time_ms': 0})
  latest.pop('', None)
  grouped: dict[str, list[tuple[str, dict[str, object]]]] = {}
  for full, run in latest.items():
    suite, _, case = full.partition('.')
    grouped.setdefault(suite, []).append((case or full, run))

  root = ET.Element('testsuites')
  tot_t = tot_f = tot_s = 0
  tot_sec = 0.0
  for suite, cases in grouped.items():
    s_el = ET.SubElement(root, 'testsuite', name=suite)
    sf = ss = 0
    s_sec = 0.0
    for case, run in cases:
      sec = round(float(run.get('elapsed_time_ms') or 0) / 1000.0, 3)
      s_sec += sec
      tc = ET.SubElement(
          s_el,
          'testcase',
          classname=suite,
          name=case,
          status='run',
          time=f'{sec:.3f}')
      st = str(run.get('status') or 'UNKNOWN')
      if st == 'SKIPPED':
        ss += 1
        ET.SubElement(tc, 'skipped', message='SKIPPED')
      elif st != 'SUCCESS':
        sf += 1
        fl = ET.SubElement(tc, 'failure', message=st, type='')
        fl.text = _ILLEGAL_XML_RE.sub('', str(run.get('output_snippet') or
                                              '')) or None
    _set_counts(s_el, len(cases), sf, ss, s_sec)
    tot_t, tot_f, tot_s = tot_t + len(cases), tot_f + sf, tot_s + ss
    tot_sec += s_sec

  tags = data.get('global_tags') or ()
  bad_exit = exit_code != 0 and (not tot_t or not tot_f)
  if bad_exit or (not tot_t and 'UNRELIABLE_RESULTS' in tags):
    logging.error('Skipping XML %s: exit=%d tests=%d failures=%d', output_file,
                  exit_code, tot_t, tot_f)
    return False
  _set_counts(root, tot_t, tot_f, tot_s, tot_sec)
  Path(output_file).parent.mkdir(parents=True, exist_ok=True)
  ET.ElementTree(root).write(
      output_file, encoding='utf-8', xml_declaration=True)
  return True


def run_host_gtest(raw_args: Sequence[str]) -> int:
  """Executes the Android host test runner and generates GTest XML output."""
  parser = argparse.ArgumentParser(add_help=False, allow_abbrev=False)
  parser.add_argument('--src-dir', default=_DEFAULT_SRC_DIR)
  parser.add_argument('--output-dir', default='.')
  for flag in ('--apk', '--suite', '--result-xml', '--device-serial'):
    parser.add_argument(flag)

  sep = raw_args.index('--') if '--' in raw_args else len(raw_args)
  pre_sep, post_sep = list(raw_args[:sep]), list(raw_args[sep:])
  if '-h' in pre_sep or '--help' in pre_sep:
    parser.add_argument('-h', '--help', action='store_true')
    parser.print_help()
    return 0

  args, raw_pass = parser.parse_known_args(pre_sep)
  src_dir = Path(os.path.abspath(args.src_dir))
  out_root = Path(os.path.abspath(args.output_dir))
  apk_path = os.path.abspath(args.apk) if args.apk else None
  suite = infer_suite(args.suite, apk_path, args.result_xml, raw_pass)
  pre_pass = _strip_wrapper_args(raw_pass, args.suite)
  summary_json = out_root / 'test_launcher_summary.json'

  exit_code, started = 1, False
  proc_ref: list[subprocess.Popen[str]] = []
  got_sigterm, prev_sigterm = False, None

  def _on_sigterm(*_: object) -> None:
    nonlocal got_sigterm
    if not got_sigterm:
      got_sigterm = True
      if proc_ref and proc_ref[0].poll() is None:
        with contextlib.suppress(OSError):
          proc_ref[0].terminate()

  if os.name == 'posix':
    with contextlib.suppress(ValueError):
      prev_sigterm = signal.signal(signal.SIGTERM, _on_sigterm)

  try:
    out_parent = src_dir / 'out'
    configs = sorted(p for p in out_parent.iterdir()
                     if p.is_dir()) if out_parent.is_dir() else []
    if not configs:
      raise RunnerError(f'No build subdirectory found in {out_parent}')
    if not suite:
      raise RunnerError('Unable to infer GTest suite; pass --suite or --apk.')
    if apk_path and not os.path.isfile(apk_path):
      raise RunnerError(f'APK not found: {apk_path}')

    out_dir = str(configs[0])
    runner = src_dir / 'build/android/test_runner.py'
    if not runner.is_file():
      raise RunnerError(f'Test runner script not found at {runner}')

    env = os.environ.copy()
    dt = src_dir.parent / 'depot_tools'
    if dt.is_dir():
      env['PATH'] = stage_shared_depot_tools(str(dt)) + os.pathsep + env.get(
          'PATH', '')
    ld = [out_dir, os.path.join(out_dir, 'starboard')]
    if env.get('LD_LIBRARY_PATH'):
      ld.append(env['LD_LIBRARY_PATH'])
    env.update(
        DEPOT_TOOLS_UPDATE='0',
        CHROME_SRC=str(src_dir),
        LD_LIBRARY_PATH=os.pathsep.join(ld))
    vpython = shutil.which('vpython3', path=env.get('PATH'))
    if not vpython:
      raise RunnerError('vpython3 not found in bundled depot_tools or PATH.')

    cmd = [
        vpython,
        str(runner), 'gtest', '--output-directory', out_dir, '--suite', suite,
        '--use-existing-test-data'
    ]
    if apk_path:
      cmd += ['--test-apk', apk_path]
    if '--disable-test-server' not in pre_pass:
      cmd.append('--disable-test-server')
    has_to = any(
        a in ('-t', '--shard-timeout') or a.startswith(('-t=',
                                                        '--shard-timeout='))
        for a in pre_pass)
    if suite not in _BROWSER_SUITES and not has_to:
      cmd.append('--shard-timeout=600')
    cmd += pre_pass + [f'--json-results-file={summary_json}']
    if args.device_serial:
      cmd += ['-d', args.device_serial]
    cmd += post_sep

    out_root.mkdir(parents=True, exist_ok=True)
    summary_json.unlink(missing_ok=True)
    if got_sigterm:
      return 128 + signal.SIGTERM

    logging.info('Running command: %s', cmd)
    started = True
    with open(
        out_root / 'test_results.txt', 'a',
        encoding='utf-8') as log_f, subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding='utf-8',
            errors='replace',
            env=env) as proc:
      proc_ref.append(proc)
      try:
        for line in proc.stdout or ():
          for dst in (sys.stdout, log_f):
            dst.write(line)
            dst.flush()
        exit_code = proc.wait()
      except BaseException:
        if proc.poll() is None:
          with contextlib.suppress(OSError):
            proc.terminate()
        raise
      finally:
        proc_ref.clear()
  except RunnerError as exc:
    logging.error('Runner failed: %s', exc)
    exit_code = 1
  finally:
    final_code = 128 + signal.SIGTERM if got_sigterm else exit_code
    try:
      if started and args.result_xml and summary_json.is_file():
        xml_out = os.path.join(str(out_root), args.result_xml)
        try:
          convert_launcher_summary_to_xml(
              str(summary_json), xml_out, exit_code=final_code)
        except (OSError, ValueError, ET.ParseError) as exc:
          logging.error('Failed to convert %s to XML: %s', summary_json, exc)
    finally:
      if prev_sigterm is not None:
        signal.signal(signal.SIGTERM, prev_sigterm)
  return final_code


def main() -> int:
  logging.basicConfig(
      level=logging.INFO,
      format='[%(asctime)s] %(levelname)s: %(message)s',
      datefmt='%Y-%m-%d %H:%M:%S')
  return run_host_gtest(sys.argv[1:])


if __name__ == '__main__':
  sys.exit(main())
