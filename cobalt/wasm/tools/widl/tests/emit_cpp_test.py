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
"""Direct unit tests for `widl.emit_cpp`."""

import os
import re
import struct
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
from widl import emit_common
from widl import emit_cpp
# pylint: enable=wrong-import-position


def _extract_includes(text):
  return [
      line[len('#include '):]
      for line in text.splitlines()
      if line.startswith('#include ')
  ]


def _extract_struct_fields(text, header_line, occurrence=0):
  """The fields of a struct of `text`: name -> declaration. `occurrence` is
    1 for the second struct that starts with `header_line`: the `guest::`
    struct of an indirect struct."""
  lines = text.splitlines()
  start = 0
  for _ in range(occurrence + 1):
    start = lines.index(header_line, start) + 1
  end = lines.index('};', start)
  fields = {}
  for line in lines[start:end]:
    stripped = line.strip()
    if not stripped or stripped.startswith('//'):
      continue
    assert stripped.endswith(';'), stripped
    name = stripped[:-1].rsplit(' ', 1)[1]
    fields[name] = stripped
  return fields


def _extract_header_fields(glue_text, header_name):
  """The members of the header of a payload: of the struct `header_name`,
    which the glue declares for an export or a callback type (R16.37)."""
  return _extract_struct_fields(glue_text, 'struct %s {' % header_name)


class CppFilesIncludesAndOrderTest(unittest.TestCase):
  """G6.3, G7.1 to G7.4, R16.39, R16.41: file sets, guards, includes, order."""

  def test_file_set_guards_and_empty_or_type_only_interfaces(self):
    files = {
        'runtime.widl': testing_util.runtime_text(),
        'empty.widl': 'interface empty {}\n',
        'types.widl': 'interface types { enum Kind { A = 0 }; }\n',
    }
    mod, rep = testing_util.analyze_files(files)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod, 'my/gen', 'my/core').files()

    self.assertEqual(
        sorted(cpp.keys()), [
            'runtime_host.h',
            'runtime_raw.h',
            'types_glue.cc',
            'types_host.h',
            'types_raw.h',
        ])
    self.assertIn('#ifndef MY_GEN_TYPES_HOST_H_', cpp['types_host.h'])
    self.assertIn('#define MY_GEN_TYPES_HOST_H_', cpp['types_host.h'])
    self.assertIn('#endif  // MY_GEN_TYPES_HOST_H_', cpp['types_host.h'])

    # `types` has no functions, so `types_raw.h` and `types_glue.cc` contain
    # only their first comment.
    self.assertNotIn('#ifndef', cpp['types_raw.h'])
    self.assertNotIn('#include', cpp['types_raw.h'])
    self.assertNotIn('#include', cpp['types_glue.cc'])
    self.assertNotIn('namespace', cpp['types_glue.cc'])

  def test_includes_ignore_strings_comments_and_member_names_g7_1(self):
    idl_no_fn = ('interface demo {\n'
                 'const string MSG = '
                 '"GuestValue Pair Payload memset base::span https://a//b";\n'
                 'const uint32_t Y = 1; // WasmEnv Pair Payload offsetof\n'
                 'struct IndirectStruct { string memset; string offsetof; };\n'
                 '}\n')
    mod1, rep1 = testing_util.analyze_idl(idl_no_fn)
    self.assertIsNotNone(mod1, [d.format() for d in rep1.diagnostics])
    cpp1 = emit_cpp.CppEmitter(mod1, 'g/dir', 'c/dir').files()
    # The `guest::` struct of an indirect struct is in the host header, with
    # the checks of its layout (`offsetof`) and the types of `guest.h`.
    self.assertEqual(
        _extract_includes(cpp1['demo_host.h']),
        ['<stddef.h>', '<stdint.h>', '<string_view>', '"c/dir/guest.h"'])
    # With no function the raw header has only its first comment.
    self.assertEqual(_extract_includes(cpp1['demo_raw.h']), [])

    idl_fn = ('interface demo {\n'
              'MODULE_IMPORT void fn_names(bool memset, bool offsetof);\n'
              '}\n')
    mod2, rep2 = testing_util.analyze_idl(idl_fn)
    self.assertIsNotNone(mod2, [d.format() for d in rep2.diagnostics])
    cpp2 = emit_cpp.CppEmitter(mod2, 'g/dir', 'c/dir').files()
    self.assertEqual(
        _extract_includes(cpp2['demo_host.h']), ['"c/dir/wasm_env.h"'])
    self.assertEqual(
        _extract_includes(cpp2['demo_raw.h']),
        ['<stdint.h>', '"c/dir/wasm_env.h"'])
    # The glue of an import has the DCHECKs of BeginImport() and
    # EndImport(), and so `base/check.h`.
    self.assertEqual(
        _extract_includes(cpp2['demo_glue.cc']), [
            '"base/check.h"', '"c/dir/wasm_env.h"', '"g/dir/demo_host.h"',
            '"g/dir/demo_raw.h"'
        ])

  def test_glue_and_header_minimal_includes_and_cross_interface_deps_g7_1(self):
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'struct PlainOther { uint32_t x; };\n'
             'struct IndOther { string label; };\n'
             'typedef void CbOther();\n'
             '}\n')
    demo = ('#include "other.widl"\n'
            'interface demo {\n'
            'struct IndDemo { other::PlainOther p; other::IndOther sub; };\n'
            'MODULE_IMPORT void take_all(\n'
            '    IndDemo x, ARRAY(string) names, other::CbOther cb);\n'
            'MODULE_EXPORT void send_ind(IndDemo x);\n'
            '}\n')
    rt = testing_util.runtime_text('MODULE_EXPORT void run_v(uint32_t id);\n')
    mod, rep = testing_util.analyze_idl(
        demo, runtime_idl=rt, extra_files={'other.widl': other})
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod).files()

    # The host header has the structs of `IndDemo`, which is sent and
    # received: the one that host code fills (`<string_view>`), and the
    # `guest::` one (`<stddef.h>` for the checks of its layout, `guest.h`).
    # It takes the types of `other` from the host header of `other`.
    self.assertEqual(
        _extract_includes(cpp['demo_host.h']), [
            '<stddef.h>',
            '"base/containers/span.h"',
            '"cobalt/wasm/gen/host/other_host.h"',
            '"cobalt/wasm/host/core/guest.h"',
            '"cobalt/wasm/host/core/wasm_env.h"',
        ])
    # A raw header has the raw functions only, and names no type of an
    # interface.
    self.assertEqual(
        _extract_includes(cpp['demo_raw.h']), [
            '<stdint.h>',
            '"cobalt/wasm/host/core/wasm_env.h"',
        ])
    self.assertEqual(_extract_includes(cpp['other_raw.h']), [])
    self.assertEqual(
        _extract_includes(cpp['other_host.h']), [
            '<stddef.h>',
            '<stdint.h>',
            '<string_view>',
            '"base/functional/callback.h"',
            '"cobalt/wasm/host/core/guest.h"',
        ])
    # `_glue.cc` includes `<stddef.h>` (`size_t` of PayloadSize, and
    # `offsetof` for a struct in a header), `check.h` (the DCHECKs of
    # BeginImport() and the others), `bind.h` (BindRepeating), `guest.h`
    # (`guest::string_view` for `ARRAY(string)`), `payload.h`
    # (`PayloadWriter` and `PayloadAlign`), `wasm_env.h` (`WasmEnv`, with its
    # checks of the guest's memory), and `runtime_raw.h` (runs callback),
    # while omitting `_NOT_IN_GLUE` headers. The `guest::` struct of `other`
    # comes with `demo_host.h`: no raw header of `other`.
    self.assertEqual(
        _extract_includes(cpp['demo_glue.cc']), [
            '<stddef.h>',
            '"base/check.h"',
            '"base/functional/bind.h"',
            '"cobalt/wasm/gen/host/demo_host.h"',
            '"cobalt/wasm/gen/host/demo_raw.h"',
            '"cobalt/wasm/gen/host/runtime_raw.h"',
            '"cobalt/wasm/host/core/guest.h"',
            '"cobalt/wasm/host/core/payload.h"',
            '"cobalt/wasm/host/core/wasm_env.h"',
        ])
    # The glue allocates nothing, and keeps nothing: no arena, and no
    # `Payload` that collects what is sent.
    for text in cpp.values():
      self.assertNotIn('arena', text)
      self.assertNotIn('Payload&', text)
      self.assertNotIn('memset', text)
    custom_glue = emit_cpp.CppEmitter(mod, 'g/dir',
                                      'c/dir').files()['demo_glue.cc']
    self.assertIn('"c/dir/payload.h"', _extract_includes(custom_glue))

  def test_order_in_host_raw_and_glue_and_runtime_callbacks_g7_2_to_g7_4(self):
    rt = ('interface runtime {\n'
          'const uint32_t ABI_VERSION_MAJOR = 1;\n'
          'const uint32_t ABI_VERSION_MINOR = 0;\n'
          'const uint32_t MAX_CALLBACK_PARAMS = 5;\n'
          'typedef void TickCb(uint32_t step);\n'
          'MODULE_IMPORT bool take(uint32_t dst, uint32_t size,\n'
          '                        uint32_t capacity);\n'
          'MODULE_EXPORT void run_vi(uint32_t id, uint32_t a0);\n'
          '}\n')
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'const uint32_t C1 = 1;\n'
           'const uint32_t C2 = 2;\n'
           '// Documented constant gets a blank line above it.\n'
           'const uint32_t C3 = 3;\n'
           'typedef uint32_t T1;\n'
           'typedef uint32_t T2;\n'
           'typedef ARRAY(uint8_t) OmittedVarTd;\n'
           'struct StructIn { string a; };\n'
           'struct StructOut { string b; };\n'
           'MODULE_EXPORT void exp_first(StructOut x);\n'
           'MODULE_IMPORT void imp_second(StructIn x, TickCb cb);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl, runtime_idl=rt)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod).files()

    self.assertNotIn('runtime_glue.cc', cpp)
    self.assertIn('using CobaltRuntimeTickCb =', cpp['runtime_host.h'])

    host_h = cpp['demo_host.h']
    # Consecutive constants/typedefs without doc comments have no blank line.
    self.assertIn(
        'inline constexpr uint32_t COBALT_DEMO_C1 = 1;\n'
        'inline constexpr uint32_t COBALT_DEMO_C2 = 2;\n\n'
        '// Documented constant', host_h)
    self.assertIn(
        'using CobaltDemoT1 = uint32_t;\n'
        'using CobaltDemoT2 = uint32_t;', host_h)
    self.assertNotIn('OmittedVarTd', host_h)
    # Imports come before exports even when `MODULE_EXPORT` came earlier in IDL.
    self.assertLess(
        host_h.index('void cobalt_demo_imp_second('),
        host_h.index('void cobalt_demo_exp_first('))

    # An indirect struct has the struct that host code fills first, and then
    # its `guest::` struct, in a namespace block of its own: one that only
    # imports receive as one that an export sends.
    self.assertIn(
        'struct CobaltDemoStructIn {\n'
        'std::string_view a;\n'
        '};\n'
        '\n'
        'namespace guest {\n'
        '\n'
        '// `CobaltDemoStructIn` as it is in the guest\'s memory and in a '
        'payload.\n'
        'struct CobaltDemoStructIn {\n'
        'guest::string_view a;\n'
        '};\n'
        'static_assert(sizeof(CobaltDemoStructIn) == 8 && '
        'alignof(CobaltDemoStructIn) == 4);\n'
        'static_assert(offsetof(CobaltDemoStructIn, a) == 0);\n'
        '\n'
        '}  // namespace guest\n'
        '\n'
        'struct CobaltDemoStructOut {\n'
        'std::string_view b;\n'
        '};\n'
        '\n'
        'namespace guest {\n'
        '\n'
        '// `CobaltDemoStructOut` as it is in the guest\'s memory and in a '
        'payload.\n'
        'struct CobaltDemoStructOut {\n'
        'guest::string_view b;\n'
        '};\n'
        'static_assert(sizeof(CobaltDemoStructOut) == 8 && '
        'alignof(CobaltDemoStructOut) == 4);\n'
        'static_assert(offsetof(CobaltDemoStructOut, b) == 0);\n'
        '\n'
        '}  // namespace guest\n', host_h)
    self.assertEqual(host_h.count('struct CobaltDemoStructIn {'), 2)
    self.assertIn(
        'void cobalt_demo_imp_second(const WasmEnvPtr& env, '
        'const guest::CobaltDemoStructIn& x, CobaltRuntimeTickCb cb);', host_h)
    self.assertIn(
        'void cobalt_demo_exp_first(const WasmEnvPtr& env, '
        'const CobaltDemoStructOut& x);', host_h)

    raw_h = cpp['demo_raw.h']
    self.assertIn('namespace cobalt::wasm::raw {', raw_h)
    self.assertNotIn('struct', raw_h)
    self.assertNotIn('guest', raw_h)
    self.assertLess(
        raw_h.index('void cobalt_demo_imp_second('),
        raw_h.index('void cobalt_demo_exp_first('))

    glue_cc = cpp['demo_glue.cc']
    # In the unnamed namespace: DataSize and WriteStruct of each struct
    # that is sent, then the functions that callbacks run, then what the
    # exports with a payload need. Then the raw functions of the imports,
    # and the functions of the exports.
    idx_size = glue_cc.index(
        'size_t DataSize(const CobaltDemoStructOut& value) {')
    idx_write = glue_cc.index(
        'void WriteStruct(PayloadWriter& writer, uint32_t address, '
        'const CobaltDemoStructOut& value) {')
    idx_cb = glue_cc.index('void RunCobaltRuntimeTickCb(')
    idx_params = glue_cc.index('struct cobalt_demo_exp_first_params_ {')
    idx_unnamed_end = glue_cc.index('}  // namespace\n')
    idx_raw = glue_cc.index('namespace raw {')
    idx_exp = glue_cc.index('void cobalt_demo_exp_first(const WasmEnvPtr& env,')
    self.assertTrue(idx_size < idx_write < idx_cb < idx_params < idx_unnamed_end
                    < idx_raw < idx_exp)
    # A struct is written with no memset: padding is not written (R6.35).
    self.assertIn(
        'void WriteStruct(PayloadWriter& writer, uint32_t address, '
        'const CobaltDemoStructOut& value) {\n'
        'guest::CobaltDemoStructOut guest_;\n'
        'guest_.b = {writer.AppendString(value.b), '
        'static_cast<uint32_t>(value.b.size())};\n'
        'writer.Write(address, guest_);\n'
        '}\n', glue_cc)
    # A parameter that is an indirect struct is a reference in the struct
    # of the parameters, and is written in the header, in place, after the
    # header.
    self.assertIn(
        'struct cobalt_demo_exp_first_params_ {\n'
        'const CobaltDemoStructOut& x;\n'
        '};\n', glue_cc)
    self.assertIn(
        'cobalt_demo_exp_first_header_ header_;\n'
        'const uint32_t header_address_ = writer.Reserve(sizeof(header_));\n'
        'writer.Write(header_address_, header_);\n'
        'WriteStruct(writer, header_address_ + '
        'uint32_t{offsetof(cobalt_demo_exp_first_header_, x)}, '
        'value.x);\n'
        '}\n', glue_cc)
    # The glue has no function that reads a struct: host code reads it in
    # place.
    self.assertNotIn('StructIn* out', glue_cc)
    self.assertIn(
        'const guest::CobaltDemoStructIn* x_ = '
        'env.GuestValue<const guest::CobaltDemoStructIn>(x);\n'
        'if (env.is_dead()) { return; }\n'
        'cobalt::wasm::cobalt_demo_imp_second(env.GetWeakPtr(), *x_, ', glue_cc)

  def test_license_header_and_regen_paragraph_in_all_cpp_files(self):
    expected_license = (
        '// Copyright 2026 The Cobalt Authors. All Rights Reserved.\n'
        '//\n'
        '// Licensed under the Apache License, Version 2.0 (the "License");\n'
        '// you may not use this file except in compliance with the License.\n'
        '// You may obtain a copy of the License at\n'
        '//\n'
        '//     http://www.apache.org/licenses/LICENSE-2.0\n'
        '//\n'
        '// Unless required by applicable law or agreed to in writing, '
        'software\n'
        '// distributed under the License is distributed on an "AS IS" '
        'BASIS,\n'
        '// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or '
        'implied.\n'
        '// See the License for the specific language governing permissions '
        'and\n'
        '// limitations under the License.\n'
        '\n')
    expected_regen = ('//\n'
                      '// To change this file, change the IDL file and run\n'
                      '// cobalt/wasm/tools/regen.py.\n')
    files = {
        'runtime.widl':
            testing_util.runtime_text(),
        'demo.widl': ('#include "runtime.widl"\n'
                      '// Demo interface doc.\n'
                      'interface demo {\n'
                      'struct Item { string label; };\n'
                      'MODULE_IMPORT void put(Item item);\n'
                      'MODULE_EXPORT void got(Item item);\n'
                      '}\n'),
        # `bare` has only a variable-array typedef (no C++ alias, no wire
        # structs, no functions), so all three generated files have no code.
        'bare.widl': ('#include "runtime.widl"\n'
                      'interface bare {\n'
                      'typedef ARRAY(uint8_t) Blob;\n'
                      '}\n'),
    }
    mod, rep = testing_util.analyze_files(files)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod).files()

    self.assertEqual(
        sorted(cpp.keys()), [
            'bare_glue.cc',
            'bare_host.h',
            'bare_raw.h',
            'demo_glue.cc',
            'demo_host.h',
            'demo_raw.h',
            'runtime_host.h',
            'runtime_raw.h',
        ])
    for name, text in cpp.items():
      with self.subTest(file=name):
        self.assertTrue(text.startswith(expected_license), name)
        after_license = text[len(expected_license):]
        src_name = name.split('_')[0] + '.widl'
        self.assertTrue(
            after_license.startswith(f'// Generated from {src_name}. '), name)
        first_comment_block = after_license.split('\n\n',
                                                  1)[0].rstrip('\n') + '\n'
        self.assertTrue(
            first_comment_block.endswith(expected_regen), first_comment_block)
        self.assertNotIn('IDL files', first_comment_block)
        self.assertNotIn('\r', text)
        self.assertTrue(text.endswith('\n'))
        self.assertFalse(text.endswith('\n\n'))
        for line in text.splitlines():
          self.assertFalse(line.endswith(' '), f'{name}: {line!r}')

    # Interface doc appears inside `_host.h`'s first comment before the regen
    # paragraph.
    demo_host_top = cpp['demo_host.h'][len(expected_license):].split('\n\n',
                                                                     1)[0]
    self.assertIn(
        '//\n// Demo interface doc.\n//\n'
        '// To change this file, change the IDL file and run', demo_host_top)

    # Empty-body files contain only the license + blank line + first comment.
    for empty_name in ('bare_host.h', 'bare_raw.h', 'bare_glue.cc'):
      text = cpp[empty_name]
      self.assertTrue(text.endswith(expected_regen), empty_name)
      self.assertNotIn('#ifndef', text)
      self.assertNotIn('#include', text)
      self.assertNotIn('namespace', text)

  def test_sources_gni_header_variable_name_and_sorted_entries(self):
    files = {
        'runtime.widl':
            testing_util.runtime_text(),
        'empty.widl':
            'interface empty {}\n',
        'demo.widl': ('#include "runtime.widl"\n'
                      'interface demo { const uint32_t X = 1; }\n'),
    }
    mod, rep = testing_util.analyze_files(files)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])

    expected_default = (
        '# Copyright 2026 The Cobalt Authors. All Rights Reserved.\n'
        '#\n'
        '# Licensed under the Apache License, Version 2.0 (the "License");\n'
        '# you may not use this file except in compliance with the License.\n'
        '# You may obtain a copy of the License at\n'
        '#\n'
        '#     http://www.apache.org/licenses/LICENSE-2.0\n'
        '#\n'
        '# Unless required by applicable law or agreed to in writing, '
        'software\n'
        '# distributed under the License is distributed on an "AS IS" BASIS,\n'
        '# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or '
        'implied.\n'
        '# See the License for the specific language governing permissions '
        'and\n'
        '# limitations under the License.\n'
        '\n'
        '# Generated from the IDL files. The generated C++ files of the host '
        'binding,\n'
        '# for a BUILD.gn file. Do not edit.\n'
        '#\n'
        '# To change this file, change the IDL files and run\n'
        '# cobalt/wasm/tools/regen.py.\n'
        '\n'
        'cobalt_wasm_gen_host_sources = [\n'
        '  "//cobalt/wasm/gen/host/demo_glue.cc",\n'
        '  "//cobalt/wasm/gen/host/demo_host.h",\n'
        '  "//cobalt/wasm/gen/host/demo_raw.h",\n'
        '  "//cobalt/wasm/gen/host/runtime_host.h",\n'
        '  "//cobalt/wasm/gen/host/runtime_raw.h",\n'
        ']\n')
    self.assertEqual(emit_cpp.CppEmitter(mod).sources_gni(), expected_default)

    custom_gni = emit_cpp.CppEmitter(mod, 'alt/My-Gen').sources_gni()
    self.assertIn('\nalt_my_gen_sources = [\n', custom_gni)
    self.assertIn('  "//alt/My-Gen/demo_host.h",\n', custom_gni)
    self.assertNotIn('cobalt_wasm_gen_host_sources', custom_gni)


