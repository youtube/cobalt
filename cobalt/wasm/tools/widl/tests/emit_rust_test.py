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
"""Direct unit tests for `widl.emit_rust`."""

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
from widl import emit_rust
# pylint: enable=wrong-import-position


def _use_lines(text):
  return [line for line in text.splitlines() if line.startswith('use ')]


class RustLibUsesAndOrderTest(unittest.TestCase):
  """G8.1 to G8.5: `lib.rs`, `use` lines, and item order across the 3 files."""

  def test_lib_rs_and_file_set_g8_2(self):
    files = {
        'runtime.widl': testing_util.runtime_text(),
        'empty.widl': 'interface empty {}\n',
        'zeta.widl': 'interface zeta { const uint32_t X = 1; }\n',
        'alpha.widl': 'interface alpha { const uint32_t Y = 2; }\n',
    }
    mod, rep = testing_util.analyze_files(
        files,
        order=['runtime.widl', 'empty.widl', 'zeta.widl', 'alpha.widl'],
        support_modules=('wire', 'callbacks'))
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod, ('wire', 'callbacks')).files()

    self.assertEqual(
        sorted(rs.keys()), [
            'alpha.rs',
            'alpha_glue.rs',
            'alpha_raw.rs',
            'lib.rs',
            'runtime.rs',
            'runtime_glue.rs',
            'runtime_raw.rs',
            'zeta.rs',
            'zeta_glue.rs',
            'zeta_raw.rs',
        ])
    lib = rs['lib.rs']
    self.assertIn('#![no_std]\n\nextern crate alloc;', lib)
    self.assertIn(
        '#[allow(dead_code)]\nmod callbacks;\n'
        '#[allow(dead_code)]\nmod wire;', lib)
    # Interface modules are declared in alphabetical order, omitting `empty`.
    self.assertNotIn('empty', lib)
    self.assertIn(
        'pub mod alpha;\nmod alpha_glue;\nmod alpha_raw;\n'
        'pub mod runtime;\nmod runtime_glue;\nmod runtime_raw;\n'
        'pub mod zeta;\nmod zeta_glue;\nmod zeta_raw;', lib)

  def test_lib_rs_with_and_without_support_dir(self):
    mod, rep = testing_util.analyze_idl(
        'interface demo { const uint32_t X = 1; }\n',
        support_modules=('wire', 'callbacks'))
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])

    lib_default = emit_rust.RustEmitter(mod,
                                        ('wire', 'callbacks')).files()['lib.rs']
    self.assertIn(
        '#[allow(dead_code)]\nmod callbacks;\n'
        '#[allow(dead_code)]\nmod wire;', lib_default)
    self.assertNotIn('#[path', lib_default)

    lib_parent = emit_rust.RustEmitter(
        mod, ('wire', 'callbacks'), support_dir='..').files()['lib.rs']
    self.assertIn(
        '#[allow(dead_code)]\n#[path = "../callbacks.rs"]\nmod callbacks;\n'
        '#[allow(dead_code)]\n#[path = "../wire.rs"]\nmod wire;', lib_parent)

    lib_sub = emit_rust.RustEmitter(
        mod, ('wire', 'callbacks'), support_dir='../support').files()['lib.rs']
    self.assertIn(
        '#[allow(dead_code)]\n#[path = "../support/callbacks.rs"]\n'
        'mod callbacks;\n'
        '#[allow(dead_code)]\n#[path = "../support/wire.rs"]\n'
        'mod wire;', lib_sub)

  def test_license_header_and_regen_paragraph_in_all_rust_files(self):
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
    expected_regen_one = (
        '//!\n'
        '//! To change this file, change the IDL file and run\n'
        '//! cobalt/wasm/tools/regen.py.\n')
    expected_regen_all = (
        '//!\n'
        '//! To change this file, change the IDL files and run\n'
        '//! cobalt/wasm/tools/regen.py.\n')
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
        # `bare` has only a variable-array typedef, so all three generated
        # files (`bare.rs`, `bare_raw.rs`, `bare_glue.rs`) have empty bodies.
        'bare.widl': ('#include "runtime.widl"\n'
                      'interface bare {\n'
                      'typedef ARRAY(uint8_t) Blob;\n'
                      '}\n'),
    }
    mod, rep = testing_util.analyze_files(files)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod, ('callbacks', 'wire'), '..').files()

    self.assertEqual(
        sorted(rs.keys()), [
            'bare.rs',
            'bare_glue.rs',
            'bare_raw.rs',
            'demo.rs',
            'demo_glue.rs',
            'demo_raw.rs',
            'lib.rs',
            'runtime.rs',
            'runtime_glue.rs',
            'runtime_raw.rs',
        ])
    for name, text in rs.items():
      with self.subTest(file=name):
        self.assertTrue(text.startswith(expected_license), name)
        after_license = text[len(expected_license):]
        self.assertNotIn('\r', text)
        self.assertTrue(text.endswith('\n'))
        self.assertFalse(text.endswith('\n\n'))
        for line in text.splitlines():
          self.assertFalse(line.endswith(' '), f'{name}: {line!r}')
        if name == 'lib.rs':
          self.assertTrue(
              after_license.startswith(
                  '//! Generated, once for all IDL files.'), name)
          self.assertIn(expected_regen_all + '#![no_std]\n', after_license)
        else:
          src_name = name.split('.')[0].split('_')[0] + '.widl'
          self.assertTrue(
              after_license.startswith(f'//! Generated from {src_name}. '),
              name)
          first_block = after_license.split('\n\n', 1)[0].rstrip('\n') + '\n'
          self.assertTrue(first_block.endswith(expected_regen_one), first_block)
          self.assertNotIn('IDL files', first_block)

    # Interface doc appears after the `//!` regen paragraph in `demo.rs`.
    self.assertIn(expected_regen_one + '\n// Demo interface doc.\n',
                  rs['demo.rs'])

    # Empty-body files contain only the license + blank line + `//!` comment.
    for empty_name in ('bare.rs', 'bare_raw.rs', 'bare_glue.rs'):
      text = rs[empty_name]
      self.assertTrue(text.endswith(expected_regen_one), empty_name)
      self.assertEqual(_use_lines(text), [])
      self.assertNotIn('pub ', text)

  def test_use_lines_sorting_grouping_and_no_unused_uses_g8_1(self):
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'enum Tag { ONE = 1 };\n'
             'struct Meta { uint32_t id; };\n'
             '}\n')
    demo = ('#include "other.widl"\n'
            'interface demo {\n'
            'struct Item { other::Meta m; other::Tag t; };\n'
            'MODULE_EXPORT void on_item(other::Meta m, other::Tag t);\n'
            '}\n')
    mod, rep = testing_util.analyze_idl(demo, extra_files={'other.widl': other})
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod).files()

    # In `demo.rs`, multiple symbols from `crate::other` are merged & sorted.
    self.assertEqual(
        _use_lines(rs['demo.rs']),
        ['use crate::other::{CobaltOtherMeta, CobaltOtherTag};'])

    # In `demo_raw.rs`, `core::mem::offset_of` comes in its own group before
    # `crate::...` lines, separated by a blank line.
    raw_text = rs['demo_raw.rs']
    self.assertIn(
        'use core::mem::offset_of;\n\n'
        'use crate::demo::CobaltDemoItem;\n'
        'use crate::demo_glue;\n', raw_text)
    # A struct of numbers uses nothing of `wire.rs`.
    self.assertNotIn('crate::wire', raw_text)

    # In `demo_glue.rs`, the declaration of the app's function and the header
    # of the payload use both names, so both are in the `use` line. The macro
    # is expanded in the app's crate, so it writes `$crate::other::...`.
    glue = rs['demo_glue.rs']
    self.assertEqual(
        _use_lines(glue), [
            'use crate::other::{CobaltOtherMeta, CobaltOtherTag};',
            'use crate::payload::Payload;'
        ])
    self.assertIn(
        'safe fn __cobalt_demo_on_item(m: &CobaltOtherMeta, '
        't: CobaltOtherTag);', glue)
    self.assertIn('m: CobaltOtherMeta,', glue)
    self.assertIn('$crate::other::CobaltOtherMeta', glue)

  def test_ordering_in_api_raw_and_glue_files_g8_3_to_g8_5(self):
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'const uint32_t C1 = 1;\n'
           'const uint32_t C2 = 2;\n'
           'enum Mode { A = 0 };\n'
           'struct PlainStruct { uint32_t x; };\n'
           'struct IndStruct { string label; };\n'
           'typedef void Cb(uint32_t x);\n'
           'MODULE_EXPORT void exp_fn(IndStruct s);\n'
           'MODULE_IMPORT Mode imp_fn(PlainStruct s, Cb c);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod).files()

    api = rs['demo.rs']
    self.assertIn(
        'pub const COBALT_DEMO_C1: u32 = 1;\n'
        'pub const COBALT_DEMO_C2: u32 = 2;', api)
    self.assertTrue(
        api.index('pub const COBALT_DEMO_C1') < api.index(
            'pub struct CobaltDemoMode(pub(crate) u32);') < api.index(
                'pub fn cobalt_demo_imp_fn(') < api.index(
                    'pub trait CobaltDemoExports {') < api.index(
                        'pub use crate::cobalt_demo_exports;'))

    raw = rs['demo_raw.rs']
    self.assertTrue(
        raw.index('size_of::<CobaltDemoPlainStruct>()') < raw.index(
            '#[link(wasm_import_module = "cobalt_demo")]') < raw.index(
                'pub extern "C" fn cobalt_demo_exp_fn('))

    glue = rs['demo_glue.rs']
    self.assertTrue(
        glue.index('fn new_cobalt_demo_cb(') < glue.index(
            'pub(crate) fn cobalt_demo_imp_fn(') < glue.index(
                'unsafe extern "Rust" {') < glue.index(
                    'pub(crate) fn cobalt_demo_exp_fn(') < glue.index(
                        'macro_rules! cobalt_demo_exports {'))


