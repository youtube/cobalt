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
"""Direct unit tests for `widl.analyzer` and `widl.model`."""

import os
import struct
import sys
import tempfile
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
from widl import analyzer
from widl import model as m
from widl.diagnostics import Reporter
# pylint: enable=wrong-import-position


class IncludeOrderAndFilesTest(unittest.TestCase):
  """G4.2 to G4.5: file loading, include postorder, symlinks."""

  def test_include_postorder_and_interface_order_g4_5(self):
    files = {
        'runtime.widl':
            testing_util.runtime_text(),
        'a.widl': ('#include "runtime.widl"\n'
                   'interface a1 { const uint32_t X = 1; }\n'
                   'interface a2 { const uint32_t Y = 2; }\n'),
        'b.widl': ('#include "runtime.widl"\n'
                   'interface b { const uint32_t X = 3; }\n'),
        'top.widl': ('#include "b.widl"\n'
                     '#include "a.widl"\n'
                     'interface top { const uint32_t Z = a1::X + b::X; }\n'),
    }
    # Even when `top.widl` is given first, its `#include` lines visit `b`
    # (which visits `runtime`) and then `a`, before `top` itself.
    mod, rep = testing_util.analyze_files(
        files, order=['top.widl', 'a.widl', 'b.widl', 'runtime.widl'])
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    self.assertEqual([os.path.basename(f.name) for f in mod.files],
                     ['runtime.widl', 'b.widl', 'a.widl', 'top.widl'])
    self.assertEqual([i.name for i in mod.interfaces],
                     ['runtime', 'b', 'a1', 'a2', 'top'])

  def test_duplicate_cli_paths_and_symlinks_r4_12(self):
    with tempfile.TemporaryDirectory() as tmp:
      real_rt = os.path.join(tmp, 'actual_runtime_target.widl')
      real_dm = os.path.join(tmp, 'actual_demo_target.widl')
      with open(real_rt, 'w', encoding='utf-8') as f:
        f.write(testing_util.runtime_text())
      with open(real_dm, 'w', encoding='utf-8') as f:
        f.write('#include "runtime.widl"\n'
                'interface demo { const uint32_t X = 1; }\n')
      link_rt = os.path.join(tmp, 'runtime.widl')
      link_dm = os.path.join(tmp, 'demo.widl')
      os.symlink(real_rt, link_rt)
      os.symlink(real_dm, link_dm)

      rep = Reporter()
      # Passing `link_dm` and `real_dm` together reads the real file once, and
      # R4.12 checks the given symlink basename (`demo.widl`), emitting no
      # warning.
      mod = analyzer.analyze([link_rt, link_dm, real_dm], tmp, rep)
      self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
      self.assertEqual(rep.diagnostics, [])
      self.assertEqual([i.name for i in mod.interfaces], ['runtime', 'demo'])

  def test_deep_include_chain_does_not_hit_recursion_error(self):
    files = {'runtime.widl': testing_util.runtime_text()}
    n = 1050
    order = ['runtime.widl']
    for i in range(n):
      fn = f'f{i}.widl'
      inc = f'#include "f{i + 1}.widl"\n' if i + 1 < n else ''
      files[fn] = f'{inc}interface f{i} {{}}\n'
      order.append(fn)
    mod, rep = testing_util.analyze_files(files, order=order)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    self.assertEqual(len(mod.interfaces), n + 1)


