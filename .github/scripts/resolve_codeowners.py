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
import subprocess
import sys
import yaml


def cmd(args: list[str]) -> str:
  return subprocess.check_output(args, text=True)


def match_segments(path_parts: list[str], pat_parts: list[str]) -> bool:
  if not pat_parts:
    return not path_parts
  if pat_parts[0] == '**':
    if match_segments(path_parts, pat_parts[1:]):
      return True
    return bool(path_parts) and match_segments(path_parts[1:], pat_parts)
  if not path_parts:
    return False
  if not fnmatch.fnmatchcase(path_parts[0], pat_parts[0]):
    return False
  return match_segments(path_parts[1:], pat_parts[1:])


def match(path: str, pat: str) -> bool:
  p = pat.strip().removeprefix('./')
  if not p:
    return False
  anchored = p.startswith('/') or '/' in p.rstrip('/')
  p = p.lstrip('/')
  if p.endswith('/'):
    d = p.rstrip('/')
    if not d:
      return True
    return path == d or path.startswith(f'{d}/')
  if '*' not in p and '?' not in p and '[' not in p:
    if anchored:
      return path == p or path.startswith(f'{p}/')
    return (path == p or path.startswith(f'{p}/') or path.endswith(f'/{p}') or
            f'/{p}/' in path)
  pat_parts = p.split('/')
  path_parts = path.split('/')
  if anchored:
    return match_segments(path_parts, pat_parts)
  return fnmatch.fnmatchcase(path_parts[-1], p) or match_segments(
      path_parts, ['**', *pat_parts])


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


def owners_for_file(path: str, rules: list[tuple[str, list[str]]]) -> list[str]:
  for pat, owners in reversed(rules):
    if match(path, pat):
      return owners
  return []


def resolve_codeowners(files: list[str], rules: list[tuple[str,
                                                           list[str]]]) -> None:
  reviewers = set()
  for f in files:
    for o in owners_for_file(f, rules):
      t = (
          o.removeprefix('@youtube/').removesuffix(
              '-repository-owners').removesuffix('-owners'))
      name = 'cobalt-starboard' if t == 'nplb-filters' else t
      reviewers.add(f'{name}-reviewer.md')
  for r in sorted(reviewers):
    print(r)


def resolve_paths(files: list[str], rules: list[tuple[str, list[str]]]) -> None:
  for reviewer_dir in (Path('.github/reviewers'), Path('.agent/reviewers')):
    for md in sorted(reviewer_dir.glob('*.md')):
      text = md.read_text(encoding='utf-8')
      if not text.startswith('---'):
        continue
      parts = text.split('---', 2)
      if len(parts) < 3:
        continue
      try:
        meta = yaml.safe_load(parts[1]) or {}
      except yaml.YAMLError:
        continue
      if not isinstance(meta, dict):
        continue
      patterns = meta.get('paths', [])
      if not isinstance(patterns, list):
        continue
      raw_teams = meta.get('codeowner_teams')
      teams = set(raw_teams) if isinstance(raw_teams, list) else set()
      matched = False
      for f in files:
        for pat in patterns:
          if not isinstance(pat, str):
            continue
          if match(f, pat):
            owners = owners_for_file(f, rules)
            if not teams or not owners or not teams.isdisjoint(owners):
              matched = True
              break
        if matched:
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
  rules = load_rules()
  if paths_mode:
    resolve_paths(files, rules)
  else:
    resolve_codeowners(files, rules)
  return 0


if __name__ == '__main__':
  sys.exit(main())