class RustGlueOfBasicInterfaceTest(unittest.TestCase):
  """The glue of `testing_util.BASIC_IDL`, function by function."""

  @classmethod
  def setUpClass(cls):
    mod, rep = testing_util.analyze_idl(testing_util.BASIC_IDL)
    assert mod is not None, [d.format() for d in rep.diagnostics]
    cls.files = emit_rust.RustEmitter(mod).files()
    cls.glue = cls.files['demo_glue.rs']

  def test_import_passes_each_argument_as_wasm_values(self):
    self.assertIn(
        'pub(crate) fn cobalt_demo_load(url: &str, data: &[u8], '
        'out: &mut CobaltDemoInfo, buffer: &mut [u32], s: CobaltDemoState, '
        'cb: &CobaltDemoReadyCallback) -> bool {\n'
        '// SAFETY: the addresses are valid for the call '
        '(R12.4, R12.5, R12.6, R12.7).\n'
        'let result_ = unsafe { demo_raw::cobalt_demo_load('
        # A string and an array: the address, and then the count.
        'url.as_ptr() as u32, url.len() as u32, '
        'data.as_ptr() as u32, data.len() as u32, '
        # `T*` and `ARRAY(T)*`: the guest's own data, to be changed.
        'out as *mut CobaltDemoInfo as u32, '
        'buffer.as_mut_ptr() as u32, buffer.len() as u32, '
        # An enum as its value, and a callback as its id.
        's.0, cb.id) };\n'
        'result_ != 0\n'
        '}\n',
        self.glue)

  def test_imports_with_an_enum_result_and_with_none(self):
    self.assertIn(
        'pub(crate) fn cobalt_demo_get_state() -> CobaltDemoState {\n'
        'let result_ = unsafe { demo_raw::cobalt_demo_get_state() };\n'
        'CobaltDemoState(result_)\n'
        '}\n', self.glue)
    self.assertIn(
        'pub(crate) fn cobalt_demo_stop() {\n'
        'unsafe { demo_raw::cobalt_demo_stop() }\n'
        '}\n', self.glue)

  def test_import_functions_are_inline_r17_35(self):
    # In the API and in the glue: an app crate that is built without
    # link-time optimization then calls the Wasm import itself.
    api = self.files['demo.rs']
    self.assertIn('#[inline]\npub fn cobalt_demo_stop() {\n', api)
    self.assertIn('#[inline]\npub(crate) fn cobalt_demo_stop() {\n', self.glue)
    # The three imports, and `raw()` of the one enum (R17.11): nothing else.
    self.assertEqual(api.count('#[inline]\npub fn cobalt_demo_'), 3)
    self.assertEqual(api.count('#[inline]\npub const fn raw('), 1)
    self.assertEqual(api.count('#[inline'), 4)
    self.assertEqual(
        self.glue.count('#[inline]\npub(crate) fn cobalt_demo_'), 3)
    self.assertEqual(self.glue.count('#[inline'), 3)
    self.assertNotIn('#[inline', self.files['demo_raw.rs'])

  def test_export_takes_the_payload_and_passes_the_enum(self):
    self.assertIn(
        'pub(crate) fn cobalt_demo_on_event(payload_size: u32) -> u32 {\n'
        '#[repr(C)]\n'
        "struct Header_<'a> {\n"
        # A string and an array of the header are the pairs that the host
        # wrote, as wire types (R17.9).
        "name: Str<'a>,\n"
        # An enum of the header has the layout of a `u32` (R17.8).
        's: CobaltDemoState,\n'
        "infos: Slice<'a, CobaltDemoInfo>,\n"
        '}\n',
        self.glue)
    # The host wrote the header with the addresses of the string and of the
    # array (R13.11): the glue takes the payload, reads the header as it is,
    # and gives the app the string and the array as references.
    self.assertIn(
        'const _: () = assert!(size_of::<Header_<\'_>>() == 20 && '
        'align_of::<Header_<\'_>>() == 4);\n'
        '// SAFETY: no other payload is alive. A call from the host takes '
        'its\n'
        '// payload once, and such calls do not nest (R7.15).\n'
        'let payload_ = unsafe { Payload::take(payload_size) };\n'
        '// SAFETY: `Header_` is the header of this export (R13.11).\n'
        "let header_ = unsafe { payload_.header::<Header_<'_>>() };\n"
        'let result_ = __cobalt_demo_on_event(header_.name.as_str(), '
        'header_.s, header_.infos.as_slice());\n'
        'result_.0\n'
        '}\n', self.glue)
    self.assertIn(
        'pub(crate) fn cobalt_demo_on_tick(n: u32) -> u32 {\n'
        'let result_ = __cobalt_demo_on_tick(n);\n'
        'result_ as u32\n'
        '}\n', self.glue)

  def test_macro_of_the_exports(self):
    self.assertIn(
        'unsafe extern "Rust" {\n'
        'safe fn __cobalt_demo_on_event(name: &str, s: CobaltDemoState, '
        'infos: &[CobaltDemoInfo]) -> CobaltDemoState;\n'
        'safe fn __cobalt_demo_on_tick(n: u32) -> bool;\n'
        '}\n', self.glue)
    self.assertIn(
        '#[macro_export]\n'
        'macro_rules! cobalt_demo_exports {\n'
        '($app:ty) => {\n'
        'const _: () = {\n'
        '#[unsafe(no_mangle)]\n'
        'fn __cobalt_demo_on_event(name_: &str, '
        's_: $crate::demo::CobaltDemoState, '
        'infos_: &[$crate::demo::CobaltDemoInfo]) -> '
        '$crate::demo::CobaltDemoState {\n'
        '<$app as $crate::demo::CobaltDemoExports>::cobalt_demo_on_event('
        'name_, s_, infos_)\n'
        '}\n'
        '\n'
        '#[unsafe(no_mangle)]\n'
        'fn __cobalt_demo_on_tick(n_: u32) -> bool {\n'
        '<$app as $crate::demo::CobaltDemoExports>::cobalt_demo_on_tick(n_)\n'
        '}\n'
        '};\n'
        '};\n'
        '}\n', self.glue)

  def test_float_constant_with_a_whole_value(self):
    self.assertIn('pub const COBALT_DEMO_WHOLE: f32 = 4.0;',
                  self.files['demo.rs'])


