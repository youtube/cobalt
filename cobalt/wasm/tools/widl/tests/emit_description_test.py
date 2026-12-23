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
"""Direct unit tests for `widl.emit_description` (G9.1 to G9.3)."""

import json
import os
import sys
import unittest

sys.dont_write_bytecode = True

_TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
_TOOLS_DIR = os.path.dirname(os.path.dirname(_TESTS_DIR))
for _p in (_TOOLS_DIR, _TESTS_DIR):
  if _p not in sys.path:
    sys.path.insert(0, _p)

# Reason: sys.path must be configured before importing local test/widl modules.
# pylint: disable=wrong-import-position
import testing_util
from widl import emit_description
# pylint: enable=wrong-import-position


class EmitDescriptionTest(unittest.TestCase):
  """Tests for `binding_description.json` data and line-oriented formatting."""

  def test_version_order_omission_and_raw_header_g9_1_g9_2_e3_1(self):
    files = {
        'runtime.widl':
            ('interface runtime {\n'
             'const uint32_t ABI_VERSION_MAJOR = 1;\n'
             'const uint32_t ABI_VERSION_MINOR = 0;\n'
             'const uint32_t MAX_CALLBACK_PARAMS = 5;\n'
             'MODULE_IMPORT bool take(uint32_t dst, uint32_t size,\n'
             '                        uint32_t capacity);\n'
             '}\n'),
        'empty.widl':
            'interface empty {}\n',
        'types_only.widl': ('#include "runtime.widl"\n'
                            'interface types_only {\n'
                            'const uint32_t K = 4;\n'
                            'struct Point { int32_t x; int32_t y; };\n'
                            '}\n'),
        'exports_only.widl': ('#include "types_only.widl"\n'
                              'interface exports_only {\n'
                              'MODULE_EXPORT void tick(types_only::Point p);\n'
                              '}\n'),
        'both.widl': ('#include "runtime.widl"\n'
                      'interface both {\n'
                      'MODULE_IMPORT int64_t read_str(string s);\n'
                      'MODULE_EXPORT double step(int32_t a, float b);\n'
                      '}\n'),
    }
    mod, rep = testing_util.analyze_files(
        files,
        order=[
            'runtime.widl',
            'empty.widl',
            'types_only.widl',
            'both.widl',
            'exports_only.widl',
        ])
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])

    raw_text = emit_description.text(mod, 'custom/gen')
    self.assertTrue(raw_text.endswith('\n'))
    self.assertFalse(raw_text.endswith('\n\n'))
    self.assertNotIn('//', raw_text)
    self.assertNotIn('/*', raw_text)

    parsed = json.loads(raw_text)
    self.assertEqual(parsed, emit_description.description(mod, 'custom/gen'))
    self.assertEqual(parsed['version'], 1)
    # `empty` and `types_only` have neither imports nor exports (E3.1), and the
    # remaining interfaces preserve IDL file processing order (`both` before
    # `exports_only`).
    self.assertEqual([i['name'] for i in parsed['interfaces']],
                     ['runtime', 'both', 'exports_only'])

    rt_entry, both_entry, exp_entry = parsed['interfaces']
    self.assertEqual(
        rt_entry, {
            'name': 'runtime',
            'namespace': 'cobalt_runtime',
            'raw_header': 'custom/gen/runtime_raw.h',
            'imports': [{
                'name': 'take',
                'raw_function': 'cobalt_runtime_take',
                'params': ['i32', 'i32', 'i32'],
                'results': ['i32'],
                'raw_params': ['dst', 'size', 'capacity'],
            }],
            'exports': [],
        })
    self.assertEqual(
        both_entry, {
            'name':
                'both',
            'namespace':
                'cobalt_both',
            'raw_header':
                'custom/gen/both_raw.h',
            'imports': [{
                'name': 'read_str',
                'raw_function': 'cobalt_both_read_str',
                'params': ['i32', 'i32'],
                'results': ['i64'],
                'raw_params': ['s', 's_len'],
            }],
            'exports': [{
                'name': 'cobalt_both_step',
                'raw_function': 'cobalt_both_step',
                'params': ['i32', 'f32'],
                'results': ['f64'],
                'raw_params': ['a', 'b'],
            }],
        })
    self.assertEqual(
        exp_entry, {
            'name':
                'exports_only',
            'namespace':
                'cobalt_exports_only',
            'raw_header':
                'custom/gen/exports_only_raw.h',
            'imports': [],
            'exports': [{
                'name': 'cobalt_exports_only_tick',
                'raw_function': 'cobalt_exports_only_tick',
                'params': ['i32'],
                'results': [],
                'raw_params': ['payload_size'],
            }],
        })

  def test_one_function_per_line_layout_g9_3(self):
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'MODULE_IMPORT void imp_a(uint32_t x);\n'
           'MODULE_IMPORT bool imp_b();\n'
           'MODULE_EXPORT void exp_a();\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    out = emit_description.text(mod, 'cobalt/wasm/gen/host')
    lines = out.splitlines()

    fn_lines = [line for line in lines if line.startswith('        {')]
    # runtime: 1 import + 2 exports; demo: 2 imports + 1 export = 6 lines.
    self.assertEqual(len(fn_lines), 6)
    for line in fn_lines:
      entry = json.loads(line.rstrip(','))
      self.assertEqual(
          list(entry.keys()),
          ['name', 'raw_function', 'params', 'results', 'raw_params'])

  def test_raw_params_of_strings_arrays_and_payloads(self):
    mod, rep = testing_util.analyze_idl(testing_util.BASIC_IDL)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    lines = emit_description.text(mod, 'cobalt/wasm/gen/host').split('\n')
    # A string is `<name>`, `<name>_len`; an array `<name>`, `<name>_count`
    # (R16.28); `T*` and a callback are one value.
    self.assertIn(
        '        {"name": "load", "raw_function": "cobalt_demo_load", '
        '"params": ["i32", "i32", "i32", "i32", "i32", "i32", "i32", "i32", '
        '"i32"], "results": ["i32"], "raw_params": ["url", "url_len", '
        '"data", "data_count", "out", "buffer", "buffer_count", "s", "cb"]},',
        lines)
    self.assertIn(
        '        {"name": "stop", "raw_function": "cobalt_demo_stop", '
        '"params": [], "results": [], "raw_params": []}', lines)
    # An export with a payload has one parameter; its Wasm name is whole.
    self.assertIn(
        '        {"name": "cobalt_demo_on_event", '
        '"raw_function": "cobalt_demo_on_event", "params": ["i32"], '
        '"results": ["i32"], "raw_params": ["payload_size"]},', lines)

  def test_zoo_and_wide_descriptions(self):
    zoo_mod, _ = testing_util.analyze_zoo()
    zoo_text = emit_description.text(zoo_mod, 'cobalt/wasm/gen/host')
    zoo_data = json.loads(zoo_text)
    # `shapes` has types and a callback type, but no imports or exports.
    self.assertEqual([i['name'] for i in zoo_data['interfaces']],
                     ['runtime', 'zoo'])
    zoo_if = zoo_data['interfaces'][1]
    self.assertEqual(zoo_if['raw_header'], 'cobalt/wasm/gen/host/zoo_raw.h')
    self.assertEqual(len(zoo_if['imports']), 12)
    self.assertEqual(len(zoo_if['exports']), 9)

    wide_mod, _ = testing_util.analyze_wide()
    wide_data = json.loads(
        emit_description.text(wide_mod, 'cobalt/wasm/gen/host'))
    self.assertEqual([i['name'] for i in wide_data['interfaces']],
                     ['runtime', 'wide'])
    wide_if = wide_data['interfaces'][1]
    self.assertEqual([f['name'] for f in wide_if['imports']], ['put', 'get'])
    self.assertEqual([f['name'] for f in wide_if['exports']], [
        'cobalt_wide_on_wide', 'cobalt_wide_on_plain', 'cobalt_wide_on_scalars'
    ])

  def test_description_json_has_no_license_or_comment(self):
    mod, rep = testing_util.analyze_idl(testing_util.BASIC_IDL)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    out = emit_description.text(mod, 'cobalt/wasm/gen/host')
    self.assertTrue(out.startswith('{\n  "version": 1,\n'))
    for forbidden in ('//', '/*', '#', 'Copyright', 'Licensed', 'Generated',
                      'regen.py'):
      self.assertNotIn(forbidden, out)
    # Valid strict JSON with no comment wrapper.
    self.assertEqual(json.loads(out)['version'], 1)


if __name__ == '__main__':
  unittest.main()
