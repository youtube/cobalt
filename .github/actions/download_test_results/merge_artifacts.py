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
"""Merges downloaded test result artifacts sequentially across attempts."""

import contextlib
import glob
import os
import shutil
import subprocess

_RAW_DIR = 'raw_artifacts'


def _remove_superseded_crashes(artifact_dir, dest):
  """Removes stale .crash markers in dest for XML files in artifact_dir."""
  pattern = os.path.join(glob.escape(artifact_dir), '**', '*.xml')
  for xml in glob.glob(pattern, recursive=True):
    rel_stem = os.path.relpath(xml, artifact_dir)[:-len('.xml')]
    with contextlib.suppress(FileNotFoundError, NotADirectoryError):
      os.remove(os.path.join(dest, rel_stem + '.crash'))


def merge_artifacts(dest, environ):
  """Merges per-attempt artifact directories from _RAW_DIR into dest."""
  os.makedirs(dest, exist_ok=True)
  if not os.path.isdir(_RAW_DIR):
    return
  run_attempt = int(environ['GITHUB_RUN_ATTEMPT'])
  for attempt in range(1, run_attempt + 1):
    for artifact_dir in sorted(
        glob.glob(os.path.join(_RAW_DIR, f'*_{attempt}'))):
      _remove_superseded_crashes(artifact_dir, dest)
      subprocess.run(['cp', '-r', '--', f'{artifact_dir}/.', dest], check=True)
  shutil.rmtree(_RAW_DIR)


def main():
  """Entrypoint reading DEST_PATH and environment variables."""
  merge_artifacts(os.environ['DEST_PATH'], os.environ)


if __name__ == '__main__':
  main()
