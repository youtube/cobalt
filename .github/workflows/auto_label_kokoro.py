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
"""Labels a PR with kokoro:run based on the tvOS Impact workflow artifact."""

import json
import os
import pathlib
import re
import subprocess
import sys
from typing import Mapping


def _gh(*args: str) -> str:
  """Runs `gh` with UTF-8 stdout capture and inherited stderr."""
  return subprocess.check_output(['gh', *args], encoding='utf-8')


def read_field(path: pathlib.Path) -> str:
  """Reads up to 32 bytes from path with all whitespace stripped."""
  try:
    with open(path, 'rb') as handle:
      raw = handle.read(32)
  except OSError:
    return ''
  return ''.join(raw.decode('utf-8', errors='replace').split())


def main(env: Mapping[str, str]) -> int:
  """Downloads the tvOS Impact artifact and labels the PR when warranted."""
  repo = env['REPO']
  run_id = env['RUN_ID']
  head_sha = env['HEAD_SHA']
  dest = pathlib.Path(env['RUNNER_TEMP']) / 'tvos_impact'

  # A missing result means the tvOS Impact run was cancelled. Fail, so
  # the tvOS check fails too, unless the PR has a newer commit.
  try:
    _gh('run', 'download', run_id, '--repo', repo, '--name', 'tvos-impact',
        '--dir', str(dest))
  except subprocess.CalledProcessError:
    print(f'::error::No result: tvOS Impact run {run_id} was cancelled.')
    return 1

  # The result comes from a run of PR code. Only accept a PR whose
  # head is the analyzed commit, and treat anything but false as true.
  pr_number = read_field(dest / 'pr_number')
  affects_tvos = read_field(dest / 'affects_tvos')
  if not re.fullmatch(r'[0-9]+', pr_number):
    print('::error::Invalid PR number.')
    return 1

  pr = json.loads(_gh('api', f'repos/{repo}/pulls/{pr_number}'))
  if pr['head']['sha'] != head_sha:
    print(f"PR #{pr_number} head isn't {head_sha}.")
    return 0
  if pr['state'] != 'open' or pr['draft'] is not False:
    print(f'PR #{pr_number} is closed or a draft.')
    return 0

  author = pr['user']['login']
  assoc = pr['author_association']
  try:
    permission = _gh('api', f'repos/{repo}/collaborators/{author}/permission',
                     '--jq', '.permission').strip()
  except subprocess.CalledProcessError:
    permission = 'none'
  print(f'{author}: association {assoc}, permission {permission}')
  if (assoc not in {'OWNER', 'MEMBER', 'COLLABORATOR'} and
      permission not in {'admin', 'write'}):
    print('Not a committer.')
    return 0

  if affects_tvos == 'false':
    print(f"PR #{pr_number} doesn't affect tvOS.")
    return 0
  if affects_tvos != 'true':
    print("tvOS Impact analysis didn't finish. Labeling anyway.")
  _gh('pr', 'edit', pr_number, '--repo', repo, '--add-label', 'kokoro:run')
  return 0


if __name__ == '__main__':
  sys.exit(main(os.environ))
