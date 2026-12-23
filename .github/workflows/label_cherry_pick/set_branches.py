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
"""Resolves target cherry-pick branches for label-cherry-pick.yaml."""

import json
import os
import subprocess

# This list must contain all cherry-pick destinations as file is used for all
# branches.
_BRANCHES = (
    'main',
    '26.eap',
    '26.android',
    '25.lts.1+',
    '24.lts.1+',
    '23.lts.1+',
    '22.lts.1+',
    '21.lts.1+',
    '20.lts.1+',
    '19.lts.1+',
    'rc_11',
    'COBALT_9',
)


def filter_branches(labels: str, base_ref: str) -> list[str]:
  """Returns matching branches excluding base_ref (literal substring match)."""
  return [
      branch for branch in _BRANCHES
      if branch != base_ref and f'cp-{branch}' in labels
  ]


def main() -> None:
  """Computes target_branch JSON array and appends it to GITHUB_OUTPUT."""
  if os.environ['EVENT_ACTION'] == 'closed':
    labels = subprocess.check_output(
        [
            'gh',
            'pr',
            'view',
            os.environ['PR_NUMBER'],
            '--repo',
            os.environ['GITHUB_REPOSITORY'],
            '--json',
            'labels',
            '--jq',
            '.labels[].name',
        ],
        encoding='utf-8',
    )
  else:
    labels = os.environ['LABEL_NAME']
  branches = filter_branches(labels, os.environ['BASE_REF'])
  encoded = json.dumps(branches, separators=(',', ':'))
  with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as output_file:
    output_file.write(f'target_branch={encoded}\n')


if __name__ == '__main__':
  main()