class RustPayloadTest(unittest.TestCase):
  """The glue of a payload (R17.33, R17.36): the host wrote the address of
    each string and array, so the glue takes the payload and reads its header
    as it is. Nothing is resolved."""

  @classmethod
  def setUpClass(cls):
    model, _ = testing_util.analyze_zoo()
    cls.files = emit_rust.RustEmitter(model,
                                      ('callbacks', 'payload', 'wire')).files()

  def test_every_payload_is_taken_and_read_in_the_same_way(self):
    take = 'let payload_ = unsafe { Payload::take(payload_size) };\n'
    takes = 0
    for name, text in self.files.items():
      takes += text.count(take)
      self.assertEqual(text.count('Payload::take('), text.count(take), name)
      self.assertEqual(
          text.count('Payload::take('),
          text.count('let header_ = unsafe { payload_.header::<Header_'), name)
    # Four exports and three callback types of `zoo` have a payload.
    self.assertEqual(takes, 7)

  def test_header_with_arrays_in_arrays_and_structs(self):
    # Arrays three deep, and indirect structs, in the header: the same two
    # lines as for a header of numbers.
    self.assertIn(
        "const _: () = assert!(size_of::<Header_<'_>>() == 184 && "
        "align_of::<Header_<'_>>() == 8);\n"
        '// SAFETY: no other payload is alive. A call from the host takes '
        'its\n'
        '// payload once, and such calls do not nest (R7.15).\n'
        'let payload_ = unsafe { Payload::take(payload_size) };\n'
        '// SAFETY: `Header_` is the header of this export (R13.11).\n'
        "let header_ = unsafe { payload_.header::<Header_<'_>>() };\n"
        'let result_ = __cobalt_zoo_on_herd(&header_.herd, '
        'header_.herds.as_slice(), &header_.outline);\n',
        self.files['zoo_glue.rs'])
    self.assertIn(
        'let payload_ = unsafe { Payload::take(payload_size) };\n'
        '// SAFETY: `Header_` is the header of this export (R13.11).\n'
        'let header_ = unsafe { payload_.header::<Header_>() };\n'
        '__cobalt_zoo_on_matrix(', self.files['zoo_glue.rs'])

  def test_nothing_is_resolved(self):
    for name, text in self.files.items():
      for gone in ('resolve', 'Resolve', 'plain!', 'header_ptr',
                   'let mut payload_'):
        self.assertNotIn(gone, text, name)
    # A glue file has nothing for a struct or an enum.
    self.assertNotIn('// ---- Indirect structs', self.files['zoo_glue.rs'])
    self.assertNotIn('// ---- Plain types', self.files['zoo_glue.rs'])
    self.assertNotIn('impl CobaltZooHerd', self.files['zoo_glue.rs'])


