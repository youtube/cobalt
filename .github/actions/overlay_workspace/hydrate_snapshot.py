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
"""Hydrates a verified golden workspace snapshot from GCS onto runner SSD."""

import contextlib
import filecmp
import hashlib
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile


def _run(args, check=False):
  """Runs args with captured stdout and inherited stderr."""
  return subprocess.run(
      args, check=check, stdout=subprocess.PIPE, text=True, errors='replace')


def _read(path):
  """Returns file contents without trailing newlines, or None on OSError."""
  try:
    return path.read_text(encoding='utf-8', errors='replace').rstrip('\n')
  except OSError:
    return None


def _rmtree(path):
  """Removes path recursively, fixing read-only dirs on PermissionError."""
  try:
    shutil.rmtree(path)
  except PermissionError:
    for root, _, _ in os.walk(path):
      os.chmod(root, 0o700)
    shutil.rmtree(path)


def _discard(path, cache_root):
  """Moves path aside under staging.* before removing it."""
  if not os.path.lexists(path):
    return
  # Move the snapshot aside before deleting it, so a job killed mid-delete
  # never leaves a half-deleted snapshot at path. Leftovers match staging.*
  # and are reclaimed by the cleanup step.
  trash = Path(tempfile.mkdtemp(prefix='staging.', dir=cache_root))
  os.rename(path, trash / 'old')
  _rmtree(trash)


def _stream_verify(fetch_cmd, extract_cmd):
  """Streams fetch_cmd stdout into extract_cmd stdin and returns its sha256."""
  sha256 = hashlib.sha256()
  broken = False
  with (
      subprocess.Popen(fetch_cmd, stdout=subprocess.PIPE) as src,
      subprocess.Popen(extract_cmd, stdin=subprocess.PIPE) as dst,
  ):
    try:
      while chunk := src.stdout.read(1 << 16):
        sha256.update(chunk)
        dst.stdin.write(chunk)
      dst.stdin.close()
    except BrokenPipeError:
      broken = True
      src.terminate()
    except BaseException:
      dst.terminate()
      src.terminate()
      raise
    finally:
      with contextlib.suppress(BrokenPipeError):
        dst.stdin.close()
  if broken or src.returncode != 0 or dst.returncode != 0:
    return ''
  return sha256.hexdigest()