class ConstantExpressionTests(unittest.TestCase):
  """R6.12 to R6.19: precedence, exact integers, shifts, float rounding."""

  def test_operator_precedence_and_associativity(self):
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'const int32_t UNARY_MUL = -2 * 3;\n'
           'const int32_t MUL_RHS_UNARY = 2 * -3;\n'
           'const int32_t ADD_MUL = 2 + 3 * 4;\n'
           'const int32_t SUB_LEFT_ASSOC = 10 - 3 - 2;\n'
           'const int32_t SUB_ADD_LEFT = 10 - 3 + 2;\n'
           'const int32_t SHIFT_ADD = 1 << 2 + 1;\n'
           'const int32_t SHIFT_LEFT_ASSOC = 1 << 2 << 3;\n'
           'const int32_t OR_SHIFT = 1 | 1 << 3;\n'
           'const int32_t OR_LEFT_ASSOC = 1 | 2 | 4;\n'
           'const int32_t PARENS = (2 + 3) * -(1 + 3);\n'
           'const double FLOAT_PREC = 1.5 + 2.0 * 3.0 - 0.5;\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    vals = {d.name: d.value for d in mod.interface('demo').of_kind('constant')}
    self.assertEqual(vals['UNARY_MUL'], -6)
    self.assertEqual(vals['MUL_RHS_UNARY'], -6)
    self.assertEqual(vals['ADD_MUL'], 14)
    self.assertEqual(vals['SUB_LEFT_ASSOC'], 5)
    self.assertEqual(vals['SUB_ADD_LEFT'], 9)
    self.assertEqual(vals['SHIFT_ADD'], 8)
    self.assertEqual(vals['SHIFT_LEFT_ASSOC'], 32)
    self.assertEqual(vals['OR_SHIFT'], 9)
    self.assertEqual(vals['OR_LEFT_ASSOC'], 7)
    self.assertEqual(vals['PARENS'], -20)
    self.assertEqual(vals['FLOAT_PREC'], 7.0)

  def test_exact_mathematical_integer_intermediate_values_and_shifts(self):
    idl = ('interface demo {\n'
           'const uint32_t SHIFT_ZERO = 7 << 0;\n'
           'const int64_t SHIFT_MAX_NEG = -1 << 63;\n'
           'const uint64_t SHIFT_63 = 1 << 63;\n'
           'const uint32_t EXACT_HUGE = '
           '(1 << 63) * 1000 - (1 << 63) * 1000 + 42;\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    vals = {d.name: d.value for d in mod.interface('demo').of_kind('constant')}
    self.assertEqual(vals['SHIFT_ZERO'], 7)
    self.assertEqual(vals['SHIFT_MAX_NEG'], -(2**63))
    self.assertEqual(vals['SHIFT_63'], 2**63)
    self.assertEqual(vals['EXACT_HUGE'], 42)

  def test_integer_range_boundaries(self):
    idl = ('interface demo {\n'
           'const int32_t I32_MIN = -(1 << 31);\n'
           'const int32_t I32_MAX = (1 << 31) - 1;\n'
           'const uint32_t U32_MIN = 0;\n'
           'const uint32_t U32_MAX = (1 << 32) - 1;\n'
           'const int64_t I64_MIN = -(1 << 63);\n'
           'const int64_t I64_MAX = (1 << 63) - 1;\n'
           'const uint64_t U64_MIN = 0;\n'
           'const uint64_t U64_MAX = (1 << 63) | ((1 << 63) - 1);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    vals = {d.name: d.value for d in mod.interface('demo').of_kind('constant')}
    self.assertEqual(vals['I32_MIN'], -(2**31))
    self.assertEqual(vals['I32_MAX'], 2**31 - 1)
    self.assertEqual(vals['U32_MIN'], 0)
    self.assertEqual(vals['U32_MAX'], 2**32 - 1)
    self.assertEqual(vals['I64_MIN'], -(2**63))
    self.assertEqual(vals['I64_MAX'], 2**63 - 1)
    self.assertEqual(vals['U64_MIN'], 0)
    self.assertEqual(vals['U64_MAX'], 2**64 - 1)

    out_of_range = [
        ('int32_t', '-(1 << 31) - 1'),
        ('int32_t', '1 << 31'),
        ('uint32_t', '-1'),
        ('uint32_t', '1 << 32'),
        ('int64_t', '-(1 << 63) - 1'),
        ('int64_t', '1 << 63'),
        ('uint64_t', '-1'),
        ('uint64_t', '(1 << 63) * 2'),
    ]
    for type_name, expr in out_of_range:
      with self.subTest(type_name=type_name, expr=expr):
        bad = f'interface demo {{ const {type_name} BAD = {expr}; }}\n'
        mod2, rep2 = testing_util.analyze_idl(bad)
        self.assertIsNone(mod2)
        self.assertEqual([d.rule for d in rep2.diagnostics], ['R6.16'])

  def test_float_rounding_and_evaluation_order(self):
    idl = ('interface demo {\n'
           'const int64_t BIG_INT = 9007199254740993;\n'
           'const double CONV_FIRST = BIG_INT - 9007199254740992.0;\n'
           'const double ORDER_LOSS = '
           '10000000000000000.0 + 1.0 - 10000000000000000.0;\n'
           'const double ORDER_KEEP = '
           '10000000000000000.0 - 10000000000000000.0 + 1.0;\n'
           'const float TENTH_F32 = 0.1;\n'
           'const double TENTH_F64 = 0.1;\n'
           'const double FROM_F32 = TENTH_F32;\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    vals = {d.name: d.value for d in mod.interface('demo').of_kind('constant')}
    expected_f32 = struct.unpack('<f', struct.pack('<f', 0.1))[0]
    self.assertEqual(vals['CONV_FIRST'], 0.0)
    self.assertEqual(vals['ORDER_LOSS'], 0.0)
    self.assertEqual(vals['ORDER_KEEP'], 1.0)
    self.assertEqual(vals['TENTH_F32'], expected_f32)
    self.assertNotEqual(vals['TENTH_F32'], vals['TENTH_F64'])
    self.assertEqual(vals['TENTH_F64'], 0.1)
    self.assertEqual(vals['FROM_F32'], expected_f32)

  def test_large_number_message_formatting_threshold_40_digits(self):
    exact_40 = '9' * 40
    over_40 = '9' * 45
    neg_40_digits = '-' + ('1' + '0' * 39)
    idl = ('interface demo {\n'
           f'const uint32_t A = {exact_40};\n'
           f'const uint32_t B = {over_40};\n'
           f'const int32_t C = {neg_40_digits};\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNone(mod)
    msgs = [d.message for d in rep.diagnostics]
    self.assertEqual(len(msgs), 3)
    self.assertIn(exact_40, msgs[0])
    self.assertIn('a number of 45 digits', msgs[1])
    self.assertNotIn(over_40, msgs[1])
    self.assertIn('a number of 40 digits', msgs[2])

  def test_const_of_typedef_chains_cross_interface_and_uses_r6_13(self):
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'typedef uint32_t Handle;\n'
             'typedef Handle PlayerHandle;\n'
             'typedef int64_t Ticks;\n'
             'typedef double Seconds;\n'
             'typedef float Ratio;\n'
             'typedef bool Flag;\n'
             'enum Kind { ONE = 1 };\n'
             'const Handle OTHER_BASE = 2;\n'
             '}\n')
    demo = ('#include "other.widl"\n'
            'interface demo {\n'
            'typedef other::PlayerHandle LocalHandle;\n'
            'typedef LocalHandle DeepHandle;\n'
            'typedef other::Seconds Duration;\n'
            'typedef other::Ratio Scale;\n'
            'const other::Handle CROSS_U32 = other::OTHER_BASE + 1;\n'
            'const DeepHandle CHAIN_U32 = CROSS_U32 * 2;\n'
            'const other::Ticks NEG_I64 = -1;\n'
            'const Duration FLOAT_D = CHAIN_U32 + 0.5;\n'
            'const Scale FLOAT_F = 0.1;\n'
            'const uint32_t FROM_TYPEDEF_CONST = CHAIN_U32 + 1;\n'
            'const double FLOAT_FROM_TYPEDEF = FLOAT_D + FLOAT_F;\n'
            'enum Slot { SLOT_A = CROSS_U32, SLOT_B = CHAIN_U32 };\n'
            'typedef ARRAY(uint8_t, CROSS_U32) SmallBuf;\n'
            'struct Box { ARRAY(uint32_t, CHAIN_U32) items; };\n'
            '}\n')
    mod, rep = testing_util.analyze_idl(demo, extra_files={'other.widl': other})
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])

    expected_f32 = struct.unpack('<f', struct.pack('<f', 0.1))[0]
    other_base = mod.interface('other').symbols['OTHER_BASE']
    self.assertEqual((other_base.type_name, other_base.value), ('uint32_t', 2))

    demo_iface = mod.interface('demo')
    consts = {
        d.name: (d.type_name, d.value) for d in demo_iface.of_kind('constant')
    }
    self.assertEqual(
        consts, {
            'CROSS_U32': ('uint32_t', 3),
            'CHAIN_U32': ('uint32_t', 6),
            'NEG_I64': ('int64_t', -1),
            'FLOAT_D': ('double', 6.5),
            'FLOAT_F': ('float', expected_f32),
            'FROM_TYPEDEF_CONST': ('uint32_t', 7),
            'FLOAT_FROM_TYPEDEF': ('double', 6.5 + expected_f32),
        })
    slot = demo_iface.symbols['Slot']
    self.assertEqual([(e.name, e.value) for e in slot.enumerators],
                     [('SLOT_A', 3), ('SLOT_B', 6)])
    self.assertEqual(demo_iface.symbols['SmallBuf'].type.count, 3)
    self.assertEqual(demo_iface.symbols['Box'].fields[0].type.count, 6)
    self.assertEqual(demo_iface.symbols['Box'].size, 24)

    bad_cases = [
        ('const other::Flag BAD = 1;', 'R6.13'),
        ('const other::Kind BAD = 1;', 'R6.13'),
        ('const other::OTHER_BASE BAD = 1;', 'R6.13'),
        ('const uint8_t BAD = 1;', 'R6.13'),
        ('const other::Handle BAD = -1;', 'R6.16'),
        ('const other::Ratio BAD = 1' + '0' * 40 + '.0;', 'R6.17'),
    ]
    for line, expected_rule in bad_cases:
      with self.subTest(line=line):
        bad_demo = f'#include "other.widl"\ninterface demo {{ {line} }}\n'
        mod2, rep2 = testing_util.analyze_idl(
            bad_demo, extra_files={'other.widl': other})
        self.assertIsNone(mod2)
        self.assertEqual([d.rule for d in rep2.diagnostics], [expected_rule])


class LayoutAndSignatureTests(unittest.TestCase):
  """6.12, R6.34, R12.2, R13.5, R13.9, R13.11: layouts and Wasm signatures."""

  def test_struct_and_payload_header_layouts(self):
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'struct PairU32 { uint32_t clear_bytes; uint32_t cipher_bytes; };\n'
           'struct InfoBox { int64_t pos; double vol; uint32_t flags; };\n'
           'struct FramePacket {\n'
           '  int64_t pts;\n'
           '  Bytes data;\n'
           '  ARRAY(uint8_t, 16) key_id;\n'
           '  ARRAY(PairU32) pairs;\n'
           '};\n'
           'struct ListView { string title; ARRAY(string) items; };\n'
           'struct CatalogView {\n'
           '  string owner;\n'
           '  ListView featured;\n'
           '  ARRAY(ListView) others;\n'
           '};\n'
           'typedef void ErrCb(uint32_t code, string message);\n'
           'typedef void StatsCb(\n'
           '    uint32_t a, uint32_t b, int64_t c,\n'
           '    double d, uint32_t e, bool f);\n'
           'MODULE_IMPORT void register_cbs(ErrCb e, StatsCb s);\n'
           'MODULE_EXPORT void on_msg(\n'
           '    uint32_t level, string text, double stamp, PairU32 span);\n'
           'MODULE_EXPORT void on_tags(ARRAY(string) tags);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])

    rt_size = mod.interface('runtime').symbols['Size']
    self.assertEqual((rt_size.size, rt_size.align, rt_size.is_plain),
                     (8, 4, True))
    self.assertEqual([f.offset for f in rt_size.fields], [0, 4])

    demo = mod.interface('demo')
    pair_u32 = demo.symbols['PairU32']
    self.assertEqual((pair_u32.size, pair_u32.align, pair_u32.is_plain),
                     (8, 4, True))
    self.assertEqual([f.offset for f in pair_u32.fields], [0, 4])

    info_box = demo.symbols['InfoBox']
    self.assertEqual((info_box.size, info_box.align, info_box.is_plain),
                     (24, 8, True))
    self.assertEqual([f.offset for f in info_box.fields], [0, 8, 16])

    pkt = demo.symbols['FramePacket']
    self.assertEqual((pkt.size, pkt.align, pkt.is_plain), (40, 8, False))
    self.assertEqual([f.offset for f in pkt.fields], [0, 8, 16, 32])

    lv = demo.symbols['ListView']
    self.assertEqual((lv.size, lv.align, lv.is_plain), (16, 4, False))
    self.assertEqual([f.offset for f in lv.fields], [0, 8])

    cv = demo.symbols['CatalogView']
    self.assertEqual((cv.size, cv.align, cv.is_plain), (32, 4, False))
    self.assertEqual([f.offset for f in cv.fields], [0, 8, 24])

    on_msg = demo.symbols['on_msg']
    self.assertTrue(on_msg.has_payload)
    self.assertEqual((on_msg.header_size, on_msg.header_align), (32, 8))
    self.assertEqual(on_msg.header_offsets, [0, 4, 16, 24])

    err_cb = demo.symbols['ErrCb']
    self.assertTrue(err_cb.has_payload)
    self.assertEqual((err_cb.header_size, err_cb.header_align), (12, 4))
    self.assertEqual(err_cb.header_offsets, [0, 4])

    on_tags = demo.symbols['on_tags']
    self.assertTrue(on_tags.has_payload)
    self.assertEqual((on_tags.header_size, on_tags.header_align), (8, 4))
    self.assertEqual(on_tags.header_offsets, [0])

    stats_cb = demo.symbols['StatsCb']
    self.assertTrue(stats_cb.has_payload)
    self.assertEqual((stats_cb.header_size, stats_cb.header_align), (32, 8))
    self.assertEqual(stats_cb.header_offsets, [0, 4, 8, 16, 24, 28])

  def test_zoo_and_wide_layouts(self):
    zoo_mod, zoo_rep = testing_util.analyze_zoo()
    self.assertIsNotNone(zoo_mod, [d.format() for d in zoo_rep.diagnostics])
    cage = zoo_mod.interface('zoo').symbols['Cage']
    self.assertTrue(cage.is_plain)
    self.assertEqual(cage.align, 8)
    herd = zoo_mod.interface('zoo').symbols['Herd']
    self.assertFalse(herd.is_plain)
    self.assertEqual(herd.align, 8)

    wide_mod, wide_rep = testing_util.analyze_wide()
    self.assertIsNotNone(wide_mod, [d.format() for d in wide_rep.diagnostics])
    self.assertEqual(wide_rep.diagnostics, [])
    wide = wide_mod.interface('wide')
    self.assertEqual((wide.symbols['Note'].size, wide.symbols['Note'].align),
                     (12, 4))
    self.assertEqual(wide.symbols['Plain'].align, 8)
    self.assertEqual(wide.symbols['Plain'].size % 8, 0)
    self.assertEqual(wide.symbols['Outer'].align, 8)
    self.assertEqual(wide.symbols['Record'].align, 8)
    self.assertEqual(wide.symbols['OuterRecord'].align, 8)

  def test_bool_array_and_padding_layouts(self):
    idl = ('interface demo {\n'
           'struct SingleBool { bool flag; };\n'
           'struct Padded {\n'
           '  bool a;\n'
           '  int64_t b;\n'
           '  ARRAY(uint8_t, 3) c;\n'
           '  uint32_t d;\n'
           '  bool e;\n'
           '};\n'
           'MODULE_EXPORT void ex4(string name, ARRAY(int64_t) times);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    demo = mod.interface('demo')

    sb = demo.symbols['SingleBool']
    self.assertEqual((sb.size, sb.align), (1, 1))
    self.assertEqual([f.offset for f in sb.fields], [0])

    padded = demo.symbols['Padded']
    self.assertEqual([f.offset for f in padded.fields], [0, 8, 16, 20, 24])
    self.assertEqual((padded.size, padded.align), (32, 8))

    ex4 = demo.symbols['ex4']
    self.assertEqual((ex4.header_size, ex4.header_align), (16, 4))
    self.assertEqual(ex4.header_offsets, [0, 8])

  def test_import_wasm_signatures_r12_2(self):
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'enum Mode { FAST = 0 };\n'
           'typedef ARRAY(uint8_t, 16) Key;\n'
           'struct Plain { uint32_t a; };\n'
           'struct Ind { string a; };\n'
           'typedef void Cb();\n'
           'MODULE_IMPORT Mode all_forms(\n'
           '    int32_t i32v, uint64_t u64v, float f32v, double f64v,\n'
           '    bool bv, Mode ev,\n'
           '    string text, ARRAY(uint32_t) arr, Key fixed_arr,\n'
           '    Plain ps, Ind is, Cb on_cb,\n'
           '    int64_t* out_val, Plain* out_ps, Key* out_fixed,\n'
           '    Bytes* out_bytes, ARRAY(Plain)* out_buf);\n'
           '}\n')
    rt = testing_util.runtime_text('MODULE_EXPORT void run_v(uint32_t id);\n')
    mod, rep = testing_util.analyze_idl(idl, runtime_idl=rt)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    fn = mod.interface('demo').symbols['all_forms']
    self.assertEqual(fn.wasm_results, ['i32'])
    self.assertEqual(fn.wasm_params, [
        ('i32', 'i32v'),
        ('i64', 'u64v'),
        ('f32', 'f32v'),
        ('f64', 'f64v'),
        ('i32', 'bv'),
        ('i32', 'ev'),
        ('i32', 'text'),
        ('i32', 'text_len'),
        ('i32', 'arr'),
        ('i32', 'arr_count'),
        ('i32', 'fixed_arr'),
        ('i32', 'ps'),
        ('i32', 'is'),
        ('i32', 'on_cb'),
        ('i32', 'out_val'),
        ('i32', 'out_ps'),
        ('i32', 'out_fixed'),
        ('i32', 'out_bytes'),
        ('i32', 'out_bytes_count'),
        ('i32', 'out_buf'),
        ('i32', 'out_buf_count'),
    ])

  def test_export_and_callback_payload_decisions_and_signatures(self):
    rt = testing_util.runtime_text(
        'MODULE_EXPORT void run_v(uint32_t id);\n'
        'MODULE_EXPORT void run_vjf(uint32_t id, uint64_t a0, float a1);\n'
        'MODULE_EXPORT uint64_t run_ji(uint32_t id, uint32_t a0);\n'
        'MODULE_EXPORT double run_dd(uint32_t id, double a0);\n',
        max_cb=2,
    )
    idl = ('#include "runtime.widl"\n'
           'interface demo {\n'
           'typedef void CbEmpty();\n'
           'typedef void CbAtLimit(int64_t a, float b);\n'
           'typedef int64_t CbOverLimit(uint32_t a, uint32_t b, uint32_t c);\n'
           'typedef int64_t CbString(string s);\n'
           'typedef double CbDouble(double x);\n'
           'MODULE_EXPORT void exp_many_scalars(\n'
           '    uint32_t a, uint32_t b, uint32_t c,\n'
           '    int64_t d, float e, double f);\n'
           'MODULE_EXPORT bool exp_plain_struct(Size s);\n'
           'MODULE_EXPORT void exp_fixed_array(ARRAY(uint8_t, 4) k);\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl, runtime_idl=rt)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    demo = mod.interface('demo')

    self.assertFalse(demo.symbols['CbEmpty'].has_payload)
    self.assertEqual(demo.symbols['CbEmpty'].signature, 'v')

    self.assertFalse(demo.symbols['CbAtLimit'].has_payload)
    self.assertEqual(demo.symbols['CbAtLimit'].signature, 'vjf')

    cb_over = demo.symbols['CbOverLimit']
    self.assertTrue(cb_over.has_payload)
    self.assertEqual(cb_over.signature, 'ji')
    self.assertEqual(cb_over.wasm_params, [('i32', 'payload_size')])

    self.assertTrue(demo.symbols['CbString'].has_payload)
    self.assertEqual(demo.symbols['CbString'].signature, 'ji')

    self.assertFalse(demo.symbols['CbDouble'].has_payload)
    self.assertEqual(demo.symbols['CbDouble'].signature, 'dd')

    exp_scalars = demo.symbols['exp_many_scalars']
    self.assertFalse(exp_scalars.has_payload)
    self.assertEqual(len(exp_scalars.wasm_params), 6)

    self.assertTrue(demo.symbols['exp_plain_struct'].has_payload)
    self.assertTrue(demo.symbols['exp_fixed_array'].has_payload)

  def test_usage_collection_taken_passed_and_sent(self):
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'enum ImportResult { B = 0 };\n'
             'enum CallbackParam { C = 0 };\n'
             'struct StructIn { string tag; };\n'
             'struct StructCb { string msg; };\n'
             'typedef void RemoteCb(CallbackParam e, StructCb payload);\n'
             '}\n')
    demo = ('#include "other.widl"\n'
            'interface demo {\n'
            'enum ImportParam { D = 0 };\n'
            'enum ExportParam { E = 0 };\n'
            'typedef void UnusedCb(uint32_t a);\n'
            'MODULE_IMPORT other::ImportResult call(\n'
            '    ImportParam p, other::StructIn x, other::RemoteCb cb);\n'
            'MODULE_EXPORT void notify(ExportParam e);\n'
            '}\n')
    mod, rep = testing_util.analyze_idl(demo, extra_files={'other.widl': other})
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    demo_if = mod.interface('demo')

    self.assertEqual([d.name for d in demo_if.taken_callbacks], ['RemoteCb'])
    # `StructCb` is passed to guest via `RemoteCb`, which `demo::call` takes.
    self.assertEqual([d.name for d in demo_if.passed_structs], ['StructCb'])

  def test_enum_scope_and_cross_interface_resolution(self):
    rt = ('interface runtime {\n'
          'const uint32_t ABI_VERSION_MAJOR = 1;\n'
          'const uint32_t ABI_VERSION_MINOR = 0;\n'
          'const uint32_t MAX_CALLBACK_PARAMS = 5;\n'
          'const uint32_t SHARED = 100;\n'
          'enum RtKind { BASE = 7 };\n'
          'MODULE_IMPORT bool take(uint32_t dst, uint32_t size,\n'
          '                        uint32_t capacity);\n'
          '}\n')
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'const uint32_t VAL = 5;\n'
             'enum Color { RED = 3 };\n'
             '}\n')
    demo = ('#include "other.widl"\n'
            'interface demo {\n'
            'const uint32_t ALPHA = 10;\n'
            'const uint32_t LATER = 50;\n'
            'enum TestEnum {\n'
            '  USES_CONST_BEFORE_ENUMERATOR = LATER,\n'
            '  ALPHA = 2,\n'
            '  USES_EARLIER_ENUMERATOR = ALPHA + 1,\n'
            '  LATER = 99,\n'
            '  USES_RT = SHARED + RtKind::BASE,\n'
            '  USES_OTHER = other::VAL + other::Color::RED,\n'
            '};\n'
            '}\n')
    mod, rep = testing_util.analyze_idl(
        demo, runtime_idl=rt, extra_files={'other.widl': other})
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    en = mod.interface('demo').symbols['TestEnum']
    by_name = {e.name: e.value for e in en.enumerators}
    self.assertEqual(by_name['USES_CONST_BEFORE_ENUMERATOR'], 50)
    self.assertEqual(by_name['ALPHA'], 2)
    self.assertEqual(by_name['USES_EARLIER_ENUMERATOR'], 3)
    self.assertEqual(by_name['LATER'], 99)
    self.assertEqual(by_name['USES_RT'], 107)
    self.assertEqual(by_name['USES_OTHER'], 8)

  def test_generated_names_5_5(self):
    # The words of a type's name. The form is that of a type, and is not
    # read from the letters: `H264V2` is also an upper-case name of one word.
    self.assertEqual(m.camel_words('KeyId'), ['Key', 'Id'])
    self.assertEqual(m.camel_words('H264Config'), ['H264', 'Config'])
    self.assertEqual(m.camel_words('VideoCodec'), ['Video', 'Codec'])
    self.assertEqual(m.camel_words('Size2d'), ['Size2d'])
    self.assertEqual(m.camel_words('A1'), ['A1'])
    self.assertEqual(m.camel_words('H264V2'), ['H264', 'V2'])
    self.assertEqual(m.camel_words('A1B2'), ['A1', 'B2'])
    # A name that is not a CamelCase name is given back as it is.
    self.assertEqual(m.camel_words('key_id'), ['key_id'])

    # A lower-case or an upper-case name in CamelCase.
    self.assertEqual(m.camel('key_id'), 'KeyId')
    self.assertEqual(m.camel('KEY_ID'), 'KeyId')
    self.assertEqual(m.camel('h264_4k'), 'H2644k')
    self.assertEqual(m.camel('H264_4K'), 'H2644k')
    self.assertEqual(m.camel('A1B2'), 'A1b2')
    self.assertEqual(m.camel('player'), 'Player')

    idl = ('#include "runtime.widl"\n'
           'interface video_player {\n'
           'const uint32_t KEY_ID_SIZE = 16;\n'
           'enum StreamState { H264_4K = 1 };\n'
           'enum H264Config { MAIN_PROFILE = 0 };\n'
           'struct FrameInfo { uint32_t key_id; };\n'
           'typedef void ErrorCallback(uint32_t code);\n'
           'MODULE_IMPORT void get_info();\n'
           'MODULE_EXPORT void on_ready();\n'
           '}\n')
    mod, rep = testing_util.analyze_files({
        'runtime.widl': testing_util.runtime_text(),
        'video_player.widl': idl,
    })
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    iface = mod.interface('video_player')
    self.assertEqual(
        m.const_name(iface.symbols['KEY_ID_SIZE']),
        'COBALT_VIDEO_PLAYER_KEY_ID_SIZE')
    enum_decl = iface.symbols['StreamState']
    self.assertEqual(m.type_name(enum_decl), 'CobaltVideoPlayerStreamState')
    self.assertEqual(
        m.enumerator_name(enum_decl, enum_decl.enumerators[0]),
        'COBALT_VIDEO_PLAYER_STREAM_STATE_H264_4K')
    h264_enum = iface.symbols['H264Config']
    self.assertEqual(m.type_name(h264_enum), 'CobaltVideoPlayerH264Config')
    self.assertEqual(
        m.enumerator_name(h264_enum, h264_enum.enumerators[0]),
        'COBALT_VIDEO_PLAYER_H264_CONFIG_MAIN_PROFILE')
    self.assertEqual(
        m.type_name(iface.symbols['FrameInfo']), 'CobaltVideoPlayerFrameInfo')
    self.assertEqual(
        m.function_name(iface.symbols['ErrorCallback']),
        'cobalt_video_player_error_callback')
    self.assertEqual(
        m.function_name(iface.symbols['get_info']),
        'cobalt_video_player_get_info')
    self.assertEqual(
        m.function_name(iface.symbols['on_ready']),
        'cobalt_video_player_on_ready')
    self.assertEqual(m.exports_trait_name(iface), 'CobaltVideoPlayerExports')

  def test_rust_module_name_collisions_r5_19(self):
    for bad_name, support in (
        ('type', ('wire',)),
        ('lib', ('wire',)),
        ('alloc', ('wire',)),
        ('custom_sup', ('custom_sup',)),
    ):
      with self.subTest(bad_name=bad_name):
        mod, rep = testing_util.analyze_files(
            {
                'runtime.widl': testing_util.runtime_text(),
                f'{bad_name}.widl': f'interface {bad_name} {{}}\n',
            },
            support_modules=support)
        self.assertIsNone(mod)
        self.assertEqual([d.rule for d in rep.diagnostics], ['R5.19'])

    mod2, rep2 = testing_util.analyze_files({
        'runtime.widl': testing_util.runtime_text(),
        'foo.widl': 'interface foo {}\n',
        'foo_raw.widl': 'interface foo_raw {}\n',
    })
    self.assertIsNone(mod2)
    self.assertEqual([d.rule for d in rep2.diagnostics], ['R5.19'])

  def test_r5_18_rejects_colliding_cpp_glue_locals(self):
    bad_idl = ('#include "runtime.widl"\n'
               'interface demo {\n'
               'enum Mode { A = 0 };\n'
               'struct BadGuest { ARRAY(string) guest; };\n'
               'typedef void BadCb(ARRAY(string) header);\n'
               'MODULE_IMPORT bool imp_result(string result);\n'
               'MODULE_IMPORT void imp_loop(ARRAY(Mode) modes, string e0);\n'
               'MODULE_EXPORT void exp_header(ARRAY(string) header);\n'
               'MODULE_EXPORT void exp_address(\n'
               '    ARRAY(string) header_address);\n'
               'MODULE_EXPORT void exp_idx(ARRAY(string) i0);\n'
               '}\n')
    mod, rep = testing_util.analyze_idl(bad_idl)
    self.assertIsNone(mod)
    self.assertEqual([d.rule for d in rep.diagnostics], ['R5.18'] * 7)
    # The raw function of an import has one variable for a parameter, and
    # no loop over an array but for the DCHECKs of plain elements. So the
    # names that the copy of an array had once are free in an import, and
    # so are those of the function that read a struct.
    good_idl = (
        '#include "runtime.widl"\n'
        'interface demo {\n'
        'enum Mode { A = 0 };\n'
        'typedef ARRAY(string) Row;\n'
        'struct Note { ARRAY(string) wire; string i0; Mode mode; };\n'
        'MODULE_IMPORT void imp_wire(ARRAY(string) p, uint32_t* p_wire,\n'
        '                            string p_data);\n'
        'MODULE_IMPORT void imp_idx(ARRAY(string) i0, ARRAY(Row) q, Size q1,\n'
        '                           string i1);\n'
        'MODULE_IMPORT void imp_notes(ARRAY(Note) notes, string e0,\n'
        '                             Note guest);\n'
        'MODULE_IMPORT void imp_out(ARRAY(Mode)* modes, string e0);\n'
        '}\n')
    mod, rep = testing_util.analyze_idl(good_idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])

  def test_r5_18_result_local_only_in_the_raw_function_of_an_import(self):
    # The raw function of an import with a result keeps it in `result_`: a
    # parameter that gets a variable of that name clashes with it.
    rt = testing_util.runtime_text(
        'MODULE_EXPORT uint32_t run_ii(uint32_t id, uint32_t a0);\n')
    bad_idl = ('#include "runtime.widl"\n'
               'interface demo {\n'
               'MODULE_IMPORT bool imp(uint32_t* result);\n'
               '}\n')
    mod, rep = testing_util.analyze_idl(bad_idl, runtime_idl=rt)
    self.assertIsNone(mod)
    self.assertEqual([d.rule for d in rep.diagnostics], ['R5.18'])
    # With no result there is no `result_`, and a parameter that gets no
    # variable never clashes. The function of an export, and the function
    # that a callback runs, have no variable that is named after a
    # parameter: WriteParams has them, and its own variables are `header_`
    # and `header_address_`.
    # So the names of the variables of those functions are free.
    good_idl = ('#include "runtime.widl"\n'
                'interface demo {\n'
                'typedef void GoodCb(ARRAY(string) result);\n'
                'typedef uint32_t ResultCb(ARRAY(string) result,\n'
                '                          ARRAY(string) id);\n'
                'MODULE_IMPORT void imp(string result, string import_scope);\n'
                'MODULE_IMPORT bool imp2(uint32_t result);\n'
                'MODULE_EXPORT void exp(ARRAY(string) result,\n'
                '                       ARRAY(string) export_scope);\n'
                'MODULE_EXPORT bool exp2(string result);\n'
                'MODULE_EXPORT uint32_t exp3(\n'
                '    ARRAY(string) result, ARRAY(string) instance,\n'
                '    ARRAY(string) payload, ARRAY(string) params,\n'
                '    ARRAY(string) size, ARRAY(string) buffer,\n'
                '    ARRAY(string) writer, ARRAY(string) value);\n'
                '}\n')
    mod, rep = testing_util.analyze_idl(good_idl, runtime_idl=rt)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])

  def test_give_up_and_no_cascade_on_dependent_declarations_g5_4(self):
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'const uint32_t BAD_C = -1;\n'
             'enum BadEnum { DUP = 0, DUP2 = 0 };\n'
             'struct BadStruct { void x; };\n'
             '}\n')
    demo = ('#include "other.widl"\n'
            'interface demo {\n'
            'const uint32_t USES_BAD_C = other::BAD_C + 1;\n'
            'const uint32_t USES_BAD_E = other::BadEnum::DUP;\n'
            'typedef ARRAY(uint32_t, USES_BAD_C) DepArr;\n'
            'struct DepStruct { other::BadStruct inner; };\n'
            'typedef void DepCb(DepStruct s);\n'
            'MODULE_IMPORT void dep_imp(DepArr a, DepCb cb);\n'
            'MODULE_EXPORT void dep_exp(other::BadEnum e);\n'
            'const uint32_t INDEPENDENT_OK = 7;\n'
            'const uint32_t INDEPENDENT_BAD = -5;\n'
            '}\n')
    mod, rep = testing_util.analyze_idl(demo, extra_files={'other.widl': other})
    self.assertIsNone(mod)
    # Only the 3 root errors in `other` and the 1 independent error in `demo`
    # are reported; all 7 dependent declarations in `demo` are silently given
    # up without cascade diagnostics.
    self.assertEqual([(d.rule, os.path.basename(d.pos.source.name), d.pos.line)
                      for d in rep.diagnostics], [
                          ('R6.16', 'other.widl', 3),
                          ('R6.8', 'other.widl', 4),
                          ('R6.31', 'other.widl', 5),
                          ('R6.16', 'demo.widl', 11),
                      ])

  def test_deep_indirect_struct_chain_dag_and_typedefs_do_not_recurse(self):
    lines = [
        '#include "runtime.widl"',
        'interface demo {',
        'struct S0 { string x; };',
        'struct D0 { string x; };',
        'typedef uint32_t T0;',
        'typedef ARRAY(uint8_t) V0;',
    ]
    for i in range(1, 1050):
      lines.append(f'struct S{i} {{ S{i - 1} a; }};')
      lines.append(f'typedef T{i - 1} T{i};')
      lines.append(f'typedef V{i - 1} V{i};')
    for i in range(1, 29):
      lines.append(f'struct D{i} {{ D{i - 1} a; D{i - 1} b; }};')
    lines.append('MODULE_IMPORT T1049 f(S1049 p, D28 q, V1049 r, V1049* out);')
    lines.append('MODULE_EXPORT void g(D28 q, V1049 r);')
    lines.append('}')
    mod, rep = testing_util.analyze_idl('\n'.join(lines) + '\n')
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    demo = mod.interface('demo')
    self.assertEqual(len(demo.passed_structs), 29)