class RustWireTypesTest(unittest.TestCase):
  """R17.9, R17.12, R17.31, R17.36: a string and an array are `Str` and
      `Slice` of `wire.rs` in a field, in an element and in a header, and
      references as a parameter."""

  @classmethod
  def setUpClass(cls):
    model, _ = testing_util.analyze_zoo()
    cls.files = emit_rust.RustEmitter(model,
                                      ('callbacks', 'payload', 'wire')).files()

  def test_fields_and_elements_are_wire_types(self):
    api = self.files['zoo.rs']
    self.assertIn('use crate::wire::{Slice, Str};', _use_lines(api))
    self.assertIn(
        "pub members: Slice<'a, Str<'a>>,\n"
        "pub groups: Slice<'a, Slice<'a, Str<'a>>>,\n", api)
    self.assertIn(
        "pub name: Str<'a>,\n"
        "pub points: Slice<'a, CobaltShapesPoint>,\n"
        "pub chunks: Slice<'a, Slice<'a, u8>>,\n", self.files['shapes.rs'])

  def test_a_parameter_is_a_reference_and_its_elements_are_wire_types(self):
    api = self.files['zoo.rs']
    # Of an import, of an export and of a callback type.
    self.assertIn(
        "pub fn cobalt_zoo_set_names(names: &[Str<'_>], "
        "groups: &[Slice<'_, Str<'_>>], "
        "cube: &[Slice<'_, Slice<'_, Str<'_>>>]) {\n", api)
    self.assertIn(
        "fn cobalt_zoo_on_names(names: &[Str<'_>], "
        "groups: &[Slice<'_, Str<'_>>], "
        "cube: &[Slice<'_, Slice<'_, Str<'_>>>], bias: i32) -> i64;\n", api)
    self.assertIn(
        "pub fn new(f: impl FnMut(&[Str<'_>], CobaltZooMood, "
        "&CobaltZooCage) -> bool + 'static) -> CobaltZooNamesCallback {\n", api)

  def test_header_has_wire_types_and_the_glue_gives_references(self):
    glue = self.files['zoo_glue.rs']
    self.assertIn(
        "struct Header_<'a> {\n"
        "names: Slice<'a, Str<'a>>,\n"
        "groups: Slice<'a, Slice<'a, Str<'a>>>,\n"
        "cube: Slice<'a, Slice<'a, Slice<'a, Str<'a>>>>,\n"
        'bias: i32,\n'
        '}\n', glue)
    self.assertIn(
        'let result_ = __cobalt_zoo_on_names(header_.names.as_slice(), '
        'header_.groups.as_slice(), header_.cube.as_slice(), '
        'header_.bias);\n', glue)

  def test_macro_of_the_exports_names_the_wire_types_from_the_crate(self):
    self.assertIn(
        "fn __cobalt_zoo_on_names(names_: &[$crate::Str<'_>], "
        "groups_: &[$crate::Slice<'_, $crate::Str<'_>>], "
        "cube_: &[$crate::Slice<'_, $crate::Slice<'_, $crate::Str<'_>>>], "
        'bias_: i32) -> i64 {\n', self.files['zoo_glue.rs'])

  def test_lib_gives_the_wire_types_to_app_code(self):
    self.assertIn(
        'mod wire;\n'
        '\n'
        '// A string and an array as they are on the wire: the types of a '
        'field and of\n'
        '// an element (R17.9), which app code uses.\n'
        'pub use wire::{Slice, Str};\n', self.files['lib.rs'])
    # A crate with no support code has no `wire` to name.
    model, _ = testing_util.analyze_zoo()
    self.assertNotIn('pub use wire',
                     emit_rust.RustEmitter(model).files()['lib.rs'])

  def test_no_file_checks_the_layout_of_a_reference(self):
    for name, text in self.files.items():
      self.assertNotIn('assert_slice_layout', text, name)
      self.assertNotIn('assert_str_layout', text, name)


