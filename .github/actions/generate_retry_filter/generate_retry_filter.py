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
"""Generates retry test filters from JUnit XML test results."""

import argparse
import glob
import json
import os
import re
import shutil
import sys
from typing import Dict, List, Optional, Sequence
import xml.etree.ElementTree as ET

_REPO_ROOT = os.path.abspath(
    os.path.join(os.path.dirname(__file__), '..', '..', '..'))
sys.path.insert(0, _REPO_ROOT)

# pylint: disable-next=wrong-import-position
from cobalt.tools import junit_mini_parser

_SHARD_RE = re.compile(r'/shard_([0-9]+)/')


def build_filter(xml_files: List[str],
                 outcome: str) -> Optional[Dict[str, List[str]]]:
  """Builds a retry filter dict for the given JUnit XML files and outcome.

  Args:
    xml_files: JUnit XML file paths to parse and check for sibling .crash
      markers.
    outcome: Test step outcome string; only 'success' emits a skip-all filter
      when zero failing tests are found.

  Returns:
    A retry filter dict containing 'failing_tests' and 'tests_to_run' keys
    ({'failing_tests': ['*'], 'tests_to_run': []} when passing with
    outcome == 'success'), or None when a .crash marker exists, XML parsing
    fails, or outcome != 'success' with no identified failures.
  """
  if any(
      os.path.isfile(os.path.splitext(xml_file)[0] + '.crash')
      for xml_file in xml_files):
    return None

  try:
    failing = junit_mini_parser.find_failing_tests(xml_files)
  except (ET.ParseError, LookupError, ValueError, OSError) as exc:
    print(f'Failed to parse JUnit XML {xml_files}: {exc}', file=sys.stderr)
    return None

  tests = sorted({
      test_case['name']
      for file_tests in failing.values()
      for test_case in file_tests
  })
  if tests:
    return {'failing_tests': [], 'tests_to_run': tests}
  if outcome == 'success':
    return {'failing_tests': ['*'], 'tests_to_run': []}
  return None


def _write_filter(path: str, retry_filter: Optional[Dict[str,
                                                         List[str]]]) -> None:
  """Writes a retry filter JSON file when a filter payload is present."""
  if retry_filter is None:
    return
  print(f'{path}: {retry_filter}')
  with open(path, 'w', encoding='utf-8', newline='') as filter_file:
    filter_file.write(
        json.dumps(retry_filter, indent=2, ensure_ascii=False) + '\n')


def _generate_target_filters(target: str, outcome: str, results_dir: str,
                             filter_dir: str) -> None:
  """Generates per-shard and target-level retry filters for one target."""
  pattern = os.path.join(
      glob.escape(results_dir), '**', f'{glob.escape(target)}*.xml')
  xml_files = sorted(glob.glob(pattern, recursive=True))
  if not xml_files:
    return

  for xml_file in xml_files:
    shard = _SHARD_RE.search(xml_file)
    if shard:
      _write_filter(
          os.path.join(filter_dir, f'{target}_{shard.group(1)}_filter.json'),
          build_filter([xml_file], 'success'))

  # For sharded targets, only emit the target-level filter when the whole
  # target succeeded so crashed or missing shards still fall back to the
  # platform base filter on retry instead of another shard's tests_to_run list.
  if outcome == 'success' or not any(
      _SHARD_RE.search(path) for path in xml_files):
    _write_filter(
        os.path.join(filter_dir, f'{target}_filter.json'),
        build_filter(xml_files, outcome))


def generate_retry_filters(targets: str, results_dir: str,
                           filter_dir: str) -> None:
  """Generates retry filters for newline-separated '<target> <outcome>' pairs.

  Deletes and recreates `filter_dir`, then writes `{target}_{shard_id}_filter`
  and/or `{target}_filter` JSON files for each non-empty line in `targets`.

  Args:
    targets: Newline-separated '<target> <outcome>' lines.
    results_dir: Root directory searched recursively for `<target>*.xml`.
    filter_dir: Output directory recreated to hold generated filter JSON files.
  """
  if os.path.isdir(filter_dir) and not os.path.islink(filter_dir):
    shutil.rmtree(filter_dir)
  elif os.path.lexists(filter_dir):
    os.remove(filter_dir)
  os.makedirs(filter_dir)

  for raw_line in targets.split('\n'):
    line = raw_line.strip(' \t')
    if not line:
      continue
    parts = re.split(r'[ \t]+', line, maxsplit=1)
    _generate_target_filters(parts[0], parts[1] if len(parts) > 1 else '',
                             results_dir, filter_dir)


def main(argv: Optional[Sequence[str]] = None) -> int:
  """Parses CLI arguments and generates retry filter files."""
  parser = argparse.ArgumentParser(
      description='Generates retry test filters from JUnit XML test results.')
  parser.add_argument(
      '--targets',
      required=True,
      help='Newline-separated "<target> <outcome>" pairs.')
  parser.add_argument(
      '--results-dir', required=True, help='Directory containing test XMLs.')
  parser.add_argument(
      '--filter-dir', required=True, help='Output directory for filter JSONs.')
  args = parser.parse_args(argv)
  generate_retry_filters(args.targets, args.results_dir, args.filter_dir)
  return 0


if __name__ == '__main__':
  sys.exit(main())
