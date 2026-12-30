#!/usr/bin/env python3
# Copyright 2026 The Cobalt Authors. All Rights Reserved.
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.
"""Determines via gn analyze whether changed files affect a platform build."""

import argparse
import json
from pathlib import Path
import subprocess

_INFRA_PREFIXES = (
    '.github/',
    '.gn',
    'DEPS',
    'build/',
    'build_overrides/',
    'testing/',
    'docker-compose.yaml',
    'cobalt/build/',
    'cobalt/docker/',
    'cobalt/tools/',
    'starboard/build/',
)


def _resolve_targets(out_dir: str, targets: list[str]) -> list[str]:
  clean = [target for target in targets if target and target != 'null']
  bare = {
      target for target in clean
      if target != 'all' and not target.startswith('//') and ':' not in target
  }
  by_name: dict[str, list[str]] = {}
  if bare:
    ls_out = subprocess.check_output(
        ['gn', 'ls', out_dir, '--default-toolchain'], text=True)
    for raw in ls_out.splitlines():
      label = raw.strip()
      if not label.startswith('//') or ':' not in label:
        continue
      name = label.rsplit(':', 1)[1]
      if name in bare:
        by_name.setdefault(name, []).append(label)
  resolved: list[str] = []
  for target in clean:
    if target == 'all' or target.startswith('//'):
      resolved.append(target)
    elif ':' in target:
      resolved.append(f'//{target}')
    elif target in by_name:
      resolved.extend(by_name[target])
    else:
      raise RuntimeError(f'Target not found in default toolchain: {target}')
  return list(dict.fromkeys(resolved))


def should_skip(out_dir: str, files: list[str], targets: list[str]) -> bool:
  if not files or any(f.startswith(_INFRA_PREFIXES) for f in files):
    return False
  clean_targets = _resolve_targets(out_dir, targets)
  in_file = Path(out_dir) / 'analyze_in.json'
  out_file = Path(out_dir) / 'analyze_out.json'
  in_file.write_text(
      json.dumps({
          'files': [f if f.startswith('//') else f'//{f}' for f in files],
          'additional_compile_targets': clean_targets,
          'test_targets': [],
      }),
      encoding='utf-8')
  subprocess.check_call(['gn', 'analyze', out_dir, in_file, out_file])
  result = json.loads(out_file.read_text(encoding='utf-8'))
  if 'error' in result:
    raise RuntimeError(result['error'])
  return result.get('status') == 'No dependency'


def main():
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument(
      '--out-dir',
      required=True,
      help='Path to GN output directory for live gn analyze.')
  parser.add_argument('--changed-files', required=True)
  parser.add_argument('--targets', default='[]')
  args = parser.parse_args()

  files = Path(args.changed_files).read_text(encoding='utf-8').split()
  targets = json.loads(args.targets)
  skip = should_skip(args.out_dir, files, targets)
  print('true' if skip else 'false')


if __name__ == '__main__':
  main()