class CppConstantsNestedArraysAndCommentsTest(unittest.TestCase):
  """G6.6, G6.7, R16.35, G7.5: constants, nested-array locals, echoes."""

  def test_constant_literals_and_float32_round_trip_g7_5(self):
    idl = ('interface demo {\n'
           'const int64_t MIN_I64 = -(1 << 63);\n'
           'const int64_t MAX_I64 = (1 << 63) - 1;\n'
           'const uint64_t OVER_I64 = 1 << 63;\n'
           'const uint64_t MAX_U64 = (1 << 63) | ((1 << 63) - 1);\n'
           'const double WHOLE_DBL = 4;\n'
           'const string GREET = "hi";\n'
           'const float MAX_FLOAT = '
           '340282346638528859811704183484516925440.0;\n'
           'const float NEG_MAX_FLOAT = '
           '-340282346638528859811704183484516925440.0;\n'
           'const float PREV_MAX_FLOAT = '
           '340282326356119256160033759537265639424.0;\n'
           'const float SUBNORMAL_MIN = '
           '0.000000000000000000000000000000000000000000001401298464324817;\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    host_h = emit_cpp.CppEmitter(mod).files()['demo_host.h']

    self.assertIn(
        'inline constexpr int64_t COBALT_DEMO_MIN_I64 = '
        '(-9223372036854775807 - 1);', host_h)
    self.assertIn(
        'inline constexpr int64_t COBALT_DEMO_MAX_I64 = 9223372036854775807;',
        host_h)
    self.assertIn(
        'inline constexpr uint64_t COBALT_DEMO_OVER_I64 = '
        '9223372036854775808u;', host_h)
    self.assertIn(
        'inline constexpr uint64_t COBALT_DEMO_MAX_U64 = '
        '18446744073709551615u;', host_h)
    self.assertIn('inline constexpr double COBALT_DEMO_WHOLE_DBL = 4.0;',
                  host_h)
    self.assertIn('inline constexpr std::string_view COBALT_DEMO_GREET = "hi";',
                  host_h)

    for decl in mod.interface('demo').of_kind('constant'):
      if decl.type_name != 'float':
        continue
      cpp_m = re.search(
          rf'inline constexpr float COBALT_DEMO_{decl.name} = ([^;]+);', host_h)
      self.assertIsNotNone(cpp_m, host_h)
      cpp_lit = cpp_m.group(1)
      self.assertTrue(cpp_lit.endswith('f'), cpp_lit)
      cpp_f32 = struct.unpack('<f', struct.pack('<f', float(cpp_lit[:-1])))[0]
      self.assertEqual(cpp_f32, decl.value)

  def test_nested_arrays_of_an_import_and_of_an_export_r16_34_r16_38(self):
    idl = (
        '#include "runtime.widl"\n'
        'interface demo {\n'
        'struct Note { string text; };\n'
        'typedef ARRAY(string) Row;\n'
        'typedef ARRAY(Row) Grid;\n'
        'typedef void OkCb(string id, uint32_t header);\n'
        'MODULE_IMPORT void imp(\n'
        '    uint32_t import_scope, OkCb instance, Grid g, ARRAY(Note) ns);\n'
        'MODULE_EXPORT void exp(string header, uint32_t instance, Grid g);\n'
        '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    files = emit_cpp.CppEmitter(mod).files()
    glue = files['demo_glue.cc']
    host = files['demo_host.h']

    self.assertIn('uint32_t import_scope', glue)
    self.assertIn('std::string_view header, uint32_t instance', glue)
    # An import is given an array whose elements are not plain as it is in
    # the guest's memory: one check of the outer array, no loop, and no
    # copy. Host code reads the inner arrays, and they are checked then.
    self.assertIn(
        'void cobalt_demo_imp(const WasmEnvPtr& env, uint32_t import_scope, '
        'CobaltDemoOkCb instance, '
        'base::span<const guest::span<const guest::string_view>> g, '
        'base::span<const guest::CobaltDemoNote> ns);', host)
    self.assertIn(
        'DCHECK(env.BeginImport());\n'
        'const base::span<const guest::span<const guest::string_view>> g_ = '
        'env.GuestArray<const guest::span<const guest::string_view>>('
        'g, g_count);\n'
        'const base::span<const guest::CobaltDemoNote> ns_ = '
        'env.GuestArray<const guest::CobaltDemoNote>(ns, ns_count);\n'
        'if (env.is_dead()) { return; }\n'
        'cobalt::wasm::cobalt_demo_imp(env.GetWeakPtr(), import_scope, '
        'base::BindRepeating(&RunCobaltDemoOkCb, env.GetWeakPtr(), instance), '
        'g_, ns_);\n'
        'DCHECK(env.EndImport());\n', glue)
    raw_import = glue[glue.index('namespace raw {'):glue
                      .index('}  // namespace raw')]
    for gone in ('for (', 'i0_', '_wire', '_data', 'import_arena',
                 'UNSAFE_BUFFERS'):
      self.assertNotIn(gone, raw_import)
    # An export is given the host's data, as before.
    self.assertIn(
        'void cobalt_demo_exp(const WasmEnvPtr& env, std::string_view header, '
        'uint32_t instance, '
        'base::span<const base::span<const std::string_view>> g);', host)
    # The size of `grid g` in an export: the elements at each depth, as
    # they are in memory, and the text of each string.
    self.assertIn(
        'size_ += PayloadAlign(value.g.size() * '
        'sizeof(guest::span<const guest::string_view>));\n'
        'for (const auto& e0_ : value.g) {\n'
        'size_ += PayloadAlign(e0_.size() * sizeof(guest::string_view));\n'
        'for (const auto& e1_ : e0_) {\n'
        'size_ += PayloadAlign(e1_.size());\n'
        '}\n'
        '}\n', glue)
    # And how it is written: `g_` and `g1_` are the addresses of the elements
    # at depth 0 and 1. No element is kept: each is one value, which is
    # written where the array has it.
    self.assertIn(
        'const uint32_t g_ = writer.Reserve(value.g.size() * '
        'sizeof(guest::span<const guest::string_view>));\n'
        'for (uint32_t i0_ = 0; i0_ < value.g.size(); ++i0_) {\n'
        'const uint32_t g1_ = writer.Reserve(value.g[i0_].size() * '
        'sizeof(guest::string_view));\n'
        'for (uint32_t i1_ = 0; i1_ < value.g[i0_].size(); ++i1_) {\n'
        'writer.Write(g1_ + i1_ * uint32_t{sizeof(guest::string_view)}, '
        'guest::string_view{writer.AppendString(value.g[i0_][i1_]), '
        'static_cast<uint32_t>(value.g[i0_][i1_].size())});\n'
        '}\n'
        'writer.Write('
        'g_ + i0_ * uint32_t{sizeof(guest::span<const guest::string_view>)}, '
        'guest::span<const guest::string_view>{g1_, '
        'static_cast<uint32_t>(value.g[i0_].size())});\n'
        '}\n'
        'header_.g = {g_, static_cast<uint32_t>(value.g.size())};\n', glue)

  def test_comments_and_wrapped_echoes_g6_6_and_g6_7(self):
    idl = ('#include "runtime.widl"\n'
           '// Detached top comment.\n'
           '\n'
           '// Interface doc.\n'
           'interface demo {\n'
           '\n'
           '// Detached inner comment.\n'
           '\n'
           '// Doc on var-array typedef is dropped.\n'
           'typedef ARRAY(uint8_t) RawBuf;\n'
           '// Constant doc.\n'
           'const uint32_t LIMIT = 8; // max items\n'
           '// Typedef doc.\n'
           'typedef uint32_t Handle; // opaque\n'
           '// Enum doc.\n'
           'enum Mode {\n'
           '  // Idle doc.\n'
           '  IDLE = 0, // rest\n'
           '  BUSY = 1 // active\n'
           '};\n'
           '// Struct doc.\n'
           'struct Packet {\n'
           '  // Field doc.\n'
           '  uint32_t seq; // seq num\n'
           '};\n'
           '// Long import doc.\n'
           'MODULE_IMPORT void long_function_name(\n'
           '    ARRAY(uint32_t, 4) first_fixed_param,\n'
           '    uint32_t second_param,\n'
           '    uint32_t third_param);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod).files()
    host_h = cpp['demo_host.h']
    raw_h = cpp['demo_raw.h']

    self.assertNotIn('Detached', host_h)
    self.assertNotIn('var-array typedef is dropped', host_h)
    for expected in (
        '// Interface doc.',
        '// Constant doc.',
        '  // max items',
        '// Typedef doc.',
        '  // opaque',
        '// Enum doc.',
        '// Idle doc.',
        '  // rest',
        '  // active',
        '// Struct doc.',
        '// Field doc.',
        '  // seq num',
        '// Long import doc.',
    ):
      self.assertIn(expected, host_h)

    # Raw header gets none of the G6.6 comments and no echoes (G6.7).
    self.assertNotIn('Interface doc', raw_h)
    self.assertNotIn('Long import doc', raw_h)
    self.assertNotIn('MODULE_IMPORT', raw_h)

    # A long echo is broken after commas of the parameter list (never inside
    # `ARRAY(uint32_t, 4)`), and the next lines start under the first
    # parameter. The second and the third parameter do not fit on one line of
    # 80 columns, so each has its own.
    prefix = '// MODULE_IMPORT void long_function_name('
    under = '// ' + ' ' * (len(prefix) - 3)
    expected_echo = (f'{prefix}ARRAY(uint32_t, 4) first_fixed_param,\n'
                     f'{under}uint32_t second_param,\n'
                     f'{under}uint32_t third_param);\n')
    self.assertIn(expected_echo, host_h)
    for line in expected_echo.split('\n'):
      self.assertLessEqual(len(line), 80)

  def test_echo_wrapping_cases_and_boundaries_g6_7(self):
    # Case 1: short text, indented short text, and long text without '('.
    self.assertEqual(
        emit_common.echo('MODULE_IMPORT void stop();'),
        ['// MODULE_IMPORT void stop();'])
    self.assertEqual(
        emit_common.echo('MODULE_EXPORT void stop();', indent=4),
        ['    // MODULE_EXPORT void stop();'])
    no_paren = 'const string LONG_CONST = "' + 'a' * 65 + '";'
    self.assertGreater(len('// ' + no_paren), 80)
    self.assertEqual(emit_common.echo(no_paren), ['// ' + no_paren])

    # Case 2: boundary at width (80 cols stays on one line; 81 wraps lined up)
    # and greedy parameter filling.
    t80 = ('MODULE_IMPORT void f(uint32_t alpha_param, uint32_t ' + 'b' * 23 +
           ');')
    self.assertEqual(len('// ' + t80), 80)
    self.assertEqual(emit_common.echo(t80), ['// ' + t80])
    t81 = ('MODULE_IMPORT void f(uint32_t alpha_param, uint32_t ' + 'b' * 24 +
           ');')
    self.assertEqual(len('// ' + t81), 81)
    self.assertEqual(
        emit_common.echo(t81), [
            '// MODULE_IMPORT void f(uint32_t alpha_param,',
            '//                      uint32_t ' + 'b' * 24 + ');',
        ])
    self.assertEqual(
        emit_common.echo('MODULE_IMPORT void f(uint32_t first_param, '
                         'uint32_t second_param, uint32_t third_param);'), [
                             '// MODULE_IMPORT void f(uint32_t first_param, '
                             'uint32_t second_param,',
                             '//                      uint32_t third_param);',
                         ])

    # Case 3: real drm.widl example at indent=0 and indent=4.
    drm = (
        'MODULE_IMPORT Handle create_system('
        'string key_system, '
        'SessionUpdateRequestCallback update_request_callback, '
        'SessionUpdatedCallback session_updated_callback, '
        'SessionKeyStatusesChangedCallback key_statuses_changed_callback, '
        'ServerCertificateUpdatedCallback server_certificate_updated_callback, '
        'SessionClosedCallback session_closed_callback);')
    self.assertEqual(
        emit_common.echo(drm), [
            '// MODULE_IMPORT Handle create_system(',
            '//     string key_system, '
            'SessionUpdateRequestCallback update_request_callback,',
            '//     SessionUpdatedCallback session_updated_callback,',
            '//     SessionKeyStatusesChangedCallback '
            'key_statuses_changed_callback,',
            '//     ServerCertificateUpdatedCallback '
            'server_certificate_updated_callback,',
            '//     SessionClosedCallback session_closed_callback);',
        ])
    drm_ind4 = emit_common.echo(drm, indent=4)
    self.assertEqual(drm_ind4, [
        '    // MODULE_IMPORT Handle create_system(',
        '    //     string key_system,',
        '    //     SessionUpdateRequestCallback update_request_callback,',
        '    //     SessionUpdatedCallback session_updated_callback,',
        '    //     SessionKeyStatusesChangedCallback '
        'key_statuses_changed_callback,',
        '    //     ServerCertificateUpdatedCallback '
        'server_certificate_updated_callback,',
        '    //     SessionClosedCallback session_closed_callback);',
    ])
    for line in drm_ind4:
      self.assertTrue(line.startswith('    // '), line)
      self.assertLessEqual(len(line), 80, line)

    # Boundary between case 2 (0 columns to spare) and case 3 (1 column over).
    b_fit = ('MODULE_IMPORT void some_long_fn(uint32_t a, uint32_t ' +
             'p' * 34 + ');')
    b_over = ('MODULE_IMPORT void some_long_fn(uint32_t a, uint32_t ' +
              'p' * 35 + ');')
    res_fit = emit_common.echo(b_fit)
    self.assertEqual(res_fit, [
        '// MODULE_IMPORT void some_long_fn(uint32_t a,',
        '//                                 uint32_t ' + 'p' * 34 + ');',
    ])
    self.assertEqual(len(res_fit[1]), 80)
    self.assertEqual(
        emit_common.echo(b_over), [
            '// MODULE_IMPORT void some_long_fn(',
            '//     uint32_t a, uint32_t ' + 'p' * 35 + ');',
        ])

  def test_echo_nested_parens_case4_and_properties_g6_7(self):
    # Nested parentheses stay in one piece in both case 2 and case 3.
    nested_c2 = ('MODULE_IMPORT void decrypt_block(uint32_t session_handle, '
                 'ARRAY(uint8_t, 16) key, uint32_t offset);')
    self.assertEqual(
        emit_common.echo(nested_c2), [
            '// MODULE_IMPORT void decrypt_block(uint32_t session_handle,',
            '//                                  ARRAY(uint8_t, 16) key, '
            'uint32_t offset);',
        ])
    nested_c3 = ('MODULE_IMPORT void decrypt_block(uint32_t session_handle, '
                 'ServerCertificateUpdatedCallback callback_fn, '
                 'ARRAY(uint8_t, 16) key);')
    self.assertEqual(
        emit_common.echo(nested_c3), [
            '// MODULE_IMPORT void decrypt_block(',
            '//     uint32_t session_handle, '
            'ServerCertificateUpdatedCallback callback_fn,',
            '//     ARRAY(uint8_t, 16) key);',
        ])

    # Case 4: parameter longer than a whole line splits on words; only a single
    # word longer than `width` may exceed `width`.
    long_type = 'VeryLongInterfaceCallbackTypeNameForTestingX'
    long_name = 'very_long_parameter_name_for_word_wrap_test'
    c4_words = f'MODULE_IMPORT void f({long_type} {long_name}, uint32_t x);'
    res_words = emit_common.echo(c4_words)
    self.assertEqual(res_words, [
        '// MODULE_IMPORT void f(',
        '//     ' + long_type,
        '//     ' + long_name + ', uint32_t x);',
    ])
    for line in res_words:
      self.assertLessEqual(len(line), 80, line)

    huge_word = 'A' * 80
    c4_huge = f'MODULE_IMPORT void f({huge_word} x);'
    res_huge = emit_common.echo(c4_huge)
    self.assertEqual(res_huge, [
        '// MODULE_IMPORT void f(',
        '//     ' + huge_word,
        '//     x);',
    ])
    self.assertLessEqual(len(res_huge[0]), 80)
    self.assertGreater(len(res_huge[1]), 80)
    self.assertLessEqual(len(res_huge[2]), 80)

    # Properties over varied inputs: no trailing whitespace and lossless
    # reconstruction of `text`.
    samples = [
        ('MODULE_IMPORT void stop();', 0, 80),
        ('const string LONG_CONST = "' + 'a' * 65 + '";', 0, 80),
        (nested_c2, 0, 80),
        (nested_c3, 0, 80),
        (nested_c3, 4, 80),
        (c4_words, 0, 80),
        (c4_huge, 0, 80),
        ('MODULE_IMPORT void zero_arg_with_very_long_name_xxxxxxxxxx();', 0,
         40),
    ]
    for count in (1, 2, 5, 9):
      params = ', '.join(f'uint32_t p{i}' for i in range(count))
      samples.append((f'MODULE_IMPORT void gen_fn({params});', 0, 60))
      samples.append((f'MODULE_EXPORT void gen_fn({params});', 4, 50))
    for text, indent, width in samples:
      lines = emit_common.echo(text, indent=indent, width=width)
      prefix = ' ' * indent + '// '
      pieces = []
      for line in lines:
        self.assertEqual(line, line.rstrip(), repr(line))
        self.assertTrue(line.startswith(prefix), repr(line))
        pieces.append(line[len(prefix):].lstrip(' '))
      reconstructed = pieces[0]
      for piece in pieces[1:]:
        reconstructed += piece if reconstructed.endswith('(') else ' ' + piece
      self.assertEqual(reconstructed, text)

  def test_long_callback_import_echo_case_3_g6_7(self):
    rt = testing_util.runtime_text('MODULE_EXPORT void run_v(uint32_t id);\n')
    idl = (
        '#include "runtime.widl"\n'
        'interface drm {\n'
        'typedef uint32_t Handle;\n'
        'typedef void SessionUpdateRequestCallback();\n'
        'typedef void SessionUpdatedCallback();\n'
        'typedef void SessionKeyStatusesChangedCallback();\n'
        'typedef void ServerCertificateUpdatedCallback();\n'
        'typedef void SessionClosedCallback();\n'
        'MODULE_IMPORT Handle create_system(\n'
        '    string key_system,\n'
        '    SessionUpdateRequestCallback update_request_callback,\n'
        '    SessionUpdatedCallback session_updated_callback,\n'
        '    SessionKeyStatusesChangedCallback key_statuses_changed_callback,\n'
        '    ServerCertificateUpdatedCallback '
        'server_certificate_updated_callback,\n'
        '    SessionClosedCallback session_closed_callback);\n'
        '}\n')
    mod, rep = testing_util.analyze_files({
        'runtime.widl': rt,
        'drm.widl': idl,
    })
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod).files()
    expected_echo = ('// MODULE_IMPORT Handle create_system(\n'
                     '//     string key_system, '
                     'SessionUpdateRequestCallback update_request_callback,\n'
                     '//     SessionUpdatedCallback session_updated_callback,\n'
                     '//     SessionKeyStatusesChangedCallback '
                     'key_statuses_changed_callback,\n'
                     '//     ServerCertificateUpdatedCallback '
                     'server_certificate_updated_callback,\n'
                     '//     SessionClosedCallback session_closed_callback);\n')
    self.assertIn(expected_echo, cpp['drm_host.h'])
    for name in ('drm_host.h', 'drm_glue.cc'):
      for line in cpp[name].splitlines():
        if line.lstrip().startswith('//'):
          self.assertLessEqual(len(line), 80, f'{name}: {line}')

  def test_const_of_typedef_emits_builtin_type_and_no_extra_include(self):
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'typedef uint32_t Handle;\n'
             'typedef Handle PlayerHandle;\n'
             'typedef int64_t Ticks;\n'
             'typedef double Seconds;\n'
             'typedef float Ratio;\n'
             '}\n')
    demo = ('#include "other.widl"\n'
            'interface demo {\n'
            'typedef uint32_t LocalHandle;\n'
            'typedef LocalHandle DeepHandle;\n'
            'const other::Handle CROSS = 7;\n'
            'const other::PlayerHandle CROSS_CHAIN = 8;\n'
            'const DeepHandle LOCAL_CHAIN = 9;\n'
            'const other::Ticks NEG = -1;\n'
            'const other::Seconds SEC = 2;\n'
            'const other::Ratio RAT = 0.5;\n'
            '}\n')
    mod, rep = testing_util.analyze_idl(demo, extra_files={'other.widl': other})
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    host_h = emit_cpp.CppEmitter(mod).files()['demo_host.h']

    # Constants use their underlying built-in C++ type, never the typedef alias.
    self.assertIn('inline constexpr uint32_t COBALT_DEMO_CROSS = 7;', host_h)
    self.assertIn('inline constexpr uint32_t COBALT_DEMO_CROSS_CHAIN = 8;',
                  host_h)
    self.assertIn('inline constexpr uint32_t COBALT_DEMO_LOCAL_CHAIN = 9;',
                  host_h)
    self.assertIn('inline constexpr int64_t COBALT_DEMO_NEG = -1;', host_h)
    self.assertIn('inline constexpr double COBALT_DEMO_SEC = 2.0;', host_h)
    self.assertIn('inline constexpr float COBALT_DEMO_RAT = 0.5f;', host_h)
    self.assertNotIn('CobaltOther', host_h)
    self.assertEqual(_extract_includes(host_h), ['<stdint.h>'])

  def test_multiword_camel_enum_and_callback_names_and_echo(self):
    idl = ('#include "runtime.widl"\n'
           'interface player {\n'
           'enum VideoCodec { H264 = 0, VP9 = 1 };\n'
           'typedef void ErrorCallback(uint32_t code);\n'
           'MODULE_IMPORT void set_codec(VideoCodec codec,\n'
           '                             ErrorCallback on_error);\n'
           '}\n')
    mod, rep = testing_util.analyze_files({
        'runtime.widl': testing_util.runtime_text(),
        'player.widl': idl,
    })
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod).files()
    host_h = cpp['player_host.h']
    glue_cc = cpp['player_glue.cc']

    self.assertIn(
        'enum CobaltPlayerVideoCodec : uint32_t {\n'
        'COBALT_PLAYER_VIDEO_CODEC_H264 = 0,\n'
        'COBALT_PLAYER_VIDEO_CODEC_VP9 = 1,\n'
        '};', host_h)
    self.assertIn(
        '// typedef void ErrorCallback(uint32_t code);\n'
        'using CobaltPlayerErrorCallback =', host_h)
    self.assertIn(
        '// MODULE_IMPORT void set_codec(VideoCodec codec, '
        'ErrorCallback on_error);', host_h)
    self.assertIn(
        'void RunCobaltPlayerErrorCallback('
        'const WasmEnvPtr& env_, uint32_t id_, uint32_t code)', glue_cc)
    self.assertIn('base::BindRepeating(&RunCobaltPlayerErrorCallback,', glue_cc)


