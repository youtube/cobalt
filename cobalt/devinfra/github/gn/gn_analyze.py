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
"""Runs fail-fast impact analysis using gn analyze and fast-path patterns."""

import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
from typing import Dict, Iterator, List, Optional, Sequence, Set

_HEADER_RE = re.compile(r'\.(h|hh|hpp|inc|inl|def)$')
_SOURCE_GLOBS = (
    '*.c',
    '*.cc',
    '*.cpp',
    '*.cxx',
    '*.m',
    '*.mm',
    '*.h',
    '*.hh',
    '*.hpp',
    '*.inc',
    '*.inl',
    '*.def',
)


def _gn_label(item: str) -> str:
  return item if item.startswith('//') else f'//{item}'


def _pick_label(candidates: Sequence[str], short_name: str) -> str:
  exact = [c for c in candidates if c.endswith(f':{short_name}')]
  return min(exact or candidates, key=lambda s: (len(s), s))


def _iter_ninja_lines(path: Path) -> Iterator[str]:
  buf: List[str] = []
  with path.open(encoding='utf-8', errors='replace') as handle:
    for raw in handle:
      stripped = raw.rstrip('\r\n')
      if stripped.endswith('$'):
        buf.append(stripped[:-1])
        continue
      if buf:
        buf.append(stripped)
        yield ''.join(buf)
        buf.clear()
      else:
        yield stripped
  if buf:
    yield ''.join(buf)


def resolve_targets(out_dir: Path, targets: Sequence[str]) -> Dict[str, str]:
  """Resolves GN labels and Ninja short target names via build.ninja."""
  rhs_to_labels: Dict[str, List[str]] = {}
  short_aliases: Dict[str, List[str]] = {}
  by_target_name: Dict[str, List[str]] = {}
  subninjas: List[Path] = []

  for line in _iter_ninja_lines(out_dir / 'build.ninja'):
    if line.startswith('subninja '):
      sub = line[9:].strip()
      if sub.endswith('toolchain.ninja'):
        subninjas.append(out_dir / sub)
      continue
    if not line.startswith('build ') or ': phony ' not in line:
      continue
    lhs, rhs = line[6:].split(': phony ', 1)
    lhs = lhs.split('|', 1)[0].strip()
    rhs_tokens = rhs.split('|', 1)[0].split()
    if '$:' in lhs:
      label = '//' + lhs.replace('$:', ':')
      for tok in rhs_tokens:
        rhs_to_labels.setdefault(tok, []).append(label)
      by_target_name.setdefault(label.rsplit(':', 1)[1], []).append(label)
    else:
      short_aliases[lhs] = rhs_tokens

  resolved: Dict[str, str] = {}
  unresolved: List[str] = []
  for item in targets:
    if ':' in item:
      resolved[item] = _gn_label(item)
      continue
    cands: List[str] = []
    for tok in short_aliases.get(item, ()):
      cands.extend(rhs_to_labels.get(tok, ()))
    if not cands:
      cands = (rhs_to_labels.get(item, []) + rhs_to_labels.get(f'./{item}', []))
    if cands:
      resolved[item] = _pick_label(cands, item)
    else:
      unresolved.append(item)

  if unresolved:
    want = set(unresolved) | {f'./{t}' for t in unresolved}
    output_groups: Dict[str, Set[str]] = {}
    phony_deps: Dict[str, Set[str]] = {}
    for sub_path in subninjas:
      if not sub_path.is_file():
        continue
      for line in _iter_ninja_lines(sub_path):
        if not line.startswith('build '):
          continue
        head, sep, tail = line[6:].partition(': ')
        if not sep:
          continue
        outs = head.split('|', 1)[0].split()
        tail = tail.lstrip()
        if tail.startswith('phony '):
          deps = set(tail[6:].split('|', 1)[0].split())
          if deps & want:
            for out in outs:
              if out in rhs_to_labels:
                phony_deps[out] = deps
        else:
          outs_set = set(outs)
          for out in outs_set & want:
            output_groups.setdefault(out, set()).update(outs_set)

    for item in unresolved:
      group = output_groups.get(item) or output_groups.get(f'./{item}')
      if group:
        item_variants = {item, f'./{item}'}
        cands = [
            lbl for out, deps in phony_deps.items()
            if (deps & item_variants) and deps <= group
            for lbl in rhs_to_labels[out]
        ]
        if cands:
          resolved[item] = _pick_label(cands, item)
          continue
      by_name = by_target_name.get(item, [])
      if len(by_name) == 1:
        resolved[item] = by_name[0]
        continue
      raise ValueError(f'Unable to resolve Ninja target {item!r} in {out_dir}')

  return resolved


