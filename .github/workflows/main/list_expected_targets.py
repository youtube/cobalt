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
"""Lists expected test targets and shard counts for GitHub Actions output."""

import json
import os
import sys
from typing import Any, List, Mapping, Sequence, Tuple

_REPO_ROOT = os.path.abspath(
    os.path.join(os.path.dirname(__file__), '..', '..', '..'))
sys.path.append(_REPO_ROOT)

# pylint: disable=wrong-import-position
from cobalt.devinfra.github.test_filter import get_gtest_filter
# pylint: enable=wrong-import-position


def list_targets(
    expected_tests: Sequence[Mapping[str, Any]],
    browser_targets: Sequence[str],
    num_gtest_shards: int,
) -> List[Tuple[str, int, bool]]:
  """Expands expected test dicts and browser targets into target tuples."""
  targets: List[Tuple[str, int, bool]] = []
  for test in expected_tests:
    shards = test.get('shards')
    if shards is None:
      shards = 1
      if test['test_type'] in ('gtest', 'junit'):
        shards = num_gtest_shards
    targets.append((test['target'], shards, test['required']))
  for target in browser_targets:
    targets.append((target, 1, True))
  return targets


def main() -> int:
  """Filters expected targets and appends workflow outputs to GITHUB_OUTPUT."""
  env = os.environ
  expected_tests = json.loads(env['EXPECTED_TESTS_JSON'])
  num_gtest_shards = int(env['NUM_GTEST_SHARDS'])
  browser_targets = []
  if env['BROWSER_TEST_RESULT'] in ('success', 'failure'):
    browser_targets = json.loads(env['BROWSER_TEST_TARGETS_JSON'])

  lines: List[str] = []
  num_results = 0
  for target, shards, required in list_targets(expected_tests, browser_targets,
                                               num_gtest_shards):
    name = target.split(':', 1)[-1]
    if get_gtest_filter(env['FILTER_DIR'], name) == '-*':
      print(f'{name} was skipped due to test filter.')
      continue
    req_str = 'true' if required else 'false'
    lines.append(f'{name} {shards} {req_str}')
    num_results += shards

  with open(env['GITHUB_OUTPUT'], 'a', encoding='utf-8') as out:
    out.write(f'num_results={num_results}\n')
    if lines:
      out.write('targets<<EOF\n' + '\n'.join(lines) + '\nEOF\n')
  return 0


if __name__ == '__main__':
  sys.exit(main())
