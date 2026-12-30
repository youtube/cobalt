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
"""Finds failed CI test targets and emits GitHub Actions outputs."""

import glob
import os
import sys

_LOG_SUFFIXES = ('log.txt', '.log', 'logcat.txt', 'symbolized_crash.txt')


def _glob(name, suffix):
  pattern = os.path.join('results', '**', glob.escape(name) + '*' + suffix)
  return sorted(glob.glob(pattern, recursive=True))


def _has_failure(xml_path):
  with open(xml_path, 'rb') as xml_file:
    for line in xml_file:
      if b'<failure' in line or b'<error' in line:
        return True
  return False


def find_failed_tests(targets):
  """Evaluates TARGETS lines against test XML and log artifacts under results/.

  Args:
    targets: Newline-delimited '<name> <shards> <required>' entries.

  Returns:
    Tuple of (failed, xmls, logs, outcomes, messages).
  """
  failed = 0
  xmls = []
  logs = []
  outcomes = []
  messages = []

  for raw_line in targets.splitlines():
    stripped = raw_line.strip()
    if not stripped:
      continue
    name, shards_str, required = stripped.split(None, 2)
    shards = int(shards_str)
    target_xmls = _glob(name, '.xml')
    xmls.extend(target_xmls)

    if len(target_xmls) == shards and not any(
        _has_failure(xml_path) for xml_path in target_xmls):
      outcomes.append(f'{name} success')
      continue

    outcomes.append(f'{name} failure')
    for suffix in _LOG_SUFFIXES:
      logs.extend(_glob(name, suffix))
    if required == 'true':
      level = 'error'
      failed = 1
    else:
      level = 'warning'
    msg = (f'{name} has failed tests or missing results '
           f'(found {len(target_xmls)} of {shards} result xmls).')
    messages.append((level, msg))

  return failed, xmls, logs, outcomes, messages


def main():
  """Reads TARGETS from env, writes step outputs/summary, and returns status."""
  failed, xmls, logs, outcomes, messages = find_failed_tests(
      os.environ['TARGETS'])
  if messages:
    with open(
        os.environ['GITHUB_STEP_SUMMARY'], 'a',
        encoding='utf-8') as summary_file:
      for level, msg in messages:
        print(f'::{level}::{msg}')
        summary_file.write(f'- **{level}**: {msg}\n')
  for key, values in (('xmls', xmls), ('logs', logs), ('outcomes', outcomes)):
    if values:
      with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as out_file:
        out_file.write(f'{key}<<EOF\n' + '\n'.join(values) + '\nEOF\n')
  return failed


if __name__ == '__main__':
  sys.exit(main())