def expand_headers(changed_files: Sequence[str]) -> List[str]:
  """Appends repository source files directly including modified headers."""
  expanded = list(changed_files)
  for header in changed_files:
    if not _HEADER_RE.search(header):
      continue
    proc = subprocess.run(
        ['git', 'grep', '-lF', f'"{header}"', '--', *_SOURCE_GLOBS],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode not in (0, 1):
      raise subprocess.CalledProcessError(
          proc.returncode, proc.args, output=proc.stdout, stderr=proc.stderr)
    expanded.extend(line for line in proc.stdout.splitlines() if line.strip())
  return expanded


def _matches_always_run(files: Sequence[str], always_run: str) -> bool:
  pattern = re.sub(r'\s+', '', always_run) if always_run else ''
  if not pattern:
    return False
  regex = re.compile(pattern)
  return any(regex.search(f) for f in files)


def run_gn_analyze(out_dir: Path, payload: Dict[str, List[str]],
                   gn_bin: str) -> bool:
  """Writes analyze_in.json, runs gn analyze, and returns affected status."""
  in_path = out_dir / 'analyze_in.json'
  out_path = out_dir / 'analyze_out.json'
  in_path.write_text(json.dumps(payload, indent=2), encoding='utf-8')
  subprocess.run(
      [gn_bin, 'analyze',
       str(out_dir),
       str(in_path),
       str(out_path)],
      check=True,
  )
  result = json.loads(out_path.read_text(encoding='utf-8'))
  if result.get('error') is not None or result.get('invalid_targets'):
    raise ValueError(f'gn analyze error: {json.dumps(result)}')
  status = result.get('status')
  if status == 'No dependency':
    return False
  if status in ('Found dependency', 'Found dependency (all)'):
    return True
  raise ValueError(f'Unexpected gn analyze status: {status!r}')


def main(argv: Optional[Sequence[str]] = None) -> int:
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument('--out-dir', required=True, type=Path)
  parser.add_argument('--changed-files', required=True, type=Path)
  parser.add_argument('--targets', required=True)
  parser.add_argument('--test-targets-json', default='')
  parser.add_argument('--always-run', default='')
  parser.add_argument('--gn-bin', default='gn')
  args = parser.parse_args(argv)

  changed_files = [
      line.strip()
      for line in args.changed_files.read_text(encoding='utf-8').splitlines()
      if line.strip()
  ]
  if _matches_always_run(changed_files, args.always_run):
    print('true')
    return 0

  expanded_files = expand_headers(changed_files)
  if _matches_always_run(expanded_files, args.always_run):
    print('true')
    return 0

  compile_names = [t.strip() for t in json.loads(args.targets) if t.strip()]
  test_names: List[str] = []
  if args.test_targets_json:
    tt_data = json.loads(
        Path(args.test_targets_json).read_text(encoding='utf-8'))
    test_names = [
        e['target'].strip() for e in tt_data if isinstance(e, dict) and
        isinstance(e.get('target'), str) and e['target'].strip()
    ]
  if not compile_names and not test_names:
    raise ValueError('At least one compile or test target is required')

  resolved = resolve_targets(args.out_dir, [*compile_names, *test_names])
  payload = {
      'files':
          sorted({_gn_label(f) for f in expanded_files}),
      'test_targets':
          sorted({resolved[t] for t in test_names}),
      'additional_compile_targets':
          sorted({resolved[t] for t in compile_names}),
  }
  affected = run_gn_analyze(args.out_dir, payload, args.gn_bin)
  print('true' if affected else 'false')
  return 0


if __name__ == '__main__':
  sys.exit(main())
