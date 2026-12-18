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
"""Fast CI guardrail for GN target severance and shipped binary-size metrics.

Designed to piggyback on an already-built `gold` output directory right next to
`Run API Leak Detector` in `.github/workflows/main.yaml` (~3-5s overhead, zero
extra checkout or `gn gen`).
"""

import argparse
import fnmatch
import json
import os
import struct
import subprocess
import sys

ELF_MAGIC = b'\x7fELF'
TRACKED_ELF_SECTIONS = ('.text', '.rodata', '.got', '.rel.dyn', '.rela.dyn')

PLATFORM_SPECS = {
    'rdk': {
        'gn_root':
            '//cobalt:cobalt',
        'elf':
            'libcobalt.so',
        'artifacts': (
            ('libcobalt.lz4', 'app/cobalt/lib/libcobalt.lz4'),
            ('libcobalt.zst', 'app/cobalt/lib/libcobalt.zst'),
            ('libcobalt.so', 'libcobalt.so'),
            ('cobalt_shell.pak', 'cobalt_shell.pak'),
            ('icudtl.dat', 'icudtl.dat'),
        ),
    },
    'android': {
        'gn_root':
            '//cobalt/android:libchrobalt',
        'elf':
            'libchrobalt.so',
        'artifacts': (
            ('Cobalt.apk', 'apks/Cobalt.apk'),
            ('libchrobalt.so', 'libchrobalt.so'),
            ('cobalt_shell.pak', 'cobalt_shell.pak'),
            ('icudtl.dat', 'icudtl.dat'),
        ),
    },
}


def resolve_platform_family(platform):
  """Maps a CI matrix platform name to 'rdk' or 'android' (or None)."""
  if 'rdk' in platform:
    return 'rdk'
  if platform.startswith('android'):
    return 'android'
  return None


def parse_elf_section_sizes(elf_path, wanted_sections=TRACKED_ELF_SECTIONS):
  """Parses ELF32/ELF64 section headers in pure Python for byte sizes."""
  if not os.path.isfile(elf_path):
    return {}
  wanted = set(wanted_sections)
  with open(elf_path, 'rb') as handle:
    header = handle.read(64)
    if len(header) < 52 or header[:4] != ELF_MAGIC:
      return {}
    elf_class = header[4]
    elf_data = header[5]
    endian = '<' if elf_data == 1 else '>'
    if elf_class == 1:  # ELF32
      shoff, = struct.unpack(endian + 'I', header[32:36])
      shentsize, shnum, shstrndx = struct.unpack(endian + 'HHH', header[46:52])
      sh_fmt = endian + 'IIIIIIIIII'
      name_idx, size_idx, off_idx = 0, 5, 4
    elif elf_class == 2:  # ELF64
      shoff, = struct.unpack(endian + 'Q', header[40:48])
      shentsize, shnum, shstrndx = struct.unpack(endian + 'HHH', header[58:64])
      sh_fmt = endian + 'IIQQQQIIQQ'
      name_idx, size_idx, off_idx = 0, 5, 4
    else:
      return {}

    if not shoff or not shnum or shstrndx >= shnum:
      return {}

    handle.seek(shoff)
    sh_table = handle.read(shentsize * shnum)
    if len(sh_table) < shentsize * shnum:
      return {}

    entries = []
    for idx in range(shnum):
      start = idx * shentsize
      entries.append(
          struct.unpack(sh_fmt,
                        sh_table[start:start + struct.calcsize(sh_fmt)]))

    strtab_entry = entries[shstrndx]
    handle.seek(strtab_entry[off_idx])
    shstrtab = handle.read(strtab_entry[size_idx])

  sizes = {}
  for entry in entries:
    name_offset = entry[name_idx]
    if name_offset >= len(shstrtab):
      continue
    end = shstrtab.find(b'\x00', name_offset)
    if end == -1:
      end = len(shstrtab)
    sec_name = shstrtab[name_offset:end].decode('utf-8', errors='replace')
    if sec_name in wanted:
      sizes[sec_name] = entry[size_idx]
  return sizes


def is_gn_path_clean(gn_path_stdout):
  """Returns True when `gn path` reports zero non-data dependency paths."""
  return 'No non-data paths found' in gn_path_stdout