class CppGlueOfBasicInterfaceTest(unittest.TestCase):
  """The glue of `testing_util.BASIC_IDL`, function by function."""

  @classmethod
  def setUpClass(cls):
    mod, rep = testing_util.analyze_idl(testing_util.BASIC_IDL)
    assert mod is not None, [d.format() for d in rep.diagnostics]
    cls.files = emit_cpp.CppEmitter(mod).files()
    cls.glue = cls.files['demo_glue.cc']

  def test_raw_function_of_an_import_checks_and_converts_each_argument(self):
    self.assertIn(
        'uint32_t cobalt_demo_load(WasmEnv& env, uint32_t url, '
        'uint32_t url_len, uint32_t data, uint32_t data_count, uint32_t out, '
        'uint32_t buffer, uint32_t buffer_count, uint32_t s, uint32_t cb) {\n'
        # In a build with DCHECKs: the import starts.
        'DCHECK(env.BeginImport());\n'
        # A string: checked, and passed as a view. A check gives its
        # result: empty or null if it fails.
        'const std::string_view url_ = env.GuestString(url, url_len);\n'
        # An array of plain elements: in place, and const.
        'const base::span<const uint8_t> data_ = '
        'env.GuestArray<const uint8_t>(data, data_count);\n'
        # `T*`: the guest's value, in place.
        'CobaltDemoInfo* out_ = env.GuestValue<CobaltDemoInfo>(out);\n'
        # `ARRAY(T)*`: the guest's buffer, not const.
        'const base::span<uint32_t> buffer_ = '
        'env.GuestArray<uint32_t>(buffer, buffer_count);\n'
        # An enum is cast and DCHECKed (R16.43).
        'const auto s_ = static_cast<CobaltDemoState>(s);\n'
        'DCHECK(IsValid(s_));\n'
        # One test for all the checks, after the last parameter: a check
        # that fails makes the instance dead.
        'if (env.is_dead()) { return 0; }\n'
        # A callback is bound to its id. The result is kept, so that the
        # import can end before it is returned: a bool becomes 1 or 0.
        'const bool result_ = cobalt::wasm::cobalt_demo_load('
        'env.GetWeakPtr(), url_, data_, out_, buffer_, s_, '
        'base::BindRepeating(&RunCobaltDemoReadyCallback, env.GetWeakPtr(), '
        'cb));\n'
        'DCHECK(env.EndImport());\n'
        'return result_ ? 1 : 0;\n'
        '}\n',
        self.glue)

  def test_raw_functions_of_imports_with_an_enum_result_and_with_none(self):
    self.assertIn(
        # No check of an address: no test of is_dead().
        'uint32_t cobalt_demo_get_state(WasmEnv& env) {\n'
        'DCHECK(env.BeginImport());\n'
        'const CobaltDemoState result_ = '
        'cobalt::wasm::cobalt_demo_get_state(env.GetWeakPtr());\n'
        'DCHECK(env.EndImport());\n'
        'return static_cast<uint32_t>(result_);\n'
        '}\n',
        self.glue)
    self.assertIn(
        'void cobalt_demo_stop(WasmEnv& env) {\n'
        'DCHECK(env.BeginImport());\n'
        'cobalt::wasm::cobalt_demo_stop(env.GetWeakPtr());\n'
        'DCHECK(env.EndImport());\n'
        '}\n', self.glue)

  def test_function_that_a_callback_with_a_result_runs(self):
    self.assertIn(
        'bool RunCobaltDemoReadyCallback(const WasmEnvPtr& env_, '
        'uint32_t id_) {\n'
        'WasmEnv* instance_ = env_.get();\n'
        'if (!instance_) { return false; }\n'
        'DCHECK(instance_->BeginExport());\n'
        'const uint32_t result_ = '
        'raw::cobalt_runtime_run_i(*instance_, id_);\n'
        # The instance can be dead or gone by now: `env_` is null then.
        'DCHECK(!env_ || instance_->EndExport());\n'
        'return result_ != 0;\n'
        '}\n',
        self.glue)

  def test_export_with_a_payload_and_the_zero_value_of_an_enum(self):
    self.assertIn(
        'CobaltDemoState cobalt_demo_on_event(const WasmEnvPtr& env, '
        'std::string_view name, CobaltDemoState s, '
        'base::span<const CobaltDemoInfo> infos) {\n'
        'WasmEnv* instance_ = env.get();\n'
        # A dead instance: the zero value (R16.26).
        'if (!instance_) { return static_cast<CobaltDemoState>(0); }\n'
        'DCHECK(instance_->BeginExport());\n'
        # The size of the payload is worked out first.
        'const cobalt_demo_on_event_params_ params_{name, s, infos};\n'
        'const size_t size_ = PayloadSize(params_);\n'
        # The fast path: the payload fits the buffer that the guest gave.
        # It is written there, and the guest calls no take.
        'if (size_ <= instance_->payload_capacity()) {\n'
        "// The payload fits the guest's buffer: it is written there now, "
        'and the\n'
        '// guest calls no take.\n'
        'PayloadWriter& writer_ = instance_->StartPayloadWrite();\n'
        'WriteParams(writer_, params_);\n'
        'DCHECK(writer_.size() == size_);\n'
        # The fast path makes the call, and returns.
        'const uint32_t result_ = raw::cobalt_demo_on_event(*instance_, '
        'static_cast<uint32_t>(size_));\n'
        'DCHECK(!env || instance_->EndExport());\n'
        'return static_cast<CobaltDemoState>(result_);\n'
        '}\n'
        # The slow path: the env gets a callback that writes the parameters.
        # It has their address, and does not own them. The lambda captures
        # nothing.
        '// It does not fit: take writes it, during the call. The callback '
        'has the\n'
        '// address of `params_`: the env drops it below, before `params_` '
        'is gone.\n'
        'instance_->KeepPayloadForTake(size_, base::BindOnce('
        '[](const cobalt_demo_on_event_params_* value_, '
        'PayloadWriter& writer_) {\n'
        'WriteParams(writer_, *value_);\n'
        '}, base::Unretained(&params_)));\n'
        'const uint32_t result_ = raw::cobalt_demo_on_event(*instance_, '
        'static_cast<uint32_t>(size_));\n'
        # The env drops the callback, unless the instance is dead or gone:
        # `env` is null then.
        '// The env drops a payload that the guest did not take. A dead '
        'instance\n'
        '// has done so already (Fault()).\n'
        'if (env) { instance_->ClearPayload(); }\n'
        'DCHECK(!env || instance_->EndExport());\n'
        'return static_cast<CobaltDemoState>(result_);\n'
        '}\n',
        self.glue)

  def test_structs_and_functions_of_the_payload_of_an_export(self):
    # In the unnamed namespace: the parameters as host code passes them,
    # the header of the payload, and PayloadSize and WriteParams for the
    # parameters. Their names are those of the export's function.
    self.assertIn(
        '// The parameters of cobalt_demo_on_event(), as host code passes '
        'them.\n'
        'struct cobalt_demo_on_event_params_ {\n'
        'std::string_view name;\n'
        'CobaltDemoState s;\n'
        'base::span<const CobaltDemoInfo> infos;\n'
        '};\n'
        '// The header of its payload: the parameters, as they are in the '
        'guest\'s\n'
        '// memory.\n'
        'struct cobalt_demo_on_event_header_ {\n'
        'guest::string_view name;\n'
        'CobaltDemoState s;\n'
        'guest::span<const CobaltDemoInfo> infos;\n'
        '};\n'
        'static_assert(sizeof(cobalt_demo_on_event_header_) == 20 && '
        'alignof(cobalt_demo_on_event_header_) == 4);\n'
        '\n'
        '// The size of the payload: the header, and the data.\n'
        'size_t PayloadSize(const cobalt_demo_on_event_params_& value) {\n'
        'size_t size_ = PayloadAlign(sizeof(cobalt_demo_on_event_header_));\n'
        'size_ += PayloadAlign(value.name.size());\n'
        'size_ += PayloadAlign(value.infos.size_bytes());\n'
        'return size_;\n'
        '}\n'
        '\n'
        '// Writes the parameters into a payload. It makes room for the '
        'header, which\n'
        '// is the first thing in the payload, and then does what '
        'WriteStruct() does\n'
        '// for a struct: it fills the header, with its data after it, and '
        'writes it.\n'
        'void WriteParams(PayloadWriter& writer, '
        'const cobalt_demo_on_event_params_& value) {\n'
        'cobalt_demo_on_event_header_ header_;\n'
        'const uint32_t header_address_ = writer.Reserve(sizeof(header_));\n'
        'header_.name = {writer.AppendString(value.name), '
        'static_cast<uint32_t>(value.name.size())};\n'
        'header_.s = value.s;\n'
        'header_.infos = {writer.Append(value.infos.data(), '
        'value.infos.size_bytes()), '
        'static_cast<uint32_t>(value.infos.size())};\n'
        'writer.Write(header_address_, header_);\n'
        '}\n', self.glue)
    # An export with no payload, and a callback type with none, have no
    # such struct.
    self.assertNotIn('cobalt_demo_on_tick_params_', self.glue)
    self.assertNotIn('CobaltDemoReadyCallbackParams_', self.glue)

  def test_export_with_scalars_and_the_zero_value_of_a_bool(self):
    self.assertIn(
        'bool cobalt_demo_on_tick(const WasmEnvPtr& env, uint32_t n) {\n'
        'WasmEnv* instance_ = env.get();\n'
        'if (!instance_) { return false; }\n'
        'DCHECK(instance_->BeginExport());\n'
        'const uint32_t result_ = raw::cobalt_demo_on_tick(*instance_, n);\n'
        'DCHECK(!env || instance_->EndExport());\n'
        'return result_ != 0;\n'
        '}\n', self.glue)

  def test_float_constant_with_a_whole_value(self):
    self.assertIn('inline constexpr float COBALT_DEMO_WHOLE = 4.0f;',
                  self.files['demo_host.h'])