class ModelCommentsAndEncodingTests(unittest.TestCase):
  """Comments carried to `model`, CRLF/tabs, EOF column, bare CR rejection."""

  def test_doc_and_trailing_comments_carried_to_model(self):
    idl = ('#include "runtime.widl"\n'
           '// Detached file comment.\n'
           '\n'
           '// Interface line 1.\n'
           '// Interface line 2.\n'
           'interface demo {\n'
           '\n'
           '// Detached before blank line.\n'
           '\n'
           '// Constant doc.\n'
           'const uint32_t LIMIT = 8; // max items\n'
           '// Enum doc.\n'
           'enum Mode {\n'
           '  // Enumerator doc.\n'
           '  IDLE = 0, // at rest\n'
           '  BUSY = 1  // running\n'
           '};\n'
           '// Struct doc.\n'
           'struct Packet {\n'
           '  // Field doc.\n'
           '  uint32_t seq; // sequence number\n'
           '};\n'
           '}\n')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    demo = mod.interface('demo')
    self.assertEqual(demo.doc, ['Interface line 1.', 'Interface line 2.'])
    self.assertEqual(demo.symbols['LIMIT'].doc, ['Constant doc.'])
    self.assertEqual(demo.symbols['LIMIT'].trailing, 'max items')
    mode = demo.symbols['Mode']
    self.assertEqual(mode.doc, ['Enum doc.'])
    self.assertEqual(mode.enumerators[0].doc, ['Enumerator doc.'])
    self.assertEqual(mode.enumerators[0].trailing, 'at rest')
    self.assertEqual(mode.enumerators[1].trailing, 'running')
    pkt = demo.symbols['Packet']
    self.assertEqual(pkt.doc, ['Struct doc.'])
    self.assertEqual(pkt.fields[0].doc, ['Field doc.'])
    self.assertEqual(pkt.fields[0].trailing, 'sequence number')

  def test_crlf_tabs_and_no_trailing_newline_valid_inputs(self):
    idl = ('#include "runtime.widl"\r\n'
           'interface\tdemo\t{\r\n'
           '\tconst\tuint32_t\tVAL\t=\t123;\t// trailing\r\n'
           '}')
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    self.assertEqual(mod.interface('demo').symbols['VAL'].value, 123)

  def test_eof_column_without_trailing_newline_and_bare_cr_rejected(self):
    idl = 'interface demo { const uint32_t X = a::'
    mod, rep = testing_util.analyze_idl(idl)
    self.assertIsNone(mod)
    self.assertEqual(len(rep.diagnostics), 1)
    self.assertEqual(rep.diagnostics[0].pos.col, len(idl) + 1)

    cr_idl = ('#include "runtime.widl"\n'
              '// harmless\rinjected_code();\n'
              'interface demo { const uint32_t X = 1; }\n')
    mod_cr, rep_cr = testing_util.analyze_idl(cr_idl)
    self.assertIsNone(mod_cr)
    self.assertEqual([d.rule for d in rep_cr.diagnostics], ['R4.1'])


