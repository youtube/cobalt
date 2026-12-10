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
"""Validate, filter, and sanitize automated owner review output."""

import argparse
import json
import os
from pathlib import Path
import re
import sys

MAX_COMMENTS = 30
MAX_SUMMARY_CHARS = 8000
MAX_COMMENT_CHARS = 4000

_HUNK_RE = re.compile(r'^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@')
_TOKEN_RE = re.compile(r'\b(?:'
                       r'gh[pousr]_[A-Za-z0-9_]{20,}'
                       r'|github_pat_[A-Za-z0-9_]{20,}'
                       r'|AIza[0-9A-Za-z_-]{30,}'
                       r'|ya29\.[0-9A-Za-z_-]{20,}'
                       r'|AKIA[0-9A-Z]{16}'
                       r'|xox[baprs]-[0-9A-Za-z-]{10,}'
                       r')\b')
_MERMAID_BLOCK_RE = re.compile(r'```[ \t]*mermaid\b[^\n]*\n.*?```',
                               re.DOTALL | re.IGNORECASE)
_SUGGESTION_FENCE_RE = re.compile(r'(^|\n)```[ \t]*suggestion\b[^\n]*',
                                  re.IGNORECASE)
_MD_IMAGE_RE = re.compile(r'!\[[^\]]*\]\([^)]*\)|!\[[^\]]*\]\[[^\]]*\]')
_HTML_TAG_RE = re.compile(r'</?[A-Za-z][^>]*>')
_MENTION_RE = re.compile(
    r'(?<![A-Za-z0-9_`])@([A-Za-z0-9](?:[A-Za-z0-9_-]*[A-Za-z0-9])?'
    r'(?:/[A-Za-z0-9_-]+)?)')
_CODE_SPAN_RE = re.compile(r'(```.*?```|`[^`\n]+`)', re.DOTALL)


def parse_diff_valid_lines(diff_text: str) -> dict[str, set[int]]:
  """Return valid RIGHT-side line numbers for each file in a unified diff."""
  valid: dict[str, set[int]] = {}
  current_file: str | None = None
  new_line: int | None = None

  for line in diff_text.splitlines():
    if line.startswith('diff --git '):
      current_file = None
      new_line = None
    elif line.startswith('+++ '):
      path = line[4:].strip()
      if path == '/dev/null':
        current_file = None
      elif path.startswith('b/'):
        current_file = path[2:]
        valid.setdefault(current_file, set())
      else:
        current_file = path
        valid.setdefault(current_file, set())
      new_line = None
    elif current_file is not None:
      m = _HUNK_RE.match(line)
      if m:
        new_line = int(m.group(1))
      elif new_line is not None:
        if line.startswith(('+', ' ')):
          valid[current_file].add(new_line)
          new_line += 1
        elif line.startswith('-'):
          pass
        elif not line.startswith('\\'):
          new_line = None
  return valid


def _sanitize_prose(text: str) -> str:
  text = _MD_IMAGE_RE.sub('', text)
  text = _HTML_TAG_RE.sub('', text)
  text = _MENTION_RE.sub(r'`@\1`', text)
  return text


def sanitize_markdown(text: str, *, max_chars: int,
                      disallow_suggestions: bool) -> str:
  """Sanitize untrusted model markdown before posting as github-actions[bot]."""
  text = text.replace('\ufeff', '').strip()
  text = _TOKEN_RE.sub('[REDACTED]', text)
  text = _MERMAID_BLOCK_RE.sub('', text)
  if disallow_suggestions:
    text = _SUGGESTION_FENCE_RE.sub(r'\1```', text)

  parts = _CODE_SPAN_RE.split(text)
  for idx in range(0, len(parts), 2):
    parts[idx] = _sanitize_prose(parts[idx])
  cleaned = ''.join(parts).strip()

  if len(cleaned) > max_chars:
    cleaned = cleaned[:max_chars - 16].rstrip() + '\n... (truncated)'
  return cleaned


def strip_json_fence(raw: str) -> str:
  text = raw.lstrip('\ufeff').strip()
  if text.startswith('```'):
    lines = text.splitlines()
    if len(lines) >= 2 and lines[-1].strip() == '```':
      return '\n'.join(lines[1:-1]).strip()
  return text


def format_review(
    raw_response: str,
    changed_files: set[str],
    valid_diff_lines: dict[str, set[int]],
    *,
    owner_rev_ran: bool,
    is_external_pr: bool,
) -> tuple[str, list[dict]]:
  """Build sanitized markdown body and inline comments payload."""
  if not owner_rev_ran:
    return '', []

  header = '### 🛡️ CODEOWNERS Critic Review\n\n'
  footer = ('> **💡 Triggering reviews:**\n'
            '> - Comment `/owner-review` to trigger CODEOWNERS review.\n')

  parsed = None
  if raw_response.strip():
    try:
      candidate = json.loads(strip_json_fence(raw_response))
      if (isinstance(candidate, dict) and
          isinstance(candidate.get('summary'), str) and
          isinstance(candidate.get('comments'), list)):
        parsed = candidate
    except json.JSONDecodeError:
      parsed = None

  if parsed is None:
    body = (
        header +
        'Automated code review could not be generated for this change.\n\n' +
        footer)
    return body, []

  summary = sanitize_markdown(
      parsed['summary'],
      max_chars=MAX_SUMMARY_CHARS,
      disallow_suggestions=True,
  )
  if not summary:
    summary = 'Automated code review completed.'

  comments: list[dict] = []
  for item in parsed['comments']:
    if len(comments) >= MAX_COMMENTS:
      break
    if not isinstance(item, dict):
      continue
    path = item.get('path')
    line = item.get('line')
    cbody = item.get('body')
    if not isinstance(path, str) or path not in changed_files:
      continue
    if isinstance(line, bool) or not isinstance(line, int) or line <= 0:
      continue
    if line not in valid_diff_lines.get(path, ()):
      continue
    if not isinstance(cbody, str) or not cbody.strip():
      continue

    disallow_sugg = is_external_pr or path.startswith('.github/workflows/')
    sanitized_body = sanitize_markdown(
        cbody, max_chars=MAX_COMMENT_CHARS, disallow_suggestions=disallow_sugg)
    if sanitized_body:
      comments.append({'path': path, 'line': line, 'body': sanitized_body})

  body = f'{header}{summary}\n\n{footer}'
  return body, comments


def main() -> int:
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--changed-files', required=True)
  parser.add_argument('--diff-file', required=True)
  parser.add_argument('--comment-out', required=True)
  parser.add_argument('--comments-out', required=True)
  parser.add_argument('--owner-rev-ran', default='true')
  parser.add_argument('--is-external-pr', default='false')
  args = parser.parse_args()

  raw_response = os.environ.get('GEMINI_SUMMARY', '')
  changed_files = {
      line.strip() for line in Path(args.changed_files).read_text(
          encoding='utf-8').splitlines() if line.strip()
  }
  diff_path = Path(args.diff_file)
  diff_text = diff_path.read_text(
      encoding='utf-8', errors='replace') if diff_path.is_file() else ''
  valid_lines = parse_diff_valid_lines(diff_text)

  body, comments = format_review(
      raw_response,
      changed_files,
      valid_lines,
      owner_rev_ran=args.owner_rev_ran.lower() == 'true',
      is_external_pr=args.is_external_pr.lower() == 'true',
  )

  Path(args.comment_out).write_text(body, encoding='utf-8')
  Path(args.comments_out).write_text(
      json.dumps(comments, separators=(',', ':')) + '\n', encoding='utf-8')
  return 0


if __name__ == '__main__':
  sys.exit(main())
