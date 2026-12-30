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
"""Opens a PR bumping cobalt/version.h after a release is published."""

import base64
import json
import os
import re
import subprocess
import sys
from typing import Optional, Tuple
import urllib.parse

_TAG_RE = re.compile(r'([0-9]+)\.([a-z]+)\.([0-9]+)')
_DEFINE_RE = re.compile(r'^#define COBALT_VERSION "(.*)"$', re.MULTILINE)
_VERSION_PATH = 'cobalt/version.h'
_BOT = 'cobalt-github-releaser-bot'
_BOT_EMAIL = 'cobalt-github-releaser-bot@google.com'
_BUG = 'Bug: 538269087'


class BumpError(Exception):
  """User, input, or repository-state error reported as a workflow error."""


def _annotate(level: str, msg: str) -> None:
  """Emits an escaped GitHub Actions workflow annotation."""
  escaped = msg.replace('%', '%25').replace('\r', '%0D').replace('\n', '%0A')
  print(f'::{level}::{escaped}')


def resolve_versions(tag: str, override: str) -> Optional[Tuple[str, int, str]]:
  """Parses tag and returns (prefix, minor, next_version), or None to skip.

  Raises BumpError if a non-empty override does not match <prefix>.<minor>.
  """
  match = _TAG_RE.fullmatch(tag)
  if not match:
    return None
  major, purpose, minor_str = match.groups()
  prefix = f'{major}.{purpose}'
  minor = int(minor_str)
  if override:
    override_match = _TAG_RE.fullmatch(override)
    if (not override_match or
        f'{override_match.group(1)}.{override_match.group(2)}' != prefix):
      raise BumpError(
          f"next_version '{override}' must look like {prefix}.<minor>.")
    return prefix, minor, override
  return prefix, minor, f'{prefix}.{minor + 1}'


def find_version(content: str) -> Optional[str]:
  """Extracts the COBALT_VERSION value from cobalt/version.h content."""
  match = _DEFINE_RE.search(content)
  if match and match.group(1):
    return match.group(1)
  return None


def set_version(content: str, next_version: str) -> str:
  """Replaces COBALT_VERSION definitions while preserving surrounding text."""
  return _DEFINE_RE.sub(lambda _: f'#define COBALT_VERSION "{next_version}"',
                        content)


def _gh(*args: str,
        check: bool = True,
        capture_stderr: bool = False) -> subprocess.CompletedProcess:
  """Runs the gh CLI with stdout piped and optional stderr capture."""
  return subprocess.run(['gh', *args],
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE if capture_stderr else None,
                        text=True,
                        check=check)


def bump(tag: str, override: str, repo: str, server_url: str) -> None:
  """Performs the release-branch lookup, idempotency checks, and PR creation."""
  versions = resolve_versions(tag, override)
  if versions is None:
    _annotate(
        'notice',
        f"Tag '{tag}' is not a <major>.<purpose>.<minor> "
        'release tag; skipping.',
    )
    return
  prefix, minor, next_version = versions

  # Release branches are named either "<major>.<purpose>" (e.g. 27.lts)
  # or "<major>.<purpose>.1+" (e.g. 25.lts.1+).
  for candidate in (prefix, f'{prefix}.1+'):
    ref = urllib.parse.quote(candidate, safe='')
    proc = _gh(
        'api',
        f'repos/{repo}/contents/{_VERSION_PATH}?ref={ref}',
        check=False,
        capture_stderr=True)
    if proc.returncode == 0:
      branch = candidate
      file_json = json.loads(proc.stdout)
      break
    err_text = (proc.stderr or '').strip()
    if 'HTTP 404' not in err_text:
      raise BumpError(
          f'Failed to query {_VERSION_PATH} on {candidate}: {err_text}')
  else:
    raise BumpError(f"No release branch found for tag '{tag}'.")

  file_sha = file_json['sha']
  content = base64.b64decode(file_json['content']).decode('utf-8')
  current = find_version(content)
  if current is None:
    raise BumpError(
        f'Failed to parse COBALT_VERSION from {_VERSION_PATH} on {branch}.')
  print(f'Current version on {branch}: {current}')

  # Idempotency: the branch may already have been bumped (manually or
  # by a previous run) past the released version.
  if not override:
    suffix = current.rpartition('.')[2]
    if not (suffix.isascii() and suffix.isdigit()):
      raise BumpError(
          f'Failed to parse minor version from {current!r} on {branch}.')
    if int(suffix) > minor:
      _annotate('notice',
                f'{branch} is already at {current} (> {tag}); nothing to do.')
      return
  if current == next_version:
    _annotate('notice',
              f'{branch} is already at {next_version}; nothing to do.')
    return

  pr_branch = f'bump-version-{next_version}'
  prs = json.loads(
      _gh('pr', 'list', '--repo', repo, '--head', pr_branch, '--state', 'open',
          '--json', 'number').stdout)
  if prs:
    _annotate('notice', f'A PR for {pr_branch} is already open; nothing to do.')
    return

  base_sha = _gh('api', f'repos/{repo}/git/ref/heads/{branch}', '--jq',
                 '.object.sha').stdout.strip()
  created = _gh(
      'api',
      '-X',
      'POST',
      f'repos/{repo}/git/refs',
      '-f',
      f'ref=refs/heads/{pr_branch}',
      '-f',
      f'sha={base_sha}',
      check=False,
      capture_stderr=True)
  if created.returncode != 0:
    err_text = created.stderr or ''
    if 'HTTP 422' not in err_text or 'already exists' not in err_text.lower():
      raise BumpError(f'Failed to create ref {pr_branch}: {err_text.strip()}')
    _gh('api', '-X', 'PATCH', f'repos/{repo}/git/refs/heads/{pr_branch}', '-f',
        f'sha={base_sha}', '-F', 'force=true')

  new_content = base64.b64encode(
      set_version(content, next_version).encode('utf-8')).decode('ascii')
  commit_msg = (f'Update version.h for {next_version}\n\n'
                f'Automated bump after release {tag} was published.\n\n{_BUG}')
  _gh('api', '-X', 'PUT', f'repos/{repo}/contents/{_VERSION_PATH}', '-f',
      f'message={commit_msg}', '-f', f'content={new_content}', '-f',
      f'sha={file_sha}', '-f', f'branch={pr_branch}', '-f',
      f'author[name]={_BOT}', '-f', f'author[email]={_BOT_EMAIL}', '-f',
      f'committer[name]={_BOT}', '-f', f'committer[email]={_BOT_EMAIL}')

  body = (f'Updates {_VERSION_PATH} to {next_version}.\n\n'
          f'Automated bump after release '
          f'[{tag}]({server_url}/{repo}/releases/tag/{tag}) '
          f'was published.\n\n{_BUG}')
  pr_url = _gh('pr', 'create', '--repo', repo, '--base', branch, '--head',
               pr_branch, '--title', f'Update version.h for {next_version}',
               '--reviewer', 'andrewsavage1,oxve,briantting', '--body',
               body).stdout
  print(pr_url, end='')


def main() -> int:
  """Entrypoint reading workflow environment variables."""
  try:
    bump(os.environ['TAG'], os.environ['NEXT_VERSION_OVERRIDE'],
         os.environ['GITHUB_REPOSITORY'], os.environ['GITHUB_SERVER_URL'])
  except BumpError as err:
    _annotate('error', str(err))
    return 1
  return 0


if __name__ == '__main__':
  sys.exit(main())
