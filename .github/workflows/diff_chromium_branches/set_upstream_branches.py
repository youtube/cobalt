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
"""Selects upstream Chromium branch objects for diff_chromium_branches.yaml."""

import json
import os
import pathlib

_CONFIG_PATH = (
    pathlib.Path(__file__).resolve().parents[2] / 'config' /
    'chromium_diffing.json')


def select_upstream_branches(config: dict, upstream_branches: str,
                             pr_labels: str) -> str:
  """Returns compact JSON of matching stable branches, or '' if none match."""
  if upstream_branches:
    milestones = {
        milestone.strip() for milestone in upstream_branches.split(',')
    }
  else:
    prefix = config['diff_label_prefix']
    milestones = {
        label['name'][len(prefix):]
        for label in json.loads(pr_labels)
        if label['name'].startswith(prefix)
    }
  selected = [
      branch for branch in config['stable_branches']
      if branch['milestone'] in milestones
  ]
  return (json.dumps(selected, separators=(',', ':'), ensure_ascii=False)
          if selected else '')


def main() -> None:
  """Resolves upstream branches from env and writes to GITHUB_OUTPUT."""
  config = json.loads(_CONFIG_PATH.read_text(encoding='utf-8'))
  result = select_upstream_branches(
      config,
      os.environ['UPSTREAM_BRANCHES'],
      os.environ['PR_LABELS'],
  )
  line = f'upstream_branches={result}'
  print(line)
  with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as output_file:
    output_file.write(f'{line}\n')


if __name__ == '__main__':
  main()