class CppPayloadTest(unittest.TestCase):
  """R16.37 to R16.41: the size of a payload, and how it is written, for
      structs inside structs and arrays, and for a callback."""

  @classmethod
  def setUpClass(cls):
    idl = (
        '#include "runtime.widl"\n'
        'interface demo {\n'
        'struct Inner { string s; int64_t t; };\n'
        'struct Outer { uint32_t n; Inner inner; ARRAY(Inner) items; '
        'ARRAY(Bytes) chunks; };\n'
        'typedef void NoteCallback(uint32_t n, string note);\n'
        'MODULE_IMPORT void listen(NoteCallback on_note);\n'
        'MODULE_EXPORT uint32_t send(Outer one, ARRAY(Outer) many, bool b);\n'
        '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    assert mod is not None, [d.format() for d in rep.diagnostics]
    cls.glue = emit_cpp.CppEmitter(mod).files()['demo_glue.cc']

  def test_size_of_a_struct_with_structs_and_arrays(self):
    # A plain field adds nothing. An indirect struct adds what its own
    # DataSize says. An array whose elements are not plain adds its
    # elements as they are in memory, and the data of each.
    self.assertIn(
        '// The bytes that `value` needs in the data of a payload.\n'
        'size_t DataSize(const CobaltDemoOuter& value) {\n'
        'size_t size_ = 0;\n'
        'size_ += DataSize(value.inner);\n'
        'size_ += PayloadAlign(value.items.size() * '
        'sizeof(guest::CobaltDemoInner));\n'
        'for (const auto& e0_ : value.items) {\n'
        'size_ += DataSize(e0_);\n'
        '}\n'
        'size_ += PayloadAlign(value.chunks.size() * '
        'sizeof(guest::span<const uint8_t>));\n'
        'for (const auto& e0_ : value.chunks) {\n'
        'size_ += PayloadAlign(e0_.size_bytes());\n'
        '}\n'
        'return size_;\n'
        '}\n', self.glue)

  def test_write_of_a_struct_with_structs_and_arrays(self):
    # The struct is filled in a local, and written at `address`. A field
    # that is an indirect struct is written after that, in place: at its
    # address in the struct. An element of an array is written at its place
    # in the array: an indirect struct with its WriteStruct, and an array of
    # plain elements as its address and its count.
    self.assertIn(
        'void WriteStruct(PayloadWriter& writer, uint32_t address, '
        'const CobaltDemoOuter& value) {\n'
        'guest::CobaltDemoOuter guest_;\n'
        'guest_.n = value.n;\n'
        'const uint32_t items_ = writer.Reserve(value.items.size() * '
        'sizeof(guest::CobaltDemoInner));\n'
        'for (uint32_t i0_ = 0; i0_ < value.items.size(); ++i0_) {\n'
        'WriteStruct(writer, items_ + '
        'i0_ * uint32_t{sizeof(guest::CobaltDemoInner)}, '
        'value.items[i0_]);\n'
        '}\n'
        'guest_.items = {items_, '
        'static_cast<uint32_t>(value.items.size())};\n'
        'const uint32_t chunks_ = writer.Reserve(value.chunks.size() * '
        'sizeof(guest::span<const uint8_t>));\n'
        'for (uint32_t i0_ = 0; i0_ < value.chunks.size(); ++i0_) {\n'
        'writer.Write(chunks_ + '
        'i0_ * uint32_t{sizeof(guest::span<const uint8_t>)}, '
        'guest::span<const uint8_t>{'
        'writer.Append(value.chunks[i0_].data(), '
        'value.chunks[i0_].size_bytes()), '
        'static_cast<uint32_t>(value.chunks[i0_].size())});\n'
        '}\n'
        'guest_.chunks = {chunks_, '
        'static_cast<uint32_t>(value.chunks.size())};\n'
        'writer.Write(address, guest_);\n'
        'WriteStruct(writer, address + '
        'uint32_t{offsetof(guest::CobaltDemoOuter, inner)}, '
        'value.inner);\n'
        '}\n', self.glue)

  def test_header_with_a_struct_and_an_array_of_structs(self):
    # The struct parameter is a reference in the params struct, and the
    # `guest::` struct in the header, where 64-bit members keep their
    # alignment (R16.11).
    self.assertIn(
        'struct cobalt_demo_send_params_ {\n'
        'const CobaltDemoOuter& one;\n'
        'base::span<const CobaltDemoOuter> many;\n'
        'bool b;\n'
        '};\n', self.glue)
    self.assertIn(
        'struct cobalt_demo_send_header_ {\n'
        'guest::CobaltDemoOuter one;\n'
        'guest::span<const guest::CobaltDemoOuter> many;\n'
        'bool b;\n'
        '};\n'
        'static_assert(sizeof(cobalt_demo_send_header_) == 56 && '
        'alignof(cobalt_demo_send_header_) == 8);\n', self.glue)
    self.assertIn(
        'size_t size_ = PayloadAlign(sizeof(cobalt_demo_send_header_));\n'
        'size_ += DataSize(value.one);\n'
        'size_ += PayloadAlign(value.many.size() * '
        'sizeof(guest::CobaltDemoOuter));\n'
        'for (const auto& e0_ : value.many) {\n'
        'size_ += DataSize(e0_);\n'
        '}\n'
        'return size_;\n', self.glue)
    self.assertIn(
        'cobalt_demo_send_header_ header_;\n'
        'const uint32_t header_address_ = writer.Reserve(sizeof(header_));\n'
        'const uint32_t many_ = writer.Reserve(value.many.size() * '
        'sizeof(guest::CobaltDemoOuter));\n'
        'for (uint32_t i0_ = 0; i0_ < value.many.size(); ++i0_) {\n'
        'WriteStruct(writer, many_ + '
        'i0_ * uint32_t{sizeof(guest::CobaltDemoOuter)}, '
        'value.many[i0_]);\n'
        '}\n'
        'header_.many = {many_, static_cast<uint32_t>(value.many.size())};\n'
        'header_.b = value.b;\n'
        'writer.Write(header_address_, header_);\n'
        'WriteStruct(writer, header_address_ + '
        'uint32_t{offsetof(cobalt_demo_send_header_, one)}, '
        'value.one);\n'
        '}\n', self.glue)

  def test_function_that_a_callback_with_a_payload_runs(self):
    # The structs of a callback type have the name of the type. With no
    # result, the fast path ends with a plain `return;`.
    self.assertIn(
        '// The parameters of RunCobaltDemoNoteCallback(), as host code '
        'passes them.\n'
        'struct CobaltDemoNoteCallbackParams_ {\n'
        'uint32_t n;\n'
        'std::string_view note;\n'
        '};\n', self.glue)
    self.assertIn(
        'void RunCobaltDemoNoteCallback(const WasmEnvPtr& env_, uint32_t id_, '
        'uint32_t n, std::string_view note) {\n'
        'WasmEnv* instance_ = env_.get();\n'
        'if (!instance_) { return; }\n'
        'DCHECK(instance_->BeginExport());\n'
        'const CobaltDemoNoteCallbackParams_ params_{n, note};\n'
        'const size_t size_ = PayloadSize(params_);\n'
        'if (size_ <= instance_->payload_capacity()) {\n'
        "// The payload fits the guest's buffer: it is written there now, "
        'and the\n'
        '// guest calls no take.\n'
        'PayloadWriter& writer_ = instance_->StartPayloadWrite();\n'
        'WriteParams(writer_, params_);\n'
        'DCHECK(writer_.size() == size_);\n'
        'raw::cobalt_runtime_run_vi(*instance_, id_, '
        'static_cast<uint32_t>(size_));\n'
        'DCHECK(!env_ || instance_->EndExport());\n'
        'return;\n'
        '}\n'
        '// It does not fit: take writes it, during the call. The callback '
        'has the\n'
        '// address of `params_`: the env drops it below, before `params_` '
        'is gone.\n'
        'instance_->KeepPayloadForTake(size_, base::BindOnce('
        '[](const CobaltDemoNoteCallbackParams_* value_, '
        'PayloadWriter& writer_) {\n'
        'WriteParams(writer_, *value_);\n'
        '}, base::Unretained(&params_)));\n'
        'raw::cobalt_runtime_run_vi(*instance_, id_, '
        'static_cast<uint32_t>(size_));\n'
        '// The env drops a payload that the guest did not take. A dead '
        'instance\n'
        '// has done so already (Fault()).\n'
        'if (env_) { instance_->ClearPayload(); }\n'
        'DCHECK(!env_ || instance_->EndExport());\n'
        '}\n', self.glue)


class CppEnumChecksTest(unittest.TestCase):
  """R16.9, R16.43: `IsValid`, and the DCHECKs of enums from the guest at
      every depth."""

  @classmethod
  def setUpClass(cls):
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'enum Mode { OFF = 0, ON = 1, FAR = 1000 };\n'
           'typedef ARRAY(Mode, 2) Row;\n'
           'typedef ARRAY(Mode) Modes;\n'
           'struct Pair2 { Mode a; uint32_t n; Mode b; };\n'
           'struct Grid { ARRAY(Row, 3) cells; Pair2 pair; };\n'
           'struct Holder { Mode mode; string tag; Pair2 pair; '
           'ARRAY(Pair2) pairs; };\n'
           'MODULE_IMPORT void put(Mode m, Pair2 p, ARRAY(Mode) modes, '
           'Holder h,\n'
           '    ARRAY(Modes) nested, Grid grid, Mode* out);\n'
           'MODULE_EXPORT Mode get();\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    assert mod is not None, [d.format() for d in rep.diagnostics]
    files = emit_cpp.CppEmitter(mod).files()
    cls.host = files['demo_host.h']
    cls.glue = files['demo_glue.cc']

  def test_is_valid_of_an_enum_and_of_plain_structs(self):
    # A switch with no default, for an enum with gaps too.
    self.assertIn(
        '};\n'
        '\n'
        '// True for the values that the enum declares.\n'
        'inline constexpr bool IsValid(CobaltDemoMode value) {\n'
        'switch (value) {\n'
        'case COBALT_DEMO_MODE_OFF:\n'
        'case COBALT_DEMO_MODE_ON:\n'
        'case COBALT_DEMO_MODE_FAR:\n'
        'return true;\n'
        '}\n'
        'return false;\n'
        '}\n', self.host)
    # After the layout checks of a plain struct.
    self.assertIn(
        'static_assert(offsetof(CobaltDemoPair2, b) == 8);\n'
        '\n'
        '// True if all of its enums are declared.\n'
        'inline constexpr bool IsValid(const CobaltDemoPair2& value) {\n'
        'return IsValid(value.a) && IsValid(value.b);\n'
        '}\n', self.host)
    # A fixed-size array of enums, and a plain struct inside a plain struct.
    self.assertIn(
        'inline constexpr bool IsValid(const CobaltDemoGrid& value) {\n'
        'for (const auto& e0_ : value.cells) {\n'
        'for (const auto& e1_ : e0_) {\n'
        'if (!IsValid(e1_)) { return false; }\n'
        '}\n'
        '}\n'
        'if (!IsValid(value.pair)) { return false; }\n'
        'return true;\n'
        '}\n', self.host)
    # An indirect struct has none.
    self.assertNotIn('IsValid(const CobaltDemoHolder&', self.host)
    self.assertNotIn('#include "base/check.h"', self.host)

  def test_dchecks_of_the_arguments_of_an_import(self):
    # The whole body of the raw function. The DCHECK of an enum argument is
    # where the argument is cast. The DCHECKs that read what a check gave
    # (a plain struct, an array of plain elements) come after the test of
    # the checks: a check that failed gave null. The glue does not look
    # inside an indirect struct (`h`) or an array of arrays (`nested`):
    # host code reads them in place, so their enums have no DCHECK. A `*`
    # value has none either: the host writes it.
    self.assertIn(
        'DCHECK(env.BeginImport());\n'
        'const auto m_ = static_cast<CobaltDemoMode>(m);\n'
        'DCHECK(IsValid(m_));\n'
        'const CobaltDemoPair2* p_ = '
        'env.GuestValue<const CobaltDemoPair2>(p);\n'
        'const base::span<const CobaltDemoMode> modes_ = '
        'env.GuestArray<const CobaltDemoMode>(modes, modes_count);\n'
        'const guest::CobaltDemoHolder* h_ = '
        'env.GuestValue<const guest::CobaltDemoHolder>(h);\n'
        'const base::span<const guest::span<const CobaltDemoMode>> nested_ = '
        'env.GuestArray<const guest::span<const CobaltDemoMode>>('
        'nested, nested_count);\n'
        'const CobaltDemoGrid* grid_ = '
        'env.GuestValue<const CobaltDemoGrid>(grid);\n'
        'CobaltDemoMode* out_ = env.GuestValue<CobaltDemoMode>(out);\n'
        'if (env.is_dead()) { return; }\n'
        'DCHECK(IsValid(*p_));\n'
        'for (const auto& e0_ : modes_) {\n'
        'DCHECK(IsValid(e0_));\n'
        '}\n'
        'DCHECK(IsValid(*grid_));\n'
        'cobalt::wasm::cobalt_demo_put(env.GetWeakPtr(), m_, *p_, modes_, '
        '*h_, nested_, *grid_, out_);\n'
        'DCHECK(env.EndImport());\n'
        '}\n', self.glue)
    self.assertEqual(self.glue.count('DCHECK(IsValid('), 4)
    self.assertIn('#include "base/check.h"\n', self.glue)

  def test_guest_struct_of_an_indirect_struct_keeps_its_enums(self):
    # The enums and the plain structs of an indirect struct are fields of
    # its `guest::` struct, as they are in memory, and an array of them is
    # a `guest::span`.
    self.assertIn(
        'namespace guest {\n'
        '\n'
        '// `CobaltDemoHolder` as it is in the guest\'s memory and in a '
        'payload.\n'
        'struct CobaltDemoHolder {\n'
        'CobaltDemoMode mode;\n'
        'guest::string_view tag;\n'
        'CobaltDemoPair2 pair;\n'
        'guest::span<const CobaltDemoPair2> pairs;\n'
        '};\n'
        'static_assert(sizeof(CobaltDemoHolder) == 32 && '
        'alignof(CobaltDemoHolder) == 4);\n', self.host)
    # No export or callback sends it. It has the struct that host code
    # fills all the same, before its `guest::` struct: host code can fill it
    # with what it has read of the guest's struct.
    self.assertIn(
        'struct CobaltDemoHolder {\n'
        'CobaltDemoMode mode;\n'
        'std::string_view tag;\n'
        'CobaltDemoPair2 pair;\n'
        'base::span<const CobaltDemoPair2> pairs;\n'
        '};\n'
        '\n'
        'namespace guest {\n', self.host)
    self.assertEqual(self.host.count('struct CobaltDemoHolder {'), 2)
    self.assertIn(
        'void cobalt_demo_put(const WasmEnvPtr& env, CobaltDemoMode m, '
        'const CobaltDemoPair2& p, base::span<const CobaltDemoMode> modes, '
        'const guest::CobaltDemoHolder& h, '
        'base::span<const guest::span<const CobaltDemoMode>> nested, '
        'const CobaltDemoGrid& grid, CobaltDemoMode* out);', self.host)

  def test_no_dcheck_of_the_result_of_an_export(self):
    # A dead instance gives the zero value, which the enum may not declare.
    # The one DCHECK after the call is that of EndExport().
    self.assertIn(
        'const uint32_t result_ = raw::cobalt_demo_get(*instance_);\n'
        'DCHECK(!env || instance_->EndExport());\n'
        'return static_cast<CobaltDemoMode>(result_);\n', self.glue)


class CppAlignasAndTestdataTest(unittest.TestCase):
  """R16.11 `alignas(8)`, `static_assert`s, and `testdata/zoo` & `wide`."""

  _RT = testing_util.runtime_text(
      'MODULE_EXPORT uint64_t run_ji(uint32_t id, uint32_t a0);\n'
      'MODULE_EXPORT void run_vjd(uint32_t id, uint64_t a0, double a1);\n')

  _IDL = (
      '#include "runtime.widl"\n'
      'interface demo {\n'
      'const int64_t C_I64 = -42;\n'
      'const uint64_t C_U64 = 42;\n'
      'const double C_F64 = 1.5;\n'
      'const uint32_t C_U32 = 7;\n'
      'const float C_F32 = 2.5;\n'
      'enum Mode { FAST = 0, SLOW = 1 };\n'
      'typedef int64_t Time;\n'
      'typedef Time Later;\n'
      'typedef uint32_t Count32;\n'
      'typedef ARRAY(uint64_t, 3) Triple;\n'
      'typedef ARRAY(Triple, 2) Grid;\n'
      'typedef ARRAY(uint32_t, 2) Pair32;\n'
      'typedef ARRAY(uint64_t) Span64;\n'
      'struct SmallPlain { uint32_t x; float y; };\n'
      'struct WideBox { bool tag; int64_t val; };\n'
      'typedef ARRAY(WideBox, 2) TwoBoxes;\n'
      'struct SmallInd { string label; uint32_t code; };\n'
      'struct WideInd { string label; double score; };\n'
      'struct AllPlain {\n'
      '  int32_t m_i32;\n'
      '  uint32_t m_u32;\n'
      '  Count32 m_td_u32;\n'
      '  float m_f32;\n'
      '  bool m_bool;\n'
      '  Mode m_enum;\n'
      '  ARRAY(uint8_t, 3) m_arr_u8;\n'
      '  ARRAY(uint32_t, 2) m_arr_u32;\n'
      '  Pair32 m_td_arr_u32;\n'
      '  ARRAY(Mode, 2) m_arr_enum;\n'
      '  SmallPlain m_small_struct;\n'
      '  WideBox m_wide_struct;\n'
      '  ARRAY(SmallPlain, 2) m_arr_small_struct;\n'
      '  ARRAY(WideBox, 2) m_arr_wide_struct;\n'
      '  TwoBoxes m_td_arr_wide_struct;\n'
      '  int64_t w_i64;\n'
      '  uint64_t w_u64;\n'
      '  double w_f64;\n'
      '  Time w_td_i64;\n'
      '  Later w_td_chain;\n'
      '  ARRAY(int64_t, 2) w_arr_i64;\n'
      '  ARRAY(uint64_t, 2) w_arr_u64;\n'
      '  ARRAY(double, 2) w_arr_f64;\n'
      '  ARRAY(Later, 2) w_arr_td;\n'
      '  Triple w_td_arr;\n'
      '  Grid w_td_nested;\n'
      '};\n'
      'struct AllIndirect {\n'
      '  int32_t m_i32;\n'
      '  uint32_t m_u32;\n'
      '  float m_f32;\n'
      '  bool m_bool;\n'
      '  Mode m_enum;\n'
      '  string m_str;\n'
      '  ARRAY(uint32_t) m_var_u32;\n'
      '  ARRAY(int64_t) m_var_i64;\n'
      '  ARRAY(double) m_var_f64;\n'
      '  Span64 m_td_var_u64;\n'
      '  SmallPlain m_small_struct;\n'
      '  WideBox m_wide_struct;\n'
      '  ARRAY(WideBox, 2) m_arr_wide_struct;\n'
      '  SmallInd m_small_ind;\n'
      '  WideInd m_wide_ind;\n'
      '  int64_t w_i64;\n'
      '  uint64_t w_u64;\n'
      '  double w_f64;\n'
      '  Time w_td_i64;\n'
      '  Later w_td_chain;\n'
      '  ARRAY(double, 2) w_arr_f64;\n'
      '  ARRAY(Later, 2) w_arr_td;\n'
      '  Triple w_td_arr;\n'
      '  Grid w_td_nested;\n'
      '};\n'
      'typedef void PayloadCb(\n'
      '  uint32_t m_u32, float m_f32, bool m_bool, Mode m_enum, string m_str,\n'
      '  ARRAY(int64_t) m_var_i64, Span64 m_td_var_u64,\n'
      '  WideBox m_wide_struct, ARRAY(WideBox, 2) m_arr_wide_struct,\n'
      '  WideInd m_wide_ind, int64_t w_i64, uint64_t w_u64, double w_f64,\n'
      '  Time w_td_i64, Later w_td_chain, ARRAY(double, 2) w_arr_f64,\n'
      '  Triple w_td_arr, Grid w_td_nested);\n'
      'typedef int64_t ScalarPayloadCb(\n'
      '  uint32_t m_u32, int64_t w_i64, bool m_bool, uint64_t w_u64,\n'
      '  float m_f32, double w_f64);\n'
      'typedef void NoPayloadCb(int64_t a, double b);\n'
      'MODULE_IMPORT int64_t imp(\n'
      '  int64_t a, uint64_t b, double c, Time d, Triple e, Grid f,\n'
      '  WideBox g, AllIndirect h, ARRAY(int64_t) xs,\n'
      '  int64_t* out_i64, double* out_f64, Triple* out_triple,\n'
      '  WideBox* out_box, ARRAY(uint64_t)* out_buf,\n'
      '  PayloadCb cb1, ScalarPayloadCb cb2, NoPayloadCb cb3);\n'
      'MODULE_EXPORT void exp_payload(\n'
      '  uint32_t m_u32, float m_f32, bool m_bool, Mode m_enum, string m_str,\n'
      '  ARRAY(int64_t) m_var_i64, Span64 m_td_var_u64,\n'
      '  WideBox m_wide_struct, ARRAY(WideBox, 2) m_arr_wide_struct,\n'
      '  WideInd m_wide_ind, int64_t w_i64, uint64_t w_u64, double w_f64,\n'
      '  Time w_td_i64, Later w_td_chain, ARRAY(double, 2) w_arr_f64,\n'
      '  Triple w_td_arr, Grid w_td_nested);\n'
      'MODULE_EXPORT double exp_scalars(int64_t a, uint64_t b, double c);\n'
      '}\n')

  def _assert_w_vs_m_rule(self, fields):
    self.assertTrue(any(k.startswith('w_') for k in fields), fields)
    self.assertTrue(any(k.startswith('m_') for k in fields), fields)
    for name, decl in fields.items():
      if name.startswith('w_'):
        self.assertTrue(
            decl.startswith('alignas(8) '),
            f'Expected alignas(8) on {name}: {decl}')
      elif name.startswith('m_'):
        self.assertNotIn('alignas', decl, f'Unexpected alignas on {name}')
      else:
        self.fail(f'Unclassified field {name}: {decl}')

  def test_alignas_placement_in_api_structs_guest_structs_and_headers(self):
    mod, rep = testing_util.analyze_idl(self._IDL, runtime_idl=self._RT)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    self.assertEqual(rep.diagnostics, [])
    cpp = emit_cpp.CppEmitter(mod).files()
    host_h = cpp['demo_host.h']
    raw_h = cpp['demo_raw.h']
    glue_cc = cpp['demo_glue.cc']

    plain_fields = _extract_struct_fields(host_h, 'struct CobaltDemoAllPlain {')
    self.assertEqual(len(plain_fields), 26)
    self._assert_w_vs_m_rule(plain_fields)

    # Only an import receives `AllIndirect`. It has two structs all the
    # same: the one that host code fills, which has no `alignas`, and then
    # the `guest::` one, which has the wire ABI layout.
    self.assertEqual(host_h.count('struct CobaltDemoAllIndirect {'), 2)
    filled_fields = _extract_struct_fields(host_h,
                                           'struct CobaltDemoAllIndirect {')
    self.assertEqual(len(filled_fields), 24)
    self.assertFalse(
        [field for field in filled_fields.values() if 'alignas' in field])
    self.assertEqual(filled_fields['m_str'], 'std::string_view m_str;')
    self.assertEqual(filled_fields['m_var_i64'],
                     'base::span<const int64_t> m_var_i64;')
    ind_fields = _extract_struct_fields(
        host_h, 'struct CobaltDemoAllIndirect {', occurrence=1)
    self.assertEqual(len(ind_fields), 24)
    self._assert_w_vs_m_rule(ind_fields)
    self.assertEqual(ind_fields['m_str'], 'guest::string_view m_str;')
    self.assertEqual(ind_fields['m_var_i64'],
                     'guest::span<const int64_t> m_var_i64;')
    self.assertEqual(ind_fields['m_td_var_u64'],
                     'guest::span<const uint64_t> m_td_var_u64;')
    self.assertEqual(ind_fields['m_wide_ind'],
                     'guest::CobaltDemoWideInd m_wide_ind;')
    self.assertIn('static_assert(sizeof(CobaltDemoAllIndirect) == ', host_h)
    # A callback and an export send `WideInd`: the struct that host code
    # fills comes first, and has no layout that matters.
    self.assertEqual(
        _extract_struct_fields(host_h, 'struct CobaltDemoWideInd {'), {
            'label': 'std::string_view label;',
            'score': 'double score;',
        })
    self.assertEqual(
        _extract_struct_fields(
            host_h, 'struct CobaltDemoWideInd {', occurrence=1), {
                'label': 'guest::string_view label;',
                'score': 'alignas(8) double score;',
            })
    self.assertEqual(host_h.count('struct CobaltDemoWideInd {'), 2)
    self.assertIn(
        'static_assert(sizeof(CobaltDemoWideInd) == 16 && '
        'alignof(CobaltDemoWideInd) == 8);', host_h)
    self.assertIn(
        'static_assert(sizeof(CobaltDemoWideBox) == 16 && '
        'alignof(CobaltDemoWideBox) == 8);', host_h)
    self.assertIn('static_assert(offsetof(CobaltDemoWideBox, val) == 8);',
                  host_h)

    # The raw header has no struct.
    self.assertNotIn('struct', raw_h)

    exp_hdr = _extract_header_fields(glue_cc, 'cobalt_demo_exp_payload_header_')
    self.assertEqual(len(exp_hdr), 18)
    self._assert_w_vs_m_rule(exp_hdr)
    cb_hdr = _extract_header_fields(glue_cc, 'CobaltDemoPayloadCbHeader_')
    self.assertEqual(cb_hdr, exp_hdr)
    scalar_cb_hdr = _extract_header_fields(glue_cc,
                                           'CobaltDemoScalarPayloadCbHeader_')
    self.assertEqual(len(scalar_cb_hdr), 6)
    self._assert_w_vs_m_rule(scalar_cb_hdr)

    self.assertEqual(host_h.count('alignas'), 22)
    self.assertEqual(raw_h.count('alignas'), 0)
    self.assertEqual(glue_cc.count('alignas'), 19)

  def test_non_member_declarations_never_use_alignas(self):
    mod, rep = testing_util.analyze_idl(self._IDL, runtime_idl=self._RT)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod).files()
    host_h = cpp['demo_host.h']
    # `alignas` is on members of structs only: a line that has it is one
    # member, `alignas(8) <type> <name>;`, and nothing else has it.
    member = re.compile(r'^alignas\(8\) [\w:<>, ]+ \w+;( *//.*)?$')
    for name in ('demo_host.h', 'demo_raw.h', 'demo_glue.cc'):
      for line in cpp[name].splitlines():
        if 'alignas' in line:
          self.assertRegex(line.strip(), member, name)
    self.assertIn('using CobaltDemoTriple = std::array<uint64_t, 3>;', host_h)
    self.assertIn(
        'double cobalt_demo_exp_scalars(const WasmEnvPtr& env, int64_t a, '
        'uint64_t b, double c);', host_h)
    self.assertIn(
        'double cobalt_demo_exp_scalars(WasmEnv& env, uint64_t a, uint64_t b, '
        'double c);', cpp['demo_raw.h'])

  def test_direct_nested_fixed_array_without_typedef_gets_alignas(self):
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'struct MatPlain {\n'
           '  bool flag;\n'
           '  ARRAY(ARRAY(int64_t, 2), 3) cells;\n'
           '  ARRAY(ARRAY(uint32_t, 2), 3) narrow;\n'
           '};\n'
           'struct MatInd {\n'
           '  string tag;\n'
           '  ARRAY(ARRAY(double, 2), 2) weights;\n'
           '};\n'
           'typedef void MatCb(bool flag, ARRAY(ARRAY(uint64_t, 2), 2) grid);\n'
           'MODULE_IMPORT void take_cb(MatCb cb);\n'
           'MODULE_EXPORT void send_mat('
           'bool flag, ARRAY(ARRAY(double, 3), 2) grid);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl, runtime_idl=self._RT)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    cpp = emit_cpp.CppEmitter(mod).files()
    self.assertEqual(
        _extract_struct_fields(cpp['demo_host.h'],
                               'struct CobaltDemoMatPlain {'),
        {
            'flag': 'bool flag;',
            'cells': 'alignas(8) std::array<std::array<int64_t, 2>, 3> cells;',
            'narrow': 'std::array<std::array<uint32_t, 2>, 3> narrow;',
        })
    # The struct that host code fills has no `alignas`: its layout does not
    # matter. The `guest::` struct, which follows it, has.
    self.assertEqual(
        _extract_struct_fields(cpp['demo_host.h'], 'struct CobaltDemoMatInd {'),
        {
            'tag': 'std::string_view tag;',
            'weights': 'std::array<std::array<double, 2>, 2> weights;',
        })
    self.assertEqual(
        _extract_struct_fields(
            cpp['demo_host.h'], 'struct CobaltDemoMatInd {', occurrence=1), {
                'tag':
                    'guest::string_view tag;',
                'weights':
                    'alignas(8) std::array<std::array<double, 2>, 2> weights;',
            })
    self.assertEqual(
        _extract_header_fields(cpp['demo_glue.cc'], 'CobaltDemoMatCbHeader_'), {
            'flag': 'bool flag;',
            'grid': 'alignas(8) std::array<std::array<uint64_t, 2>, 2> grid;',
        })
    self.assertEqual(
        _extract_header_fields(cpp['demo_glue.cc'],
                               'cobalt_demo_send_mat_header_'),
        {
            'flag': 'bool flag;',
            'grid': 'alignas(8) std::array<std::array<double, 3>, 2> grid;',
        })

  def test_zoo_and_wide_cpp_emission(self):
    zoo_mod, zoo_rep = testing_util.analyze_zoo()
    self.assertIsNotNone(zoo_mod, [d.format() for d in zoo_rep.diagnostics])
    zoo_cpp = emit_cpp.CppEmitter(zoo_mod).files()
    self.assertEqual(
        sorted(zoo_cpp.keys()), [
            'runtime_host.h',
            'runtime_raw.h',
            'shapes_glue.cc',
            'shapes_host.h',
            'shapes_raw.h',
            'zoo_glue.cc',
            'zoo_host.h',
            'zoo_raw.h',
        ])
    self.assertIn('(-9223372036854775807 - 1)', zoo_cpp['zoo_host.h'])
    self.assertIn('18446744073709551615u', zoo_cpp['zoo_host.h'])
    self.assertIn('1e+17', zoo_cpp['zoo_host.h'])
    # 3-level nested array `cube` (`ARRAY(ARRAY(ARRAY(string)))`): an import
    # is given it as it is in the guest's memory, and an export builds it
    # in the payload, with a loop for each depth.
    self.assertIn(
        'base::span<const guest::span<const guest::span<'
        'const guest::string_view>>> cube);', zoo_cpp['zoo_host.h'])
    self.assertIn(
        'const uint32_t cube2_ = writer.Reserve(value.cube[i0_][i1_].size() * '
        'sizeof(guest::string_view));', zoo_cpp['zoo_glue.cc'])
    self.assertIn('for (uint32_t i2_ = 0;', zoo_cpp['zoo_glue.cc'])
    self.assertIn('RunCobaltShapesSeekCallback', zoo_cpp['zoo_glue.cc'])
    # `Herd` is received by an import and sent by an export: it has both
    # structs, and each function names its own.
    self.assertEqual(zoo_cpp['zoo_host.h'].count('struct CobaltZooHerd {'), 2)
    self.assertIn(
        'bool cobalt_zoo_set_herd(const WasmEnvPtr& env, '
        'const guest::CobaltZooHerd& herd, '
        'base::span<const guest::CobaltZooHerd> herds, ', zoo_cpp['zoo_host.h'])
    self.assertIn(
        'bool cobalt_zoo_on_herd(const WasmEnvPtr& env, '
        'const CobaltZooHerd& herd, base::span<const CobaltZooHerd> herds, ',
        zoo_cpp['zoo_host.h'])
    for text in zoo_cpp.values():
      self.assertNotIn('arena', text)
      self.assertNotIn('wire', text)

    wide_mod, wide_rep = testing_util.analyze_wide()
    self.assertIsNotNone(wide_mod, [d.format() for d in wide_rep.diagnostics])
    wide_cpp = emit_cpp.CppEmitter(wide_mod).files()
    plain_f = _extract_struct_fields(wide_cpp['wide_host.h'],
                                     'struct CobaltWidePlain {')
    for wide_field in ('b', 'd', 'f', 'h', 'j', 'l', 'n', 'p', 'r'):
      self.assertTrue(plain_f[wide_field].startswith('alignas(8) '), wide_field)
    outer_f = _extract_struct_fields(wide_cpp['wide_host.h'],
                                     'struct CobaltWideOuter {')
    # Struct members get alignment from their own members, so no `alignas(8)`.
    self.assertNotIn('alignas', outer_f['inner'])
    self.assertNotIn('alignas', outer_f['two'])