def _run_gn(cmd, cwd):
  """Executes a `gn` command and returns CompletedProcess."""
  return subprocess.run(
      cmd, cwd=cwd, text=True, capture_output=True, check=False)


def parse_gn_deps_all(gn_desc_stdout):
  """Extracts normalized target labels from `gn desc ... deps --all`."""
  targets = set()
  for raw_line in gn_desc_stdout.splitlines():
    line = raw_line.strip()
    if not line.startswith('//'):
      continue
    # Strip optional toolchain suffix such as `(//build/toolchain/...)`.
    label = line.split('(', 1)[0].strip()
    if label:
      targets.add(label)
  return targets


def match_target_pattern(pattern, deps_set):
  """Returns sorted targets in `deps_set` matching an exact or glob pattern."""
  if '*' in pattern:
    return sorted(
        target for target in deps_set if fnmatch.fnmatchcase(target, pattern))
  return [pattern] if pattern in deps_set else []


def check_gn_guardrails(out_dir, family, guardrails, cwd, runner=_run_gn):
  """Checks severed GN targets in a single `gn desc` pass (~3-4s total).

  Only invokes `gn path` for targets that fail the single-pass `deps --all`
  check so passing builds avoid repeated GN graph reloads.

  Returns:
    List of result dicts with keys: target, status ('CLEAN'|'PRESENT'),
    matched_targets, path_excerpt, reason.
  """
  gn_root = PLATFORM_SPECS[family]['gn_root']
  desc_res = runner(['gn', 'desc', out_dir, gn_root, 'deps', '--all'], cwd)
  if desc_res.returncode != 0:
    raise RuntimeError(f'gn desc failed ({desc_res.returncode}): '
                       f'{desc_res.stderr or desc_res.stdout}')
  deps_set = parse_gn_deps_all(desc_res.stdout)

  results = []
  for entry in guardrails:
    platforms = entry.get('platforms', ())
    if family not in platforms:
      continue
    pattern = entry['target']
    matched = match_target_pattern(pattern, deps_set)
    if not matched:
      results.append({
          'target': pattern,
          'status': 'CLEAN',
          'matched_targets': [],
          'path_excerpt': '',
          'reason': entry.get('reason', ''),
      })
      continue

    violations = []
    excerpt_lines = []
    for target in matched:
      res = runner(['gn', 'path', out_dir, gn_root, target], cwd)
      if not is_gn_path_clean(res.stdout):
        violations.append(target)
        lines = (res.stdout or res.stderr).strip().splitlines()[:10]
        excerpt_lines.extend(lines)
    results.append({
        'target': pattern,
        'status': 'PRESENT' if violations else 'CLEAN',
        'matched_targets': violations,
        'path_excerpt': '\n'.join(excerpt_lines),
        'reason': entry.get('reason', ''),
    })
  return results


def measure_artifacts(out_dir, family):
  """Measures shipped artifact sizes and ELF section sizes in `out_dir`."""
  spec = PLATFORM_SPECS[family]
  artifacts = {}
  for label, rel_path in spec['artifacts']:
    full_path = os.path.join(out_dir, rel_path)
    if os.path.isfile(full_path):
      artifacts[label] = os.path.getsize(full_path)
  elf_sections = parse_elf_section_sizes(os.path.join(out_dir, spec['elf']))
  return {
      'artifacts': artifacts,
      'elf_sections': elf_sections,
  }


def format_bytes(num_bytes):
  """Formats byte counts into a compact human-readable string."""
  abs_val = abs(num_bytes)
  if abs_val >= 1024 * 1024:
    return f'{num_bytes / (1024 * 1024):.2f} MiB'
  if abs_val >= 1024:
    return f'{num_bytes / 1024:.1f} KiB'
  return f'{num_bytes} B'


def format_delta(current, baseline):
  """Formats signed byte delta against baseline, or 'n/a' when absent."""
  if baseline is None:
    return 'n/a'
  delta = current - baseline
  sign = '+' if delta > 0 else ''
  return f'{sign}{delta:,} B ({sign}{format_bytes(delta)})'