class OptionalTypeTests(unittest.TestCase):
  """6.13, 11.5: optional types in the model."""

  @classmethod
  def setUpClass(cls):
    mod, rep = testing_util.analyze_idl(testing_util.OPTIONAL_IDL)
    assert mod is not None, [d.format() for d in rep.diagnostics]
    cls.demo = mod.interface('demo')

  def test_an_optional_type_is_one_address_and_makes_its_struct_indirect(self):
    track = self.demo.symbols['Track']
    self.assertFalse(track.is_plain)
    # A pair of 8 bytes, and then three addresses of 4 bytes.
    self.assertEqual([f.offset for f in track.fields], [0, 8, 12, 16])
    self.assertEqual((track.size, track.align), (20, 4))
    key, config, matrix = (f.type for f in track.fields[1:])
    for t in (key, config, matrix):
      self.assertTrue(m.is_optional(t))
      self.assertEqual(m.size_align(t), (4, 4))
      self.assertTrue(m.is_indirect(t))
      self.assertFalse(m.is_plain(t))
      self.assertFalse(m.is_scalar(t))
      self.assertFalse(m.holds_enum(t))
    # What it names keeps its kind: an indirect struct, a plain struct that
    # holds an enum, and a typedef of a fixed-size array.
    self.assertTrue(m.is_indirect_struct(key.inner))
    self.assertTrue(m.is_plain(config.inner))
    self.assertTrue(m.holds_enum(config.inner))
    self.assertIsInstance(matrix.inner, m.Alias)
    self.assertTrue(m.is_fixed_array(matrix.inner))
    # The address has the alignment of an address, whatever it names: a
    # `Config` is aligned to 8.
    self.assertEqual(m.size_align(config.inner), (16, 8))

  def test_an_optional_parameter_of_an_import_is_one_i32_r12_2(self):
    fn = self.demo.symbols['set_track']
    self.assertEqual(fn.wasm_params, [('i32', 'track'), ('i32', 'config'),
                                      ('i32', 'pair'), ('i32', 'callback')])
    self.assertFalse(any(param.is_star for param in fn.params))

  def test_an_optional_parameter_is_passed_in_the_payload_r13_9(self):
    export = self.demo.symbols['on_track']
    self.assertTrue(export.has_payload)
    self.assertEqual(export.wasm_params, [('i32', 'payload_size')])
    self.assertEqual(export.header_offsets, [0, 4])
    self.assertEqual((export.header_size, export.header_align), (8, 4))

    callback = self.demo.symbols['TrackCallback']
    self.assertTrue(callback.has_payload)
    self.assertEqual(callback.signature, 'vi')
    # `player`, then a `Track` of 20 bytes in place, then two addresses.
    self.assertEqual(callback.header_offsets, [0, 4, 24, 28])
    self.assertEqual((callback.header_size, callback.header_align), (32, 4))

    # One optional parameter is enough, also if it names a plain struct.
    mod, rep = testing_util.analyze_idl(
        '#include "runtime.widl"\n'
        'interface demo {\n'
        'MODULE_EXPORT void one(uint32_t n, OPTIONAL(Size) size);\n'
        '}\n')
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    one = mod.interface('demo').symbols['one']
    self.assertTrue(one.has_payload)
    self.assertEqual(one.header_offsets, [0, 4])

  def test_usage_collection_through_an_optional_type(self):
    # The glue of an export or a callback writes an indirect struct that an
    # OPTIONAL names, and what is inside it.
    self.assertEqual([d.name for d in self.demo.passed_structs],
                     ['KeyInfo', 'Track'])
    # Each type that an OPTIONAL of the interface names, once, in the order
    # of its first use.
    names = []
    for t in self.demo.optional_types:
      stripped = m.strip(t)
      if isinstance(stripped, m.FixedArray):
        names.append((m.strip(stripped.element).decl.name
                      if not isinstance(m.strip(stripped.element), m.Prim) else
                      m.strip(stripped.element).name, stripped.count))
      else:
        names.append(stripped.decl.name)
    self.assertEqual(
        names, ['KeyInfo', 'Config', ('float', 12), 'Track', ('Status', 2)])

  def test_optional_types_are_collected_once_and_per_interface(self):
    other = ('#include "runtime.widl"\n'
             'interface other {\n'
             'struct Box { int32_t x; };\n'
             'typedef ARRAY(float, 4) Row;\n'
             '}\n')
    demo = (
        '#include "other.widl"\n'
        'interface demo {\n'
        'typedef ARRAY(float, 4) Quad;\n'
        # A typedef, another typedef of the same array, and the array
        # itself are one type.
        'struct Holder { OPTIONAL(other::Row) a; OPTIONAL(Quad) b; '
        'OPTIONAL(ARRAY(float, 4)) c; OPTIONAL(ARRAY(float, 5)) d; };\n'
        'MODULE_IMPORT void f(OPTIONAL(other::Box) first, '
        'OPTIONAL(Holder) holder, OPTIONAL(other::Box) again);\n'
        '}\n')
    mod, rep = testing_util.analyze_idl(demo, extra_files={'other.widl': other})
    self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])
    # `other` declares the types, and has no OPTIONAL of its own.
    self.assertEqual(mod.interface('other').optional_types, [])
    types = mod.interface('demo').optional_types
    self.assertEqual(len(types), 4)
    self.assertEqual([m.strip(t).count for t in types[:2]], [4, 5])
    self.assertEqual([m.strip(t).decl.name for t in types[2:]],
                     ['Box', 'Holder'])
    # An interface that has none has an empty list.
    self.assertEqual(mod.interface('runtime').optional_types, [])

  def test_where_an_optional_type_cannot_be_written(self):
    box = 'struct Box { int32_t x; };\n'
    for body, rule, text in (
        ('struct Bad { OPTIONAL(int32_t) a; };', 'R6.50',
         "the type in 'OPTIONAL(...)' is a struct or a fixed-size array"),
        ('struct Bad { OPTIONAL(string) a; };', 'R6.50',
         'a string or a variable-length array that is empty says that '
         'there is none'),
        ('struct Bad { OPTIONAL(Bytes) a; };', 'R6.50', 'that is empty'),
        (box + 'struct Bad { OPTIONAL(OPTIONAL(Box)) a; };', 'R6.50',
         'is a struct or a fixed-size array'),
        (box + 'struct Bad { ARRAY(OPTIONAL(Box)) a; };', 'R6.21',
         "the element of an array can't be an optional type"),
        (box + 'struct Bad { ARRAY(OPTIONAL(Box), 2) a; };', 'R6.21',
         "the element of an array can't be an optional type"),
        (box + 'typedef OPTIONAL(Box) Maybe;', 'R6.41', 'an optional type'),
        (box + 'MODULE_IMPORT void f(OPTIONAL(Box)* b);', 'R6.37',
         "this type can't have a '*'"),
        (box + 'MODULE_IMPORT OPTIONAL(Box) f();', 'R7.2',
         'a result is void or a scalar type'),
    ):
      idl = '#include "runtime.widl"\ninterface demo {\n' + body + '\n}\n'
      mod, rep = testing_util.analyze_idl(idl)
      self.assertIsNone(mod, body)
      errors = [d for d in rep.diagnostics if d.severity == 'error']
      self.assertEqual([d.rule for d in errors], [rule], body)
      self.assertIn(text, errors[0].message, body)

  def test_r5_18_locals_of_an_optional_parameter(self):
    head = ('#include "runtime.widl"\n'
            'interface demo {\n'
            'enum Mode { A = 0 };\n'
            'struct Box { Mode mode; };\n'
            'typedef ARRAY(Mode, 2) Pair;\n')
    # An import has `p_` for an optional parameter, and the loop variables
    # of the DCHECKs of a fixed-size array that holds an enum.
    for body in (
        'MODULE_IMPORT bool f(OPTIONAL(Box) result);',
        'MODULE_IMPORT void f(OPTIONAL(ARRAY(Mode, 2)) modes, string e0);',
        'MODULE_IMPORT void f(OPTIONAL(ARRAY(Pair, 2)) pairs, string e1);',
    ):
      mod, rep = testing_util.analyze_idl(head + body + '\n}\n')
      self.assertIsNone(mod, body)
      self.assertEqual([d.rule for d in rep.diagnostics], ['R5.18'], body)
    # No loop for a struct, or for an array that holds no enum. And the
    # WriteParams and the WriteStruct of an optional value have no variable
    # of their own.
    for body in (
        'MODULE_IMPORT void f(OPTIONAL(Box) first, string e0);',
        'MODULE_IMPORT void f(OPTIONAL(ARRAY(float, 2)) m, string e0);',
        'MODULE_EXPORT void g(OPTIONAL(Box) header, OPTIONAL(Box) i0, '
        'OPTIONAL(Box) header_address);',
        'struct Held { OPTIONAL(Box) guest; OPTIONAL(Box) i0; };\n'
        'MODULE_EXPORT void g(Held held);',
    ):
      mod, rep = testing_util.analyze_idl(head + body + '\n}\n')
      self.assertIsNotNone(mod, [d.format() for d in rep.diagnostics])


if __name__ == '__main__':
  unittest.main()