class CppOptionalTest(unittest.TestCase):
  """R16.9 to R16.13, R16.24, R16.34, R16.38: an `OPTIONAL(T)` as a field
      and as a parameter, in the API and in the glue."""

  @classmethod
  def setUpClass(cls):
    mod, rep = testing_util.analyze_idl(testing_util.OPTIONAL_IDL)
    assert mod is not None, [d.format() for d in rep.diagnostics]
    files = emit_cpp.CppEmitter(mod).files()
    cls.host = files['demo_host.h']
    cls.glue = files['demo_glue.cc']

  def test_the_two_structs_of_a_struct_with_optional_fields(self):
    # The struct that host code fills has a std::optional, of the struct
    # that host code fills. Its `guest::` struct has the address, as a
    # guest::optional: of the `guest::` struct for an indirect struct, and
    # of the type itself for a plain one.
    self.assertIn(
        'struct CobaltDemoTrack {\n'
        'std::string_view label;\n'
        'std::optional<CobaltDemoKeyInfo> key;\n'
        'std::optional<CobaltDemoConfig> config;\n'
        'std::optional<CobaltDemoMatrix> matrix;\n'
        '};\n'
        '\n'
        'namespace guest {\n'
        '\n'
        "// `CobaltDemoTrack` as it is in the guest's memory and in a "
        'payload.\n'
        'struct CobaltDemoTrack {\n'
        'guest::string_view label;\n'
        'guest::optional<const guest::CobaltDemoKeyInfo> key;\n'
        'guest::optional<const CobaltDemoConfig> config;\n'
        'guest::optional<const CobaltDemoMatrix> matrix;\n'
        '};\n'
        'static_assert(sizeof(CobaltDemoTrack) == 20 && '
        'alignof(CobaltDemoTrack) == 4);\n'
        'static_assert(offsetof(CobaltDemoTrack, label) == 0);\n'
        'static_assert(offsetof(CobaltDemoTrack, key) == 8);\n'
        'static_assert(offsetof(CobaltDemoTrack, config) == 12);\n'
        'static_assert(offsetof(CobaltDemoTrack, matrix) == 16);\n', self.host)
    # An address is aligned to 4, whatever it names: no alignas, though a
    # `Config` has a 64-bit member.
    self.assertNotIn('alignas(8) optional', self.host)
    self.assertNotIn('alignas(8) std::optional', self.host)

  def test_optional_parameters_are_pointers(self):
    # In an import the pointer is to the guest's memory: to the `guest::`
    # struct of an indirect struct. In an export and in a callback it is to
    # the host's data.
    self.assertIn(
        'bool cobalt_demo_set_track(const WasmEnvPtr& env, '
        'const guest::CobaltDemoTrack* track, '
        'const CobaltDemoConfig* config, '
        'const std::array<CobaltDemoStatus, 2>* pair, '
        'CobaltDemoTrackCallback callback);\n', self.host)
    self.assertIn(
        'void cobalt_demo_on_track(const WasmEnvPtr& env, '
        'const CobaltDemoTrack* track, const CobaltDemoMatrix* matrix);\n',
        self.host)
    self.assertIn(
        'using CobaltDemoTrackCallback = base::RepeatingCallback<void('
        'uint32_t player, const CobaltDemoTrack& track, '
        'const CobaltDemoConfig* config, const CobaltDemoTrack* other)>;\n',
        self.host)

  def test_includes_of_optional_g7_1(self):
    host_includes = _extract_includes(self.host)
    self.assertIn('<optional>', host_includes)
    self.assertIn('"cobalt/wasm/host/core/guest.h"', host_includes)
    # The glue has no std::optional of its own. It names guest::optional,
    # in the header of a payload.
    glue_includes = _extract_includes(self.glue)
    self.assertNotIn('<optional>', glue_includes)
    self.assertIn('"cobalt/wasm/host/core/guest.h"', glue_includes)

  def test_raw_function_of_an_import_checks_an_address_that_is_not_0(self):
    # 0 is no value: nothing is checked, and host code gets null. The
    # DCHECKs of the enums are for a value that there is.
    self.assertIn(
        'uint32_t cobalt_demo_set_track(WasmEnv& env, uint32_t track, '
        'uint32_t config, uint32_t pair, uint32_t callback) {\n'
        'DCHECK(env.BeginImport());\n'
        'const guest::CobaltDemoTrack* track_ = track == 0 ? nullptr : '
        'env.GuestValue<const guest::CobaltDemoTrack>(track);\n'
        'const CobaltDemoConfig* config_ = config == 0 ? nullptr : '
        'env.GuestValue<const CobaltDemoConfig>(config);\n'
        'const std::array<CobaltDemoStatus, 2>* pair_ = pair == 0 ? nullptr : '
        'env.GuestValue<const std::array<CobaltDemoStatus, 2>>(pair);\n'
        'if (env.is_dead()) { return 0; }\n'
        'if (config_) {\n'
        'DCHECK(IsValid(*config_));\n'
        '}\n'
        'if (pair_) {\n'
        'for (const auto& e0_ : *pair_) {\n'
        'DCHECK(IsValid(e0_));\n'
        '}\n'
        '}\n'
        'const bool result_ = cobalt::wasm::cobalt_demo_set_track('
        'env.GetWeakPtr(), track_, config_, pair_, '
        'base::BindRepeating(&RunCobaltDemoTrackCallback, env.GetWeakPtr(), '
        'callback));\n', self.glue)

  def test_size_of_a_struct_with_optional_fields(self):
    # A value that there is adds itself, as it is in memory, and an
    # indirect struct its own data too.
    self.assertIn(
        'size_t DataSize(const CobaltDemoTrack& value) {\n'
        'size_t size_ = 0;\n'
        'size_ += PayloadAlign(value.label.size());\n'
        'if (value.key) {\n'
        'size_ += PayloadAlign(sizeof(guest::CobaltDemoKeyInfo));\n'
        'size_ += DataSize(*value.key);\n'
        '}\n'
        'if (value.config) {\n'
        'size_ += PayloadAlign(sizeof(CobaltDemoConfig));\n'
        '}\n'
        'if (value.matrix) {\n'
        'size_ += PayloadAlign(sizeof(CobaltDemoMatrix));\n'
        '}\n'
        'return size_;\n'
        '}\n', self.glue)

  def test_write_of_a_struct_with_optional_fields(self):
    # The address is 0, or that of the value in the data: an indirect
    # struct is written there, and a plain value is copied there. The
    # function has no variable for it.
    self.assertIn(
        'void WriteStruct(PayloadWriter& writer, uint32_t address, '
        'const CobaltDemoTrack& value) {\n'
        'guest::CobaltDemoTrack guest_;\n'
        'guest_.label = {writer.AppendString(value.label), '
        'static_cast<uint32_t>(value.label.size())};\n'
        'guest_.key = {0};\n'
        'if (value.key) {\n'
        'guest_.key = {writer.Reserve(sizeof(guest::CobaltDemoKeyInfo))};\n'
        'WriteStruct(writer, guest_.key.address, *value.key);\n'
        '}\n'
        'guest_.config = {0};\n'
        'if (value.config) {\n'
        'guest_.config = {writer.Append(&*value.config, '
        'sizeof(CobaltDemoConfig))};\n'
        '}\n'
        'guest_.matrix = {0};\n'
        'if (value.matrix) {\n'
        'guest_.matrix = {writer.Append(&*value.matrix, '
        'sizeof(CobaltDemoMatrix))};\n'
        '}\n'
        'writer.Write(address, guest_);\n'
        '}\n', self.glue)
    # The struct that an OPTIONAL names is passed too: the glue has its
    # two functions, before those of the struct that names it.
    self.assertLess(
        self.glue.index('size_t DataSize(const CobaltDemoKeyInfo& value)'),
        self.glue.index('size_t DataSize(const CobaltDemoTrack& value)'))

  def test_payload_of_a_callback_with_optional_parameters(self):
    # A parameter is a pointer in the params struct, and an address in the
    # header. A plain value is copied from the pointer as it is.
    self.assertIn(
        'struct CobaltDemoTrackCallbackParams_ {\n'
        'uint32_t player;\n'
        'const CobaltDemoTrack& track;\n'
        'const CobaltDemoConfig* config;\n'
        'const CobaltDemoTrack* other;\n'
        '};\n', self.glue)
    self.assertEqual(
        _extract_header_fields(self.glue, 'CobaltDemoTrackCallbackHeader_'), {
            'player': 'uint32_t player;',
            'track': 'guest::CobaltDemoTrack track;',
            'config': 'guest::optional<const CobaltDemoConfig> config;',
            'other': 'guest::optional<const guest::CobaltDemoTrack> other;',
        })
    self.assertIn(
        'static_assert(sizeof(CobaltDemoTrackCallbackHeader_) == 32 && '
        'alignof(CobaltDemoTrackCallbackHeader_) == 4);\n', self.glue)
    self.assertIn(
        'size_t size_ = PayloadAlign(sizeof(CobaltDemoTrackCallbackHeader_));\n'
        'size_ += DataSize(value.track);\n'
        'if (value.config) {\n'
        'size_ += PayloadAlign(sizeof(CobaltDemoConfig));\n'
        '}\n'
        'if (value.other) {\n'
        'size_ += PayloadAlign(sizeof(guest::CobaltDemoTrack));\n'
        'size_ += DataSize(*value.other);\n'
        '}\n'
        'return size_;\n', self.glue)
    self.assertIn(
        'CobaltDemoTrackCallbackHeader_ header_;\n'
        'const uint32_t header_address_ = writer.Reserve(sizeof(header_));\n'
        'header_.player = value.player;\n'
        'header_.config = {0};\n'
        'if (value.config) {\n'
        'header_.config = {writer.Append(value.config, '
        'sizeof(CobaltDemoConfig))};\n'
        '}\n'
        'header_.other = {0};\n'
        'if (value.other) {\n'
        'header_.other = {writer.Reserve(sizeof(guest::CobaltDemoTrack))};\n'
        'WriteStruct(writer, header_.other.address, *value.other);\n'
        '}\n'
        'writer.Write(header_address_, header_);\n'
        'WriteStruct(writer, header_address_ + '
        'uint32_t{offsetof(CobaltDemoTrackCallbackHeader_, track)}, '
        'value.track);\n'
        '}\n', self.glue)

  def test_payload_of_an_export_with_only_optional_parameters(self):
    self.assertIn(
        'struct cobalt_demo_on_track_params_ {\n'
        'const CobaltDemoTrack* track;\n'
        'const CobaltDemoMatrix* matrix;\n'
        '};\n', self.glue)
    self.assertIn(
        'static_assert(sizeof(cobalt_demo_on_track_header_) == 8 && '
        'alignof(cobalt_demo_on_track_header_) == 4);\n', self.glue)
    self.assertIn(
        'void cobalt_demo_on_track(const WasmEnvPtr& env, '
        'const CobaltDemoTrack* track, const CobaltDemoMatrix* matrix) {\n'
        'WasmEnv* instance_ = env.get();\n'
        'if (!instance_) { return; }\n'
        'DCHECK(instance_->BeginExport());\n'
        'const cobalt_demo_on_track_params_ params_{track, matrix};\n',
        self.glue)


if __name__ == '__main__':
  unittest.main()