def build_markdown_summary(platform,
                           family,
                           measurements,
                           guardrail_results,
                           baseline=None):
  """Builds a concise Markdown summary suitable for GITHUB_STEP_SUMMARY."""
  base_artifacts = (baseline or {}).get('artifacts', {})
  base_sections = (baseline or {}).get('elf_sections', {})
  lines = [
      f'### Binary Size & GN Path Guardrail (`{platform}`)',
      '',
      '#### Shipped Artifacts & ELF Sections',
      '| Metric | Size (Bytes) | Human | Delta vs Baseline |',
      '|---|---:|---:|---:|',
  ]
  for name, size in measurements.get('artifacts', {}).items():
    lines.append(f'| `{name}` | {size:,} | {format_bytes(size)} | '
                 f'{format_delta(size, base_artifacts.get(name))} |')
  for sec, size in measurements.get('elf_sections', {}).items():
    lines.append(f'| ELF `{sec}` | {size:,} | {format_bytes(size)} | '
                 f'{format_delta(size, base_sections.get(sec))} |')

  lines.extend([
      '',
      f'#### Severed GN Target Guardrails (`{family}`)',
      '| Target | Status | Reason |',
      '|---|---|---|',
  ])
  for item in guardrail_results:
    badge = 'PASS (0 paths)' if item['status'] == 'CLEAN' else 'FAIL (PRESENT)'
    lines.append(f"| `{item['target']}` | {badge} | {item['reason']} |")
  lines.append('')
  return '\n'.join(lines)


def main(argv=None):
  """CLI entry point."""
  parser = argparse.ArgumentParser(
      description='Check Cobalt severed GN guardrails and measure gold sizes.')
  parser.add_argument('--out-dir', required=True, help='Path to GN out dir.')
  parser.add_argument('--platform', required=True, help='CI matrix platform.')
  parser.add_argument('--manifest', required=True, help='Guardrails JSON path.')
  parser.add_argument(
      '--src-dir',
      default='.',
      help='Repository root for running `gn` commands.',
  )
  parser.add_argument(
      '--baseline-json',
      default='',
      help='Optional baseline report JSON for size delta calculation.',
  )
  parser.add_argument(
      '--json-output',
      default='',
      help='Optional path to write structured JSON size/guardrail report.',
  )
  parser.add_argument(
      '--summary-file',
      default='',
      help='Optional Markdown summary path (e.g. GITHUB_STEP_SUMMARY).',
  )
  parser.add_argument(
      '--strict',
      action='store_true',
      help='Exit non-zero if any severed GN target is re-introduced.',
  )
  args = parser.parse_args(argv)

  family = resolve_platform_family(args.platform)
  if not family:
    print(f'Skipping binary-size guardrail for platform {args.platform}.')
    return 0

  with open(args.manifest, encoding='utf-8') as handle:
    manifest_data = json.load(handle)

  baseline = None
  if args.baseline_json and os.path.isfile(args.baseline_json):
    with open(args.baseline_json, encoding='utf-8') as handle:
      baseline = json.load(handle)
  elif args.platform in manifest_data.get('baselines', {}):
    baseline = manifest_data['baselines'][args.platform]

  out_dir_abs = os.path.abspath(args.out_dir)
  src_dir_abs = os.path.abspath(args.src_dir)
  rel_out_dir = os.path.relpath(out_dir_abs, src_dir_abs)

  measurements = measure_artifacts(out_dir_abs, family)
  guardrail_results = check_gn_guardrails(
      rel_out_dir,
      family,
      manifest_data.get('guardrails', []),
      cwd=src_dir_abs,
  )

  summary = build_markdown_summary(
      args.platform, family, measurements, guardrail_results, baseline=baseline)
  print(summary)

  violations = [r for r in guardrail_results if r['status'] != 'CLEAN']
  for item in violations:
    print(f"::error::Severed target {item['target']} is reachable again:\n"
          f"{item['path_excerpt']}")

  if args.summary_file:
    with open(args.summary_file, 'a', encoding='utf-8') as handle:
      handle.write(summary + '\n')

  if args.json_output:
    report = {
        'platform': args.platform,
        'family': family,
        'artifacts': measurements['artifacts'],
        'elf_sections': measurements['elf_sections'],
        'guardrails': guardrail_results,
    }
    with open(args.json_output, 'w', encoding='utf-8') as handle:
      json.dump(report, handle, indent=2, sort_keys=True)
      handle.write('\n')

  if violations and args.strict:
    return 1
  return 0


if __name__ == '__main__':
  sys.exit(main())