class RustCallbacksEnumsAndRuntimeTest(unittest.TestCase):
  """R17.38, R17.41, R17.8, G7.5: `f_`, enums, `runtime` types."""

  def test_closure_f_underscore_and_result_conversion_r17_38(self):
    rt = testing_util.runtime_text(
        'MODULE_EXPORT uint32_t run_iii(uint32_t id, uint32_t a0, '
        'uint32_t a1);\n'
        'MODULE_EXPORT uint32_t run_ii(uint32_t id, uint32_t a0);\n')
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'enum Mood { CALM = 0, WILD = 1 };\n'
           'typedef Mood MoodCb(Mood previous, bool f);\n'
           'typedef uint32_t U32Cb(uint32_t f);\n'
           'MODULE_IMPORT void listen(MoodCb a, U32Cb b);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl, runtime_idl=rt)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod).files()

    # `<interface>.rs` uses `f` on `pub fn new(f: ...)`:
    self.assertIn(
        'pub fn new(f: impl FnMut(CobaltDemoMood, bool) -> '
        "CobaltDemoMood + 'static) -> CobaltDemoMoodCb {\n"
        'demo_glue::new_cobalt_demo_mood_cb(f)', rs['demo.rs'])

    # `<interface>_glue.rs` uses `mut f_`, avoiding collision with param `f`,
    # and converts enum result via `let result_ = f_(...); result_.0`:
    glue = rs['demo_glue.rs']
    self.assertIn(
        'pub(crate) fn new_cobalt_demo_mood_cb(mut f_: '
        'impl FnMut(CobaltDemoMood, bool) -> CobaltDemoMood + \'static) '
        '-> CobaltDemoMoodCb {\n'
        'let run_ = move |(previous, f,): (u32, u32,)| -> u32 {\n'
        'let result_ = f_(CobaltDemoMood(previous), f != 0);\n'
        'result_.0\n'
        '};', glue)
    # `u32` result needs no `let result_` conversion:
    self.assertIn('let run_ = move |(f,): (u32,)| -> u32 {\n'
                  'f_(f)\n'
                  '};', glue)

  def test_enums_pass_through_without_checks_r17_8(self):
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'enum FieldEnum { A = 0 };\n'
             'enum CrossCbEnum { B = 0 };\n'
             'struct BoxStruct { FieldEnum e; };\n'
             '}\n')
    demo = ('#include "other.widl"\n'
            'interface demo {\n'
            'enum ImpParamEnum { C = 0 };\n'
            'enum ImpResEnum { D = 0 };\n'
            'enum ExpParamEnum { E = 0, SELF = 1 };\n'
            'typedef void Cb(other::CrossCbEnum x);\n'
            'MODULE_IMPORT ImpResEnum imp('
            'ImpParamEnum p, other::BoxStruct b, Cb c);\n'
            'MODULE_EXPORT void exp(ExpParamEnum e);\n'
            '}\n')
    mod, rep = testing_util.analyze_idl(demo, extra_files={'other.widl': other})
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod).files()

    # An enum is a `u32` with a constant for each enumerator, named as in the
    # IDL file: `SELF` is a valid name. The field is not public: app code reads
    # the number with `raw()`, and can't make a value of a number (R17.11).
    self.assertIn(
        '#[repr(transparent)]\n'
        '#[derive(Clone, Copy, PartialEq, Eq, Debug)]\n'
        'pub struct CobaltDemoExpParamEnum(pub(crate) u32);\n'
        '\n'
        'impl CobaltDemoExpParamEnum {\n'
        'pub const E: Self = Self(0);\n'
        'pub const SELF: Self = Self(1);\n'
        '\n'
        '// The number of the value, as it is on the wire.\n'
        '#[inline]\n'
        'pub const fn raw(self) -> u32 {\n'
        'self.0\n'
        '}\n'
        '}\n', rs['demo.rs'])
    for text in rs.values():
      self.assertNotIn('(pub u32)', text)
    self.assertIn('pub e: CobaltOtherFieldEnum,\n', rs['other.rs'])
    # The glue passes the number through in both directions, and checks
    # nothing.
    demo_glue = rs['demo_glue.rs']
    self.assertIn('f_(CobaltOtherCrossCbEnum(x))\n', demo_glue)
    self.assertIn(
        'demo_raw::cobalt_demo_imp(p.0, '
        'b as *const CobaltOtherBoxStruct as u32, c.id) };\n'
        'CobaltDemoImpResEnum(result_)\n', demo_glue)
    self.assertIn('__cobalt_demo_exp(CobaltDemoExpParamEnum(e))\n', demo_glue)
    for text in rs.values():
      self.assertNotIn('from_raw', text)
      self.assertNotIn('panic', text)

  def test_types_and_callbacks_declared_in_runtime_r17_41(self):
    rt = ('interface runtime {\n'
          'const uint32_t ABI_VERSION_MAJOR = 1;\n'
          'const uint32_t ABI_VERSION_MINOR = 0;\n'
          'const uint32_t MAX_CALLBACK_PARAMS = 5;\n'
          'enum Status { OK = 0, FAIL = 1 };\n'
          'struct Packet { string tag; };\n'
          'typedef void TickCb(uint32_t step);\n'
          'typedef bool MsgCb(Packet p, Status s);\n'
          'MODULE_IMPORT bool take(uint32_t dst, uint32_t size,\n'
          '                        uint32_t capacity);\n'
          'MODULE_EXPORT void run_vi(uint32_t id, uint32_t a0);\n'
          'MODULE_EXPORT uint32_t run_ii(uint32_t id, uint32_t a0);\n'
          '}\n')
    demo = ('#include "runtime.widl"\n'
            'interface demo {\n'
            'MODULE_IMPORT void watch(TickCb on_tick, MsgCb on_msg);\n'
            '}\n')
    mod, rep = testing_util.analyze_idl(demo, runtime_idl=rt)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod, ('callbacks', 'payload', 'wire')).files()

    rt_rs = rs['runtime.rs']
    rt_glue = rs['runtime_glue.rs']
    self.assertIn('runtime_glue::new_cobalt_runtime_tick_cb(f)', rt_rs)
    self.assertIn('runtime_glue::new_cobalt_runtime_msg_cb(f)', rt_rs)
    self.assertNotIn('use crate::runtime_glue;', rt_glue)
    self.assertNotIn('runtime_glue::CALLBACKS_', rt_glue)
    self.assertIn('pub struct CobaltRuntimeStatus(pub(crate) u32);', rt_rs)
    self.assertNotIn('from_raw', rt_glue)
    # An indirect struct has nothing in the glue: in a payload it is the
    # struct of the API, as the host wrote it (R17.40).
    self.assertNotIn('impl CobaltRuntimePacket', rt_glue)
    self.assertIn('CobaltRuntimeTickCb { id: CALLBACKS_VI.register(run_) }',
                  rt_glue)
    self.assertIn('CALLBACKS_VI.unregister(self.id);', rt_glue)
    self.assertIn('CobaltRuntimeMsgCb { id: CALLBACKS_II.register(run_) }',
                  rt_glue)
    # Each registry has a tag of its own: 1, 2 and so on, in the order of the
    # run functions (R17.41).
    self.assertIn(
        'pub(crate) static CALLBACKS_VI: Registry<(u32,), ()> = '
        'unsafe { Registry::new(1) };', rt_glue)
    self.assertIn(
        'pub(crate) static CALLBACKS_II: Registry<(u32,), u32> = '
        'unsafe { Registry::new(2) };', rt_glue)

  def test_constants_comments_no_alignas_and_testdata(self):
    idl = ('// Interface doc.\n'
           'interface demo {\n'
           '// Constant doc.\n'
           'const int64_t MIN_I64 = -(1 << 63); // min val\n'
           'const uint64_t MAX_U64 = (1 << 63) | ((1 << 63) - 1);\n'
           'const string GREET = "hi";\n'
           'const float MAX_FLOAT = '
           '340282346638528859811704183484516925440.0;\n'
           'const float SUBNORMAL_MIN = '
           '0.000000000000000000000000000000000000000000001401298464324817;\n'
           'struct WidePlain { bool flag; int64_t val; };\n'
           'struct WideInd { string name; double score; };\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod).files()
    for fname, text in rs.items():
      self.assertNotIn('alignas', text, fname)
      self.assertNotIn('align(', text, fname)

    demo_rs = rs['demo.rs']
    self.assertIn('// Interface doc.', demo_rs)
    self.assertIn('// Constant doc.', demo_rs)
    self.assertIn(
        'pub const COBALT_DEMO_MIN_I64: i64 = -9223372036854775808; // min val',
        demo_rs)
    self.assertIn('pub const COBALT_DEMO_MAX_U64: u64 = 18446744073709551615;',
                  demo_rs)
    self.assertIn('pub const COBALT_DEMO_GREET: &str = "hi";', demo_rs)
    self.assertIn(
        '#[repr(C)]\n#[derive(Clone, Copy, Debug)]\n'
        'pub struct CobaltDemoWidePlain {', demo_rs)
    self.assertIn(
        '#[repr(C)]\n#[derive(Clone, Copy, Debug)]\n'
        "pub struct CobaltDemoWideInd<'a> {", demo_rs)
    self.assertIn(
        'assert!(size_of::<CobaltDemoWidePlain>() == 16 && '
        'align_of::<CobaltDemoWidePlain>() == 8);', rs['demo_raw.rs'])

    for decl in mod.interface('demo').of_kind('constant'):
      if decl.type_name != 'float':
        continue
      rs_m = re.search(rf'pub const COBALT_DEMO_{decl.name}: f32 = ([^;]+);',
                       demo_rs)
      self.assertIsNotNone(rs_m, demo_rs)
      rs_lit = rs_m.group(1)
      self.assertFalse(rs_lit.endswith('f'), rs_lit)
      rs_f32 = struct.unpack('<f', struct.pack('<f', float(rs_lit)))[0]
      self.assertEqual(rs_f32, decl.value)

    zoo_mod, _ = testing_util.analyze_zoo()
    zoo_rs = emit_rust.RustEmitter(zoo_mod,
                                   ('callbacks', 'payload', 'wire')).files()
    self.assertEqual(len(zoo_rs), 10)  # lib.rs + 3 * (runtime, shapes, zoo)
    self.assertNotIn('resolve', zoo_rs['zoo_glue.rs'])

    wide_mod, _ = testing_util.analyze_wide()
    wide_rs = emit_rust.RustEmitter(wide_mod,
                                    ('callbacks', 'payload', 'wire')).files()
    self.assertEqual(len(wide_rs), 7)  # lib.rs + 3 * (runtime, wide)
    self.assertIn("struct Header_<'a> {", wide_rs['wide_glue.rs'])
    self.assertIn('struct Header_ {', wide_rs['wide_glue.rs'])

  def test_const_of_typedef_emits_builtin_type_and_no_extra_use(self):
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
    demo_rs = emit_rust.RustEmitter(mod).files()['demo.rs']

    # Constants use their underlying built-in Rust type, never the typedef
    # alias.
    self.assertIn('pub const COBALT_DEMO_CROSS: u32 = 7;', demo_rs)
    self.assertIn('pub const COBALT_DEMO_CROSS_CHAIN: u32 = 8;', demo_rs)
    self.assertIn('pub const COBALT_DEMO_LOCAL_CHAIN: u32 = 9;', demo_rs)
    self.assertIn('pub const COBALT_DEMO_NEG: i64 = -1;', demo_rs)
    self.assertIn('pub const COBALT_DEMO_SEC: f64 = 2.0;', demo_rs)
    self.assertIn('pub const COBALT_DEMO_RAT: f32 = 0.5;', demo_rs)
    self.assertNotIn('CobaltOther', demo_rs)
    self.assertEqual(_use_lines(demo_rs), [])

  def test_multiword_camel_enum_and_callback_names_and_echo(self):
    idl = ('#include "runtime.widl"\n'
           'interface player {\n'
           'enum VideoCodec { H264 = 0, VP9 = 1 };\n'
           'typedef void ErrorCallback(uint32_t code);\n'
           'MODULE_IMPORT VideoCodec set_codec(VideoCodec codec,\n'
           '                                   ErrorCallback on_error);\n'
           '}\n')
    mod, rep = testing_util.analyze_files({
        'runtime.widl': testing_util.runtime_text(),
        'player.widl': idl,
    })
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    rs = emit_rust.RustEmitter(mod).files()
    player_rs = rs['player.rs']
    player_glue = rs['player_glue.rs']

    self.assertIn(
        'pub struct CobaltPlayerVideoCodec(pub(crate) u32);\n'
        '\n'
        'impl CobaltPlayerVideoCodec {\n'
        'pub const H264: Self = Self(0);\n'
        'pub const VP9: Self = Self(1);\n'
        '\n'
        '// The number of the value, as it is on the wire.\n'
        '#[inline]\n'
        'pub const fn raw(self) -> u32 {\n'
        'self.0\n'
        '}\n'
        '}', player_rs)
    self.assertIn(
        '// typedef void ErrorCallback(uint32_t code);\n'
        'pub struct CobaltPlayerErrorCallback {', player_rs)
    self.assertIn('player_glue::new_cobalt_player_error_callback(f)', player_rs)
    self.assertIn(
        '// MODULE_IMPORT VideoCodec set_codec(VideoCodec codec, '
        'ErrorCallback on_error);', player_rs)
    self.assertIn('pub(crate) fn new_cobalt_player_error_callback(',
                  player_glue)
    self.assertIn('CobaltPlayerVideoCodec(result_)', player_glue)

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
    rs = emit_rust.RustEmitter(mod).files()
    expected_echo = ('// MODULE_IMPORT Handle create_system(\n'
                     '//     string key_system, '
                     'SessionUpdateRequestCallback update_request_callback,\n'
                     '//     SessionUpdatedCallback session_updated_callback,\n'
                     '//     SessionKeyStatusesChangedCallback '
                     'key_statuses_changed_callback,\n'
                     '//     ServerCertificateUpdatedCallback '
                     'server_certificate_updated_callback,\n'
                     '//     SessionClosedCallback session_closed_callback);\n')
    self.assertIn(expected_echo, rs['drm.rs'])
    for name in ('drm.rs', 'drm_glue.rs'):
      for line in rs[name].splitlines():
        if line.lstrip().startswith('//'):
          self.assertLessEqual(len(line), 80, f'{name}: {line}')


class RustOptionalTest(unittest.TestCase):
  """R17.9, R17.12, R17.21, R17.27, R17.35: an `OPTIONAL(T)` is an
      `Option<&T>`, as a field and as a parameter."""

  @classmethod
  def setUpClass(cls):
    mod, rep = testing_util.analyze_idl(testing_util.OPTIONAL_IDL)
    assert mod is not None, [d.format() for d in rep.diagnostics]
    files = emit_rust.RustEmitter(mod).files()
    cls.api = files['demo.rs']
    cls.raw = files['demo_raw.rs']
    cls.glue = files['demo_glue.rs']

  def test_optional_fields_are_options_of_references(self):
    self.assertIn(
        "pub struct CobaltDemoTrack<'a> {\n"
        "pub label: Str<'a>,\n"
        "pub key: Option<&'a CobaltDemoKeyInfo<'a>>,\n"
        "pub config: Option<&'a CobaltDemoConfig>,\n"
        "pub matrix: Option<&'a CobaltDemoMatrix>,\n"
        '}\n', self.api)

  def test_optional_parameters_of_the_api(self):
    # An Option is passed as it is: no `&` in front of it.
    self.assertIn(
        "pub fn cobalt_demo_set_track(track: Option<&CobaltDemoTrack<'_>>, "
        'config: Option<&CobaltDemoConfig>, '
        'pair: Option<&[CobaltDemoStatus; 2]>, '
        'callback: &CobaltDemoTrackCallback) -> bool {\n', self.api)
    self.assertIn(
        "fn cobalt_demo_on_track(track: Option<&CobaltDemoTrack<'_>>, "
        'matrix: Option<&CobaltDemoMatrix>);\n', self.api)
    self.assertIn(
        "pub fn new(f: impl FnMut(u32, &CobaltDemoTrack<'_>, "
        "Option<&CobaltDemoConfig>, Option<&CobaltDemoTrack<'_>>) + 'static) "
        '-> CobaltDemoTrackCallback {\n', self.api)

  def test_layout_checks_of_the_types_that_an_optional_names_r17_27(self):
    self.assertIn('use crate::wire::assert_option_layout;\n', self.raw)
    # Each type once, in the order of its first use: after the structs,
    # and before the imports.
    self.assertIn(
        '\n'
        '// The types that an OPTIONAL of this interface names: a reference '
        'to one, or\n'
        '// none, is passed as one address (`wire.rs`).\n'
        "const _: () = assert_option_layout::<CobaltDemoKeyInfo<'_>>();\n"
        'const _: () = assert_option_layout::<CobaltDemoConfig>();\n'
        'const _: () = assert_option_layout::<CobaltDemoMatrix>();\n'
        "const _: () = assert_option_layout::<CobaltDemoTrack<'_>>();\n"
        'const _: () = assert_option_layout::<[CobaltDemoStatus; 2]>();\n'
        '\n'
        '// Imports: the Wasm imports of the guest module.\n', self.raw)
    self.assertIn(
        'assert!(size_of::<CobaltDemoTrack>() == 20 && '
        'align_of::<CobaltDemoTrack>() == 4);\n'
        'assert!(offset_of!(CobaltDemoTrack, label) == 0);\n'
        'assert!(offset_of!(CobaltDemoTrack, key) == 8);\n'
        'assert!(offset_of!(CobaltDemoTrack, config) == 12);\n'
        'assert!(offset_of!(CobaltDemoTrack, matrix) == 16);\n', self.raw)
    # The raw import has one `u32` for each of them.
    self.assertIn(
        'pub(crate) fn cobalt_demo_set_track(track: u32, config: u32, '
        'pair: u32, callback: u32) -> u32;\n', self.raw)

  def test_no_layout_check_of_optional_without_an_optional(self):
    mod, rep = testing_util.analyze_idl(testing_util.BASIC_IDL)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    for text in emit_rust.RustEmitter(mod).files().values():
      self.assertNotIn('assert_option_layout', text)
      self.assertNotIn('Option<', text)

  def test_import_passes_the_address_of_the_value_or_0_r17_35(self):
    self.assertIn(
        '// SAFETY: the addresses are valid for the call (R12.4, R12.5).\n'
        'let result_ = unsafe { demo_raw::cobalt_demo_set_track('
        "track.map_or(0, |v_| v_ as *const CobaltDemoTrack<'_> as u32), "
        'config.map_or(0, |v_| v_ as *const CobaltDemoConfig as u32), '
        'pair.map_or(0, |v_| v_.as_ptr() as u32), '
        'callback.id) };\n'
        'result_ != 0\n', self.glue)

  def test_header_of_a_payload_has_the_option_as_the_host_wrote_it(self):
    # The header is the Rust struct: an Option is given as it is, and a
    # struct by reference.
    self.assertIn(
        "struct Header_<'a> {\n"
        'player: u32,\n'
        "track: CobaltDemoTrack<'a>,\n"
        "config: Option<&'a CobaltDemoConfig>,\n"
        "other: Option<&'a CobaltDemoTrack<'a>>,\n"
        '}\n'
        "const _: () = assert!(size_of::<Header_<'_>>() == 32 && "
        "align_of::<Header_<'_>>() == 4);\n", self.glue)
    self.assertIn(
        'f_(header_.player, &header_.track, header_.config, header_.other)\n',
        self.glue)
    # A header with only optional parameters has a lifetime too.
    self.assertIn(
        "struct Header_<'a> {\n"
        "track: Option<&'a CobaltDemoTrack<'a>>,\n"
        "matrix: Option<&'a CobaltDemoMatrix>,\n"
        '}\n'
        "const _: () = assert!(size_of::<Header_<'_>>() == 8 && "
        "align_of::<Header_<'_>>() == 4);\n", self.glue)
    self.assertIn('__cobalt_demo_on_track(header_.track, header_.matrix)\n',
                  self.glue)

  def test_macro_of_the_exports_names_the_types_from_the_crate(self):
    self.assertIn(
        'fn __cobalt_demo_on_track(track_: '
        "Option<&$crate::demo::CobaltDemoTrack<'_>>, "
        'matrix_: Option<&$crate::demo::CobaltDemoMatrix>) {\n', self.glue)


if __name__ == '__main__':
  unittest.main()
