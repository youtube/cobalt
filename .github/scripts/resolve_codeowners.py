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
"""Resolve CODEOWNERS or reviewer frontmatter paths to critic reviewers."""

import fnmatch
import os
from pathlib import Path
import re
import subprocess
import sys
import yaml


def cmd(args: list[str]) -> str:
  return subprocess.check_output(args, text=True)


def _glob_to_regex(pat: str) -> str:
  """Convert a CODEOWNERS glob pattern to a regex string."""
  parts: list[str] = []
  i = 0
  n = len(pat)
  while i < n:
    if pat[i:i + 4] == '/**/':
      parts.append('(?:/.*)?/')
      i += 4
    elif pat[i:i + 2] == '**':
      parts.append('.*')
      i += 2
    elif pat[i] == '*':
      parts.append('[^/]*')
      i += 1
    elif pat[i] == '?':
      parts.append('[^/]')
      i += 1
    else:
      parts.append(re.escape(pat[i]))
      i += 1
  return ''.join(parts)


def match(path: str, pat: str) -> bool:
  anchored = pat.startswith('/')
  p = pat.strip('/')
  if path == p or path.startswith(f'{p}/'):
    return True
  regex = _glob_to_regex(p)
  if anchored:
    return re.fullmatch(regex, path) is not None
  return re.fullmatch(f'(?:.*/)?{regex}', path) is not None


def load_rules() -> list[tuple[str, list[str]]]:
  rules: list[tuple[str, list[str]]] = []
  if os.path.exists('.github/CODEOWNERS'):
    with open('.github/CODEOWNERS', 'r', encoding='utf-8') as f:
      for line in f:
        clean = line.split('#')[0].strip()
        if clean:
          parts = clean.split()
          rules.append((parts[0], parts[1:]))
  return rules


def owners_for_file(path: str,
                    rules: list[tuple[str, list[str]]]) -> list[str] | None:
  for pat, owners in reversed(rules):
    if match(path, pat):
      return owners
  return None


def resolve_codeowners(files: list[str], rules: list[tuple[str,
                                                           list[str]]]) -> None:
  reviewers = set()
  for f in files:
    for o in owners_for_file(f, rules) or ():
      t = (
          o.removeprefix('@youtube/').removesuffix(
              '-repository-owners').removesuffix('-owners'))
      name = 'cobalt-starboard' if t == 'nplb-filters' else t
      reviewers.add(f'{name}-reviewer.md')
  for r in sorted(reviewers):
    print(r)


def resolve_paths(files: list[str], rules: list[tuple[str, list[str]]]) -> None:
  for reviewer_dir in (Path('.github/reviewers'),
                       Path('.agents/cobalt/reviewers')):
    for md in sorted(reviewer_dir.glob('*.md')):
      text = md.read_text(encoding='utf-8')
      if not text.startswith('---'):
        continue
      parts = text.split('---', 2)
      if len(parts) < 3:
        continue
      try:
        meta = yaml.safe_load(parts[1])
      except yaml.YAMLError:
        continue
      if not isinstance(meta, dict):
        continue
      paths = meta.get('paths', [])
      if not isinstance(paths, list):
        continue
      patterns = [p.removeprefix('./') for p in paths if isinstance(p, str)]
      raw_teams = meta.get('codeowner_teams')
      teams = set(raw_teams) if isinstance(raw_teams, list) else set()
      matched = False
      for f in files:
        if any(fnmatch.fnmatch(f, p) for p in patterns):
          owners = owners_for_file(f, rules)
          if not teams or owners is None or not teams.isdisjoint(owners):
            matched = True
            break
      if matched:
        print(str(md))


def main() -> int:
  paths_mode = '--paths' in sys.argv[1:]
  file_args = [a for a in sys.argv[1:] if a not in ('--paths', '--codeowners')]
  if file_args:
    raw_files = file_args
  elif not sys.stdin.isatty():
    raw_files = sys.stdin.read().splitlines()
  else:
    raw_files = cmd(['git', 'diff', '--name-only', 'HEAD']).splitlines()

  files = [
      x.strip().removeprefix('./').lstrip('/') for x in raw_files if x.strip()
  ]
  if not files:
    return 0

  rules = load_rules()
  if paths_mode:
    resolve_paths(files, rules)
  else:
    resolve_codeowners(files, rules)
  return 0


if __name__ == '__main__':
  sys.exit(main())
