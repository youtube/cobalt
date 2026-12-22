#!/usr/bin/env python3
#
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
"""Checks public PR text, commit messages, and diffs for sensitive terms."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
from typing import Dict, List, Optional, Sequence, Tuple

OPTIONAL_GOOGLE3_DENYLIST = Path(
    '/google/src/files/head/depot/google3/experimental/cobalt/ai_tools/'
    'public_text_denylist.txt')

SECRET_PATTERNS: Tuple[Tuple[str, re.Pattern], ...] = (
    ('Google API key', re.compile(r'AIza[0-9A-Za-z_-]{35}')),
    ('GitHub PAT', re.compile(r'ghp_[0-9A-Za-z]{36}')),
    ('GitHub token', re.compile(r'github_pat_[0-9A-Za-z_]{20,}')),
    ('Private key block', re.compile(r'-----BEGIN [A-Z ]*PRIVATE KEY-----')),
)

GENERIC_WARNINGS: Tuple[Tuple[str, re.Pattern], ...] = (
    ('dogfood', re.compile(r'\bdogfood(?:ing)?\b', re.IGNORECASE)),
    ('launch blocker', re.compile(r'\blaunch[\s_-]*blocker\b', re.IGNORECASE)),
    ('unreleased', re.compile(r'\bunreleased\b', re.IGNORECASE)),
    ('codename', re.compile(r'\bcodename[ds]?\b', re.IGNORECASE)),
    ('under NDA', re.compile(r'\b(?:under\s+)?nda\b', re.IGNORECASE)),
    ('confidential', re.compile(r'\bconfidential\b', re.IGNORECASE)),
    # Ignore common Go workspace paths and quoted standard library imports.
    ('go/ shortlink',
     re.compile(r'(?<![A-Za-z0-9_./:])(?<!import ")(?<!import `)'
                r'(?!go/(?:src|pkg|bin)(?:/|\b))'
                r'go/[A-Za-z0-9_./-]*[A-Za-z0-9_-]')),
    ('corp URL',
     re.compile(r'[A-Za-z0-9.-]+\.corp\.google\.com\b', re.IGNORECASE)),
    ('googleplex host',
     re.compile(r'\b[A-Za-z0-9.-]*googleplex\.com\b', re.IGNORECASE)),
)


def normalize_text(text: str) -> str:
  """Normalizes separators and case for resilient phrase matching."""
  return re.sub(r'[\s_-]+', ' ', text).lower()


def load_denylist(extra_paths: Optional[Sequence[Path]] = None) -> List[str]:
  """Loads optional private denylist terms from env vars and local files."""
  candidate_paths: List[Path] = []
  env_value = os.environ.get('COBALT_PRIVATE_TERMS_FILE', '')
  for entry in env_value.split(os.pathsep):
    if entry.strip():
      candidate_paths.append(Path(entry.strip()))
  if extra_paths:
    candidate_paths.extend(extra_paths)
  candidate_paths.append(OPTIONAL_GOOGLE3_DENYLIST)

  terms: Dict[str, str] = {}
  for path in candidate_paths:
    try:
      if not path.is_file():
        continue
      content = path.read_text(encoding='utf-8', errors='replace')
    except OSError:
      continue
    for raw_line in content.splitlines():
      line = raw_line.strip()
      if not line or line.startswith('#'):
        continue
      norm = normalize_text(line)
      if norm:
        terms.setdefault(norm, line)
  return list(terms.values())


def scan_text(
    text: str,
    source: str = 'input',
    denylist: Optional[Sequence[str]] = None,
) -> Tuple[List[str], List[str]]:
  """Returns (errors, warnings) detected in the given public text."""
  errors: List[str] = []
  warnings: List[str] = []
  if not text:
    return errors, warnings

  norm_text = normalize_text(text)
  active_terms = load_denylist() if denylist is None else denylist
  for term in active_terms:
    norm_term = normalize_text(term)
    if not norm_term:
      continue
    pattern = re.compile(r'(?<![a-z0-9])' + re.escape(norm_term) +
                         r'(?![a-z0-9])')
    for match in pattern.finditer(norm_text):
      errors.append(f'ERROR [{source}]: denylist term matched at normalized '
                    f'offset {match.start()}')

  for label, pattern in SECRET_PATTERNS:
    for match in pattern.finditer(text):
      errors.append(f'ERROR [{source}]: secret pattern matched: {label} '
                    f'at offset {match.start()}')

  for label, pattern in GENERIC_WARNINGS:
    for match in pattern.finditer(text):
      warnings.append(f'WARN [{source}]: sensitive phrase matched ({label}): '
                      f'{match.group(0)!r} at offset {match.start()}')

  return errors, warnings


def extract_added_diff_lines(diff_text: str) -> str:
  """Extracts added content lines from a unified diff, skipping headers."""
  added_lines: List[str] = []
  for line in diff_text.splitlines():
    if line.startswith('+++') or not line.startswith('+'):
      continue
    added_lines.append(line[1:])
  return '\n'.join(added_lines)


def get_staged_diff_text() -> str:
  """Returns the unified staged diff against HEAD/index."""
  return subprocess.check_output(
      ['git', 'diff', '--cached', '-U0', '--no-color'],
      text=True,
      errors='replace',
  )


def strip_commit_comments(commit_text: str) -> str:
  """Ignores Git comments and the verbose diff after the scissors marker."""
  lines = []
  for line in commit_text.splitlines():
    if line == '# ------------------------ >8 ------------------------':
      break
    if not line.startswith('#'):
      lines.append(line)
  return '\n'.join(lines)


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
  """Parses CLI arguments."""
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument(
      '--text',
      action='append',
      default=[],
      help='Inline text to check (can be specified multiple times).',
  )
  parser.add_argument(
      '--commit-msg',
      type=Path,
      help='Path to a commit message file.',
  )
  parser.add_argument(
      '--staged-diff',
      action='store_true',
      help='Scan added lines from git diff --cached.',
  )
  parser.add_argument(
      '--strict-warnings',
      action='store_true',
      help='Fail with exit code 1 when generic warnings match.',
  )
  parser.add_argument(
      '--github-warnings',
      action='store_true',
      help='Format warnings as GitHub Actions workflow annotations.',
  )
  return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
  """CLI entrypoint."""
  args = parse_args(argv)
  inputs: List[Tuple[str, str]] = []

  for idx, text_value in enumerate(args.text):
    inputs.append((f'text#{idx + 1}', text_value))

  if args.commit_msg is not None:
    raw_msg = args.commit_msg.read_text(encoding='utf-8', errors='replace')
    inputs.append((str(args.commit_msg), strip_commit_comments(raw_msg)))

  if args.staged_diff:
    diff_added = extract_added_diff_lines(get_staged_diff_text())
    if diff_added:
      inputs.append(('staged-diff', diff_added))

  if not inputs and not args.staged_diff and args.commit_msg is None:
    inputs.append(('stdin', sys.stdin.read()))

  denylist = load_denylist()
  if not denylist:
    print('Note: no private term list loaded.', file=sys.stderr)
  all_errors: List[str] = []
  all_warnings: List[str] = []
  for source, content in inputs:
    errors, warnings = scan_text(content, source=source, denylist=denylist)
    all_errors.extend(errors)
    all_warnings.extend(warnings)

  for warning in all_warnings:
    if args.github_warnings:
      print(f'::warning::{warning}')
    else:
      print(warning, file=sys.stderr)

  for error in all_errors:
    if args.github_warnings:
      print(f'::error::{error}')
    else:
      print(error, file=sys.stderr)

  if all_errors or (args.strict_warnings and all_warnings):
    return 1
  return 0


if __name__ == '__main__':
  sys.exit(main())