def hydrate(platform,
            cache_version,
            max_commits,
            workspace,
            cache_root='/runner-cache'):
  """Ensures a verified, current snapshot for platform is on the runner SSD."""
  if not platform:
    return
  if '/' in platform or platform in ('.', '..'):
    raise ValueError(f'Invalid platform: {platform!r}')

  # fuse-overlayfs reports synthetic st_dev/st_ino and can shift ctime;
  # set globally to cover src, depot_tools, and nested DEPS repos with zero
  # copy-ups.
  _run(['git', 'config', '--global', 'core.checkStat', 'minimal'], check=True)
  _run(['git', 'config', '--global', 'core.trustctime', 'false'], check=True)

  if not os.access(cache_root, os.W_OK):
    return

  root = Path(cache_root)
  ws = Path(workspace)
  lower = root / 'golden-workspace' / platform
  ref = f'refs/remotes/origin/golden-workspace/{platform}'

  # The workspace checkout is owned by the host runner UID inside the container.
  escaped_ws = re.sub(r'([.^$*+?{}\[\]|()\\])', r'\\\1', str(ws))
  _run([
      'git', 'config', '--global', '--replace-all', 'safe.directory',
      str(ws), f'^{escaped_ws}$'
  ],
       check=True)
  _run([
      'git', '-C',
      str(ws), '-c', 'fetch.writeCommitGraph=false', '-c', 'gc.auto=0', 'fetch',
      '-q', f'--depth={max_commits}', '--no-tags', '--no-recurse-submodules',
      'origin', f'+refs/golden-workspace/{platform}:{ref}'
  ])

  has_ref = _run(['git', '-C',
                  str(ws), 'rev-parse', '--verify', '-q', ref]).returncode == 0
  # Read subjects into memory (no pipe to grep -q, avoiding SIGPIPE).
  digests = (
      _run([
          'git', '-C',
          str(ws), 'log', '-n',
          str(max_commits), '--format=%s', ref
      ],
           check=True).stdout.splitlines() if has_ref else [])
  expected = digests[0] if digests else ''

  if not os.path.islink(lower) and lower.is_dir():
    digest_file = lower / '.digest'
    # Discard a snapshot on SSD that is from an older CACHE_VERSION, has no
    # .digest, or still holds a git lock: it may have been extracted into a
    # reused, dirty staging dir and cannot be trusted.
    if (_read(lower / '.cache_version') != cache_version or
        not digest_file.is_file() or
        os.path.lexists(lower / 'src' / '.git' / 'index.lock')):
      print('Notice: Golden workspace on SSD is outdated or incomplete; '
            're-hydrating...')
      _discard(lower, root)
    else:
      raw_local = _read(digest_file)
      local = (
          re.sub(r'\s+', '', raw_local, flags=re.ASCII) if raw_local else '')
      if local and local in digests:
        print(
            f'Golden workspace for {platform} on SSD is valid ({local[:12]}).')
        # Only replace a valid snapshot if DEPS changed and a newer one exists.
        if local == expected:
          return
        try:
          if filecmp.cmp(ws / 'DEPS', lower / 'src' / 'DEPS', shallow=False):
            return
        except OSError:
          pass
        print('Notice: DEPS differs from the SSD snapshot; fetching latest '
              f'({expected[:12]})...')
      else:
        print('Notice: Golden workspace on SSD is stale or unverified; '
              're-hydrating...')
        _discard(lower, root)

  if not expected:
    print(f'Notice: No golden workspace snapshot ref found for {platform}.')
    return

  project = _run(['gcloud', 'config', 'get-value', 'project'],
                 check=True).stdout.rstrip('\n')
  # Must be a fresh, empty dir: a fixed name reuses dirs left by cancelled jobs.
  staging = Path(tempfile.mkdtemp(prefix='staging.', dir=root))
  try:
    os.chmod(staging, 0o755)
    print('Downloading, extracting, and verifying golden workspace for '
          f'{platform} ({expected[:12]})...')
    computed = _stream_verify([
        'gcloud', 'storage', 'cat',
        f'gs://{project}-test-artifacts/golden-workspace/{platform}/'
        f'{expected}.tar.zst'
    ], [
        'tar', '--no-same-owner', '--use-compress-program=zstd -d -T0', '-xf',
        '-', '-C',
        str(staging)
    ])
    if not computed:
      print('::warning::Golden workspace download or extraction failed!')
      return
    if computed != expected:
      print('::warning::Golden workspace checksum verification failed!')
      return

    # Refresh git stat cache so extracted files match index.
    _run([
        'git', '-C',
        str(staging / 'src'), 'update-index', '--index-version', '4',
        '--refresh', '-q'
    ])

    # Seed vpython cache directory on the runner from snapshot.
    (root / 'vpython').mkdir(exist_ok=True)
    _run(['cp', '-rn', f'{staging}/vpython/.', f'{root}/vpython/'])

    (staging / '.digest').write_text(f'{expected}\n', encoding='utf-8')
    (staging / '.cache_version').write_text(
        f'{cache_version}\n', encoding='utf-8')

    (root / 'golden-workspace').mkdir(exist_ok=True)
    _discard(lower, root)
    os.rename(staging, lower)
    print(f'Extracted and verified golden workspace for {platform} to {lower}')
  finally:
    prev = signal.signal(signal.SIGTERM, signal.SIG_IGN)
    try:
      with contextlib.suppress(OSError):
        _rmtree(staging)
    finally:
      signal.signal(signal.SIGTERM, prev)


def main():
  """Installs SIGTERM cleanup handler and runs hydrate from env vars."""
  signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
  hydrate(
      os.environ['PLATFORM'],
      os.environ['CACHE_VERSION'],
      os.environ['MAX_HISTORY_COMMITS'],
      os.environ['GITHUB_WORKSPACE'],
  )


if __name__ == '__main__':
  main()
