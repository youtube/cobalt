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
"""Unit tests for check_size_guardrails.py."""

import os
import struct
import subprocess
import tempfile
import unittest

from cobalt.tools.binary_size import check_size_guardrails as csg


def _build_minimal_elf64(sections):
  """Builds a tiny valid ELF64 binary with the requested (name, size) table."""
  shstrtab = bytearray(b'\x00')
  name_offsets = []
  for name, _ in sections:
    name_offsets.append(len(shstrtab))
    shstrtab.extend(name.encode('utf-8') + b'\x00')
  shstr_name_off = len(shstrtab)
  shstrtab.extend(b'.shstrtab\x00')

  # ELF64 header (64B) + shstrtab + section headers (64B each).
  shstr_offset = 64
  shoff = shstr_offset + len(shstrtab)
  shnum = len(sections) + 2  # NULL + sections + .shstrtab
  shstrndx = shnum - 1

  e_ident = b'\x7fELF\x02\x01\x01' + b'\x00' * 9
  elf_header = e_ident + struct.pack(
      '<HHIQQQIHHHHHH',
      3,  # ET_DYN
      183,  # EM_AARCH64
      1,
      0,
      0,
      shoff,
      0,
      64,
      0,
      0,
      64,
      shnum,
      shstrndx,
  )

  sh_entries = [b'\x00' * 64]
  for (name, size), n_off in zip(sections, name_offsets):
    del name
    sh_entries.append(
        struct.pack('<IIQQQQIIQQ', n_off, 1, 0, 0, 0, size, 0, 0, 1, 0))
  sh_entries.append(
      struct.pack(
          '<IIQQQQIIQQ',
          shstr_name_off,
          3,
          0,
          0,
          shstr_offset,
          len(shstrtab),
          0,
          0,
          1,
          0,
      ))
  return elf_header + bytes(shstrtab) + b''.join(sh_entries)


class CheckSizeGuardrailsTest(unittest.TestCase):
  """Tests GN glob guardrails, ELF parsing, and report formatting."""

  def test_parse_elf64_section_sizes(self):
    blob = _build_minimal_elf64([('.text', 4096), ('.got', 512), ('.bss', 99)])
    with tempfile.NamedTemporaryFile(delete=False) as handle:
      handle.write(blob)
      tmp_path = handle.name
    try:
      sizes = csg.parse_elf_section_sizes(tmp_path)
      self.assertEqual(sizes, {'.text': 4096, '.got': 512})
    finally:
      os.unlink(tmp_path)

  def test_check_gn_guardrails_single_pass_glob_and_violation(self):
    calls = []

    def fake_runner(cmd, cwd):
      del cwd
      calls.append(cmd)
      if cmd[1] == 'desc':
        return subprocess.CompletedProcess(
            cmd,
            0,
            stdout=(
                '//cobalt:common\n'
                '//services/webnn:webnn_service(//build/toolchain/linux:arm)\n'
            ),
            stderr='',
        )
      return subprocess.CompletedProcess(
          cmd,
          0,
          stdout='//cobalt:cobalt -> //services/webnn:webnn_service\n',
          stderr='',
      )

    guardrails = [
        {
            'target': '//third_party/rust/harfrust/*',
            'platforms': ['rdk'],
            'reason': 'HarfRust excluded',
        },
        {
            'target': '//services/webnn:webnn_service',
            'platforms': ['rdk'],
            'reason': 'WebNN excluded',
        },
    ]
    results = csg.check_gn_guardrails(
        'out/rdk_gold', 'rdk', guardrails, cwd='.', runner=fake_runner)
    self.assertEqual(results[0]['status'], 'CLEAN')
    self.assertEqual(results[1]['status'], 'PRESENT')
    self.assertEqual(results[1]['matched_targets'],
                     ['//services/webnn:webnn_service'])
    # Single gn desc call + 1 gn path diagnostic call only for the violation.
    self.assertEqual(len(calls), 2)
    self.assertEqual(calls[0][1], 'desc')
    self.assertEqual(calls[1][1], 'path')

  def test_format_delta_and_markdown_summary(self):
    measurements = {
        'artifacts': {
            'libcobalt.lz4': 45 * 1024 * 1024
        },
        'elf_sections': {
            '.got': 243268
        },
    }
    baseline = {
        'artifacts': {
            'libcobalt.lz4': 46 * 1024 * 1024
        },
        'elf_sections': {
            '.got': 243268
        },
    }
    summary = csg.build_markdown_summary(
        'evergreen-arm-hardfp-rdk',
        'rdk',
        measurements,
        [{
            'target': '//services/webnn:webnn_service',
            'status': 'CLEAN',
            'reason': 'WebNN excluded',
        }],
        baseline=baseline,
    )
    self.assertIn('libcobalt.lz4', summary)
    self.assertIn('-1.00 MiB', summary)
    self.assertIn('ELF `.got`', summary)
    self.assertIn('PASS (0 paths)', summary)


if __name__ == '__main__':
  unittest.main()
