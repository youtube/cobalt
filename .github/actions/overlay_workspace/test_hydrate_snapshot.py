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
"""Offline unit tests for hydrate_snapshot."""

import contextlib
import hashlib
import io
import os
from pathlib import Path
import runpy
import shutil
import signal
import subprocess
import tarfile
import tempfile
import time
import unittest
from unittest import mock

from hydrate_snapshot import _stream_verify, hydrate, main

EXPECTED = 'a' * 40
OLD = 'b' * 40
PLATFORM = 'linux-x64'
SCRIPT = Path(__file__).resolve().with_name('hydrate_snapshot.py')


class HydrateSnapshotTest(unittest.TestCase):

  def setUp(self):
    self.cache_root = Path(tempfile.mkdtemp(prefix='ovw_cache_'))
    self.workspace = Path(tempfile.mkdtemp(prefix='ovw_ws_'))
    self.addCleanup(self._cleanup_dir, self.cache_root)
    self.addCleanup(self._cleanup_dir, self.workspace)
    (self.workspace / 'DEPS').write_text('deps-v1\n', encoding='utf-8')
    self.lower = self.cache_root / 'golden-workspace' / PLATFORM
    self.env = {
        'PLATFORM': PLATFORM,
        'CACHE_VERSION': '2',
        'MAX_HISTORY_COMMITS': '200',
        'GITHUB_WORKSPACE': str(self.workspace),
    }
    prev = signal.getsignal(signal.SIGTERM)
    self.addCleanup(signal.signal, signal.SIGTERM, prev)

  def _cleanup_dir(self, path):
    if path.exists():
      for root, _, _ in os.walk(path):
        os.chmod(root, 0o700)
      shutil.rmtree(path, ignore_errors=True)

  def _make_snapshot(self, digest=OLD, version='2', deps='deps-v1\n'):
    (self.lower / 'src').mkdir(parents=True, exist_ok=True)
    if version is not None:
      (self.lower / '.cache_version').write_text(
          f'{version}\n', encoding='utf-8')
    if digest is not None:
      (self.lower / '.digest').write_text(f'{digest}\n', encoding='utf-8')
    (self.lower / 'src' / 'DEPS').write_text(deps, encoding='utf-8')

  def _fake_runner(self, history='', has_ref=True, project='my-proj'):
    calls = []

    def fake(args, check=False, **_kwargs):
      calls.append((args, check))
      if 'rev-parse' in args:
        return subprocess.CompletedProcess(args, 0 if has_ref else 1, stdout='')
      if 'log' in args:
        return subprocess.CompletedProcess(args, 0, stdout=history)
      if args[:2] == ['gcloud', 'config']:
        return subprocess.CompletedProcess(args, 0, stdout=f'{project}\n')
      return subprocess.CompletedProcess(args, 0, stdout='')

    return fake, calls

  def _run_hydrate(self, runner, streamer=None, platform=PLATFORM):
    stdout = io.StringIO()
    patch_stream = (
        mock.patch('hydrate_snapshot._stream_verify', side_effect=streamer)
        if streamer else contextlib.nullcontext())
    with (
        mock.patch('subprocess.run', side_effect=runner),
        patch_stream,
        contextlib.redirect_stdout(stdout),
    ):
      hydrate(platform, '2', '200', str(self.workspace), str(self.cache_root))
    return stdout.getvalue()

  def _leftover_staging(self):
    return [p.name for p in self.cache_root.glob('staging.*')]

  def test_skips_when_cache_root_not_writable(self):
    fake, calls = self._fake_runner()
    with mock.patch('os.access', return_value=False) as mock_access:
      self._run_hydrate(fake)
    mock_access.assert_called_once_with(str(self.cache_root), os.W_OK)
    self.assertEqual(calls, [
        (['git', 'config', '--global', 'core.checkStat', 'minimal'], True),
        (['git', 'config', '--global', 'core.trustctime', 'false'], True),
    ])

  def test_platform_validation(self):
    fake, calls = self._fake_runner()
    self._run_hydrate(fake, platform='')
    self.assertEqual(calls, [])
    for bad in ('a/b', '.', '..'):
      with self.subTest(platform=bad), self.assertRaises(ValueError):
        self._run_hydrate(fake, platform=bad)
    self.assertEqual(calls, [])

  def test_no_ref_exits_cleanly(self):
    fake, calls = self._fake_runner(has_ref=False)
    out = self._run_hydrate(fake)
    self.assertIn(f'No golden workspace snapshot ref found for {PLATFORM}.',
                  out)
    self.assertEqual(len(calls), 5)
    self.assertFalse(any('log' in args for args, _ in calls))

  def test_keeps_valid_snapshot(self):
    self._make_snapshot(digest=f' {OLD[:10]}\t{OLD[10:]}\r\n', deps='deps-v1\n')
    fake, calls = self._fake_runner(history=f'{EXPECTED}\n{OLD}\n')
    self.assertIn(f'valid ({OLD[:12]})', self._run_hydrate(fake))
    self.assertEqual(len(calls), 6)
    self.assertTrue(calls[5][1])

    self._make_snapshot(digest=EXPECTED, deps='old-deps\n')
    fake, calls = self._fake_runner(history=f'{EXPECTED}\n')
    self.assertIn(f'valid ({EXPECTED[:12]})', self._run_hydrate(fake))
    self.assertEqual(len(calls), 6)

  def test_escapes_safe_directory_regex(self):
    ws = r'/ws .^$*+?{}[]|()\a'
    fake, calls = self._fake_runner(has_ref=False)
    with mock.patch('subprocess.run', side_effect=fake), \
        contextlib.redirect_stdout(io.StringIO()):
      hydrate(PLATFORM, '2', '200', ws, str(self.cache_root))
    self.assertEqual(calls[2], ([
        'git', 'config', '--global', '--replace-all', 'safe.directory', ws,
        r'^/ws \.\^\$\*\+\?\{\}\[\]\|\(\)\\a$'
    ], True))

  def test_replaces_valid_snapshot_on_deps_diff(self):
    self._make_snapshot(digest=OLD, deps='old-v1!\n')
    os.utime(self.lower / 'src' / 'DEPS', (1000, 1000))
    os.utime(self.workspace / 'DEPS', (1000, 1000))
    fake, _ = self._fake_runner(history=f'{EXPECTED}\n{OLD}\n')
    out = self._run_hydrate(fake, streamer=lambda *_: 'bad' * 13)
    self.assertIn('checksum verification failed!', out)
    self.assertEqual(
        (self.lower / '.digest').read_text(encoding='utf-8').strip(), OLD)

    (self.workspace / 'DEPS').unlink()
    out = self._run_hydrate(fake, streamer=lambda *_: EXPECTED)
    self.assertIn('DEPS differs from the SSD snapshot', out)
    self.assertEqual(
        (self.lower / '.digest').read_text(encoding='utf-8').strip(), EXPECTED)
    self.assertEqual(self._leftover_staging(), [])

  def test_discards_outdated_or_incomplete_snapshot(self):
    cases = ('wrong_ver', 'no_ver', 'no_digest', 'dir_digest', 'lock_file',
             'lock_link', 'ro_dir')
    orig_rename = os.rename
    renames = []

    def spy(src, dst):
      renames.append((Path(src), Path(dst)))
      orig_rename(src, dst)

    for case in cases:
      with self.subTest(case=case):
        self._cleanup_dir(self.lower)
        self._make_snapshot(
            digest=None if case == 'no_digest' else OLD,
            version='1' if case == 'wrong_ver' else
            (None if case == 'no_ver' else '2'))
        if case == 'dir_digest':
          (self.lower / '.digest').unlink()
          (self.lower / '.digest').mkdir()
        elif case in ('lock_file', 'lock_link'):
          lock = self.lower / 'src' / '.git' / 'index.lock'
          lock.parent.mkdir(parents=True)
          if case == 'lock_link':
            os.symlink('/nonexistent/lock', lock)
          else:
            lock.write_text('', encoding='utf-8')
        elif case == 'ro_dir':
          ro = self.lower / 'ro'
          ro.mkdir()
          (ro / 'f').write_text('x', encoding='utf-8')
          os.chmod(ro, 0o555)
        renames.clear()
        fake, _ = self._fake_runner(has_ref=False)
        with mock.patch('os.rename', side_effect=spy):
          out = self._run_hydrate(fake)
        expected_msg = ('stale or unverified'
                        if case == 'ro_dir' else 'outdated or incomplete')
        self.assertIn(expected_msg, out)
        self.assertFalse(os.path.lexists(self.lower))
        self.assertEqual(len(renames), 1)
        self.assertEqual(renames[0][1].parent.parent, self.cache_root)
        self.assertTrue(renames[0][1].parent.name.startswith('staging.'))
        self.assertEqual(renames[0][1].name, 'old')

  def test_discards_empty_or_unverified_digest(self):
    for digest in ('', ' \t\r\n', f'{OLD}\u00a0', 'c' * 40, None):
      with self.subTest(digest=digest):
        self._cleanup_dir(self.lower)
        self._make_snapshot(digest=OLD if digest is None else digest)
        fake, _ = self._fake_runner(history=f'{EXPECTED}\n{OLD}\n')
        read_patch = (
            mock.patch('hydrate_snapshot._read', side_effect=['2', None])
            if digest is None else contextlib.nullcontext())
        with read_patch:
          out = self._run_hydrate(fake, streamer=lambda *_: '')
        self.assertIn('stale or unverified', out)
        self.assertIn('download or extraction failed!', out)
        self.assertFalse(os.path.lexists(self.lower))

  def test_cold_hydration_happy_path_and_dangling_lower(self):
    self.lower.parent.mkdir(parents=True, exist_ok=True)
    os.symlink('/nonexistent/lower', self.lower)
    fake, calls = self._fake_runner(history=f'{EXPECTED}\n')
    seen = []

    def streamer(fetch_cmd, extract_cmd):
      dest = Path(extract_cmd[-1])
      seen.append((fetch_cmd, extract_cmd, os.stat(dest).st_mode & 0o777, dest))
      return EXPECTED

    self.assertIn(f'Extracted and verified golden workspace for {PLATFORM}',
                  self._run_hydrate(fake, streamer=streamer))
    fetch_cmd, extract_cmd, mode, staging = seen[0]
    url = (f'gs://my-proj-test-artifacts/golden-workspace/{PLATFORM}/'
           f'{EXPECTED}.tar.zst')
    self.assertEqual(
        (staging.parent, staging.name.startswith('staging.'), mode, fetch_cmd,
         extract_cmd),
        (self.cache_root, True, 0o755, ['gcloud', 'storage', 'cat', url], [
            'tar', '--no-same-owner', '--use-compress-program=zstd -d -T0',
            '-xf', '-', '-C',
            str(staging)
        ]))
    ws = str(self.workspace)
    ref = f'refs/remotes/origin/golden-workspace/{PLATFORM}'
    self.assertEqual(calls, [
        (['git', 'config', '--global', 'core.checkStat', 'minimal'], True),
        (['git', 'config', '--global', 'core.trustctime', 'false'], True),
        ([
            'git', 'config', '--global', '--replace-all', 'safe.directory', ws,
            f'^{ws}$'
        ], True),
        ([
            'git', '-C', ws, '-c', 'fetch.writeCommitGraph=false', '-c',
            'gc.auto=0', 'fetch', '-q', '--depth=200', '--no-tags',
            '--no-recurse-submodules', 'origin',
            f'+refs/golden-workspace/{PLATFORM}:{ref}'
        ], False),
        (['git', '-C', ws, 'rev-parse', '--verify', '-q', ref], False),
        (['git', '-C', ws, 'log', '-n', '200', '--format=%s', ref], True),
        (['gcloud', 'config', 'get-value', 'project'], True),
        ([
            'git', '-C',
            str(staging / 'src'), 'update-index', '--index-version', '4',
            '--refresh', '-q'
        ], False),
        (['cp', '-rn', f'{staging}/vpython/.', f'{self.cache_root}/vpython/'
         ], False),
    ])
    self.assertTrue((self.cache_root / 'vpython').is_dir())
    self.assertEqual(((self.lower / '.digest').read_text('utf-8'),
                      (self.lower / '.cache_version').read_text('utf-8'),
                      self._leftover_staging()), (f'{EXPECTED}\n', '2\n', []))
    self._cleanup_dir(self.lower)
    self._run_hydrate(fake, streamer=streamer)
    self.assertTrue((self.lower / '.digest').is_file())

  def test_chmod_failure_cleans_staging(self):
    fake, _ = self._fake_runner(history=f'{EXPECTED}\n')
    with (
        mock.patch('os.chmod', side_effect=OSError('denied')),
        self.assertRaises(OSError),
    ):
      self._run_hydrate(fake)
    self.assertEqual(self._leftover_staging(), [])

  def test_stream_verify_happy_and_failures(self):
    tar_path = self.cache_root / 'sample.tar'
    out_dir = self.cache_root / 'extracted'
    out_dir.mkdir()
    payload = b'hello golden workspace\n'
    with tarfile.open(tar_path, 'w') as archive:
      info = tarfile.TarInfo(name='hello.txt')
      info.size = len(payload)
      archive.addfile(info, io.BytesIO(payload))
    sha = hashlib.sha256(tar_path.read_bytes()).hexdigest()
    self.assertEqual(
        _stream_verify(
            ['cat', str(tar_path)],
            ['tar', '-xf', '-', '-C', str(out_dir)]), sha)
    self.assertEqual((out_dir / 'hello.txt').read_bytes(), payload)

    cases = [
        ('fetch_fail', ['false'], ['sh', '-c', 'cat >/dev/null']),
        ('extract_fail', ['printf',
                          'payload'], ['sh', '-c', 'cat >/dev/null; exit 1']),
        ('broken_pipe_sigign', [
            'sh', '-c',
            'trap "" PIPE; dd if=/dev/zero bs=65536 count=64 2>/dev/null; '
            'sleep 5; exit 0'
        ], ['true']),
    ]
    for name, fetch_cmd, extract_cmd in cases:
      with self.subTest(case=name):
        start = time.monotonic()
        self.assertEqual(_stream_verify(fetch_cmd, extract_cmd), '')
        self.assertLess(time.monotonic() - start, 2.0)

  def test_stream_verify_sigterm_terminates_src_and_dst(self):

    def raise_term(*_):
      raise SystemExit(143)

    signal.signal(signal.SIGALRM, raise_term)
    self.addCleanup(signal.setitimer, signal.ITIMER_REAL, 0)
    self.addCleanup(signal.signal, signal.SIGALRM, signal.SIG_DFL)
    signal.setitimer(signal.ITIMER_REAL, 0.1)
    start = time.monotonic()
    with self.assertRaises(SystemExit) as ctx:
      _stream_verify(['sh', '-c', 'while true; do sleep 1; done'],
                     ['sleep', '10'])
    self.assertEqual(ctx.exception.code, 143)
    self.assertLess(time.monotonic() - start, 2.0)

  def test_main_and_run_as_script(self):
    with (
        mock.patch.dict(os.environ, {}, clear=True),
        self.assertRaises(KeyError),
    ):
      main()
    with (
        mock.patch.dict(os.environ, self.env, clear=True),
        mock.patch('hydrate_snapshot.hydrate') as mock_hydrate,
    ):
      main()
    mock_hydrate.assert_called_once_with(PLATFORM, '2', '200',
                                         str(self.workspace))
    with self.assertRaises(SystemExit) as ctx:
      signal.getsignal(signal.SIGTERM)(signal.SIGTERM, None)
    self.assertEqual(ctx.exception.code, 143)
    with (
        mock.patch.dict(os.environ, self.env, clear=True),
        mock.patch('os.access', return_value=False),
        mock.patch('subprocess.run'),
    ):
      runpy.run_path(str(SCRIPT), run_name='__main__')


if __name__ == '__main__':
  unittest.main()
