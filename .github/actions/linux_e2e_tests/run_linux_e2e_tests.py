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
"""Runs Cobalt Linux E2E tests under xvfb and collects their logs."""

import os
import pathlib
import shlex
import shutil
import subprocess
import sys


def main() -> int:
  """Reads step inputs from the environment and runs Linux E2E tests."""
  workspace = pathlib.Path(os.environ['GITHUB_WORKSPACE'])
  platform = os.environ['PLATFORM']
  config = os.environ['CONFIG']
  xvfb_server_args = os.environ['XVFB_SERVER_ARGS']

  results_dir = workspace / 'results'
  results_dir.mkdir(exist_ok=True)

  src_dir = workspace / 'cobalt' / 'src'
  if not src_dir.is_dir():
    src_dir = workspace

  out_dir = src_dir / 'out' / f'{platform}_{config}'
  for name in ('cobalt_loader', 'loader_app', 'elf_loader_sandbox'):
    binary = out_dir / name
    if binary.is_file():
      try:
        binary.chmod(binary.stat().st_mode | 0o111)
      except OSError as exc:
        print(f'::warning::Failed to chmod {binary}: {exc}', file=sys.stderr)

  cmd = [
      'xvfb-run',
      '-a',
      f'--server-args={xvfb_server_args}',
      'python3',
      'cobalt/tools/test_lifecycle_e2e.py',
      '--platform',
      platform,
      '--config',
      config,
      '--out-dir',
      str(out_dir),
  ]
  print('+', shlex.join(cmd), flush=True)
  log_path = results_dir / f'e2e_{platform}_{config}_log.txt'
  with subprocess.Popen(['tee', log_path], stdin=subprocess.PIPE) as tee:
    returncode = subprocess.call(
        cmd, cwd=src_dir, stdout=tee.stdin, stderr=subprocess.STDOUT)

  for name in ('preload_run.log', 'lifecycle_run.log'):
    log_src = src_dir / name
    if log_src.is_file():
      try:
        shutil.copy(log_src, results_dir)
      except OSError as exc:
        print(f'::warning::Failed to copy {log_src}: {exc}', file=sys.stderr)

  return 128 - returncode if returncode < 0 else returncode


if __name__ == '__main__':
  sys.exit(main())
