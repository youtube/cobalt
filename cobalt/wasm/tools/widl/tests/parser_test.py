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
"""Direct unit tests for `widl.parser`."""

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
from widl import parser
from widl.diagnostics import SyntaxFailure
# pylint: enable=wrong-import-position


def _expr_tuple(node):
  """Converts an expression AST node into a nested tuple for comparison."""
  if isinstance(node, parser.Number):
    return ('num', node.text)
  if isinstance(node, parser.String):
    return ('str', node.text)
  if isinstance(node, parser.NameRef):
    return ('name', tuple(node.parts))
  if isinstance(node, parser.Unary):
    return (node.op, _expr_tuple(node.operand))
  if isinstance(node, parser.Binary):
    return (node.op, _expr_tuple(node.left), _expr_tuple(node.right))
  raise AssertionError(f'Unexpected AST node: {node!r}')


class ParserDeclarationsTest(unittest.TestCase):
  """AST construction for files, includes, interfaces, and declarations."""

  def test_file_includes_and_multiple_interfaces(self):
    idl = ('#include "runtime.widl"\n'
           '#include "sub/shapes.widl"\n'
           'interface empty {}\n'
           'interface BadCaseName {\n'
           '  const uint32_t X = 1;\n'
           '}\n')
    tree, rep = testing_util.parse_text(idl)
    self.assertEqual(rep.diagnostics, [])
    self.assertIsInstance(tree, parser.File)
    self.assertEqual([inc.path for inc in tree.includes],
                     ['runtime.widl', 'sub/shapes.widl'])
    self.assertEqual([iface.name for iface in tree.interfaces],
                     ['empty', 'BadCaseName'])
    self.assertEqual(tree.interfaces[0].decls, [])
    self.assertEqual(len(tree.interfaces[1].decls), 1)

  def test_name_error_helper(self):
    self.assertIsNone(parser.name_error('player', 'lower', 'an interface'))
    self.assertIsNone(parser.name_error('h264_4k_1', 'lower', 'a field'))
    self.assertIsNone(parser.name_error('KEY_ID_2', 'upper', 'a constant'))

    for builtin in parser.BUILTIN_NAMES:
      msg = parser.name_error(builtin, 'lower', 'an import')
      self.assertIn('built-in name', msg)

    for bad_lower in ('_a', 'a_', 'a__b', '1a', 'Camel', 'UPPER'):
      msg = parser.name_error(bad_lower, 'lower', 'an import')
      self.assertIn('not a lower-case name', msg)

    for bad_upper in ('_A', 'A_', 'A__B', '1A', 'Camel', 'lower'):
      msg = parser.name_error(bad_upper, 'upper', 'a constant')
      self.assertIn('not an upper-case name', msg)

  def test_name_error_camel_form(self):
    for good in ('Info', 'VideoCodec', 'H264Config', 'Size2d', 'A1'):
      with self.subTest(good=good):
        self.assertIsNone(parser.name_error(good, 'camel', 'a struct'))

    for bad in ('info', 'video_codec', 'HTTPServer', 'XRay', 'Size2D', 'S',
                'videoCodec', 'Video_Codec'):
      with self.subTest(bad=bad):
        msg = parser.name_error(bad, 'camel', 'a struct')
        self.assertIsNotNone(msg)
        self.assertIn('not a CamelCase name', msg)

    msg_info = parser.name_error('info', 'camel', 'a struct')
    self.assertTrue(msg_info.endswith(", such as 'Info'"), msg_info)
    msg_codec = parser.name_error('video_codec', 'camel', 'an enum')
    self.assertTrue(msg_codec.endswith(", such as 'VideoCodec'"), msg_codec)
    # Lower-case names whose capitalized form is not valid CamelCase get no
    # suggestion, and non-lower-case invalid names get none either.
    for no_suggestion in ('s', 'a_b', 'HTTPServer', 'Video_Codec'):
      with self.subTest(no_suggestion=no_suggestion):
        msg = parser.name_error(no_suggestion, 'camel', 'a struct')
        self.assertNotIn('such as', msg)

    for builtin in parser.BUILTIN_NAMES:
      with self.subTest(builtin=builtin):
        msg = parser.name_error(builtin, 'camel', 'a struct')
        self.assertIn('built-in name', msg)
        self.assertNotIn('not a CamelCase name', msg)

  def test_each_declaration_kind_produces_expected_ast_node(self):
    idl = (
        'interface demo {\n'
        '  const uint32_t LIMIT = 16;\n'
        '  const string LABEL = "cobalt";\n'
        '  enum State {\n'
        '    IDLE = 0,\n'
        '    RUNNING = 1\n'
        '  };\n'
        '  struct Item {\n'
        '    uint32_t id;\n'
        '    other::Tag kind;\n'
        '  };\n'
        '  typedef ARRAY(uint8_t, LIMIT) Digest;\n'
        '  typedef bool ReadyCb(other::Tag t, string msg);\n'
        '  MODULE_IMPORT uint32_t load(ARRAY(other::Item)* buf, ReadyCb cb);\n'
        '  MODULE_EXPORT void reset();\n'
        '}\n')
    tree, rep = testing_util.parse_text(idl)
    self.assertEqual(rep.diagnostics, [])
    decls = tree.interfaces[0].decls
    self.assertEqual(len(decls), 8)

    c_int, c_str, enum_d, struct_d, td_d, cb_d, imp_d, exp_d = decls

    self.assertIsInstance(c_int, parser.Const)
    self.assertEqual((c_int.type_parts, c_int.name), (['uint32_t'], 'LIMIT'))
    self.assertEqual(_expr_tuple(c_int.expr), ('num', '16'))

    self.assertIsInstance(c_str, parser.Const)
    self.assertEqual((c_str.type_parts, c_str.name), (['string'], 'LABEL'))
    self.assertEqual(_expr_tuple(c_str.expr), ('str', 'cobalt'))

    self.assertIsInstance(enum_d, parser.Enum)
    self.assertEqual(enum_d.name, 'State')
    self.assertEqual(
        [(e.name, _expr_tuple(e.expr)) for e in enum_d.enumerators],
        [('IDLE', ('num', '0')), ('RUNNING', ('num', '1'))])

    self.assertIsInstance(struct_d, parser.Struct)
    self.assertEqual(struct_d.name, 'Item')
    self.assertEqual([f.name for f in struct_d.fields], ['id', 'kind'])
    self.assertTrue(struct_d.fields[0].type.is_builtin('uint32_t'))
    self.assertFalse(struct_d.fields[1].type.is_builtin('Tag'))
    self.assertEqual(struct_d.fields[1].type.parts, ['other', 'Tag'])

    self.assertIsInstance(td_d, parser.Typedef)
    self.assertEqual((td_d.name, td_d.stars), ('Digest', 0))
    self.assertTrue(td_d.type.is_array)
    self.assertEqual(td_d.type.element.parts, ['uint8_t'])
    self.assertEqual(_expr_tuple(td_d.type.size), ('name', ('LIMIT',)))

    self.assertIsInstance(cb_d, parser.CallbackType)
    self.assertEqual((cb_d.name, cb_d.result.parts, cb_d.result_stars),
                     ('ReadyCb', ['bool'], 0))
    self.assertEqual([(p.name, p.type.parts, p.stars) for p in cb_d.params],
                     [('t', ['other', 'Tag'], 0), ('msg', ['string'], 0)])
    self.assertEqual(cb_d.text,
                     'typedef bool ReadyCb(other::Tag t, string msg);')

    self.assertIsInstance(imp_d, parser.Function)
    self.assertTrue(imp_d.is_import)
    self.assertEqual(imp_d.name, 'load')
    self.assertEqual(imp_d.params[0].stars, 1)
    self.assertTrue(imp_d.params[0].type.is_array)
    self.assertEqual(imp_d.params[0].type.element.parts, ['other', 'Item'])
    self.assertEqual(
        imp_d.text,
        'MODULE_IMPORT uint32_t load(ARRAY(other::Item)* buf, ReadyCb cb);')

    self.assertIsInstance(exp_d, parser.Function)
    self.assertFalse(exp_d.is_import)
    self.assertEqual((exp_d.name, exp_d.params), ('reset', []))
    self.assertEqual(exp_d.text, 'MODULE_EXPORT void reset();')

  def test_empty_enum_and_empty_struct_report_via_reporter_and_continue(self):
    idl = ('interface demo {\n'
           '  enum EmptyEnum {};\n'
           '  struct EmptyStruct {};\n'
           '  const uint32_t AFTER = 1;\n'
           '}\n')
    tree, rep = testing_util.parse_text(idl)
    self.assertEqual([d.rule for d in rep.diagnostics], ['R6.6', 'R6.30'])
    self.assertEqual(len(tree.interfaces[0].decls), 3)

  def test_name_on_two_lines_keeps_the_length_of_its_first_part(self):
    """The place of a qualified name is on the line of its first part: the
    length is not computed across lines."""
    tree, rep = testing_util.parse_text('interface demo {\n'
                                        'const other\n'
                                        '    ::Handle A = other\n'
                                        '  ::B;\n'
                                        'typedef other\n'
                                        '        ::Handle H2;\n'
                                        '}\n')
    self.assertEqual(rep.diagnostics, [])
    const, typedef = tree.interfaces[0].decls
    self.assertEqual(const.type_parts, ['other', 'Handle'])
    self.assertEqual((const.type_pos.line, const.type_pos.length), (2, 5))
    self.assertEqual((const.expr.pos.line, const.expr.pos.length), (3, 5))
    self.assertEqual((typedef.type.pos.line, typedef.type.pos.length), (5, 5))

  def test_const_type_parts_unqualified_and_qualified_pos_and_length(self):
    idl = ('interface demo {\n'
           '  const uint32_t BUILTIN = 1;\n'
           '  const Handle LOCAL_TD = 2;\n'
           '  const other::Handle QUALIFIED_TD = 3;\n'
           '  const other :: Handle SPACED_TD = 4;\n'
           '}\n')
    tree, rep = testing_util.parse_text(idl)
    self.assertEqual(rep.diagnostics, [])
    decls = tree.interfaces[0].decls
    self.assertEqual(len(decls), 4)

    expected = [
        ('BUILTIN', ['uint32_t'], 2, 9, len('uint32_t')),
        ('LOCAL_TD', ['Handle'], 3, 9, len('Handle')),
        ('QUALIFIED_TD', ['other', 'Handle'], 4, 9, len('other::Handle')),
        ('SPACED_TD', ['other', 'Handle'], 5, 9, len('other :: Handle')),
    ]
    for decl, (name, parts, line, col, length) in zip(decls, expected):
      self.assertIsInstance(decl, parser.Const)
      self.assertEqual(decl.name, name)
      self.assertEqual(decl.type_parts, parts)
      self.assertEqual(
          (decl.type_pos.line, decl.type_pos.col, decl.type_pos.length),
          (line, col, length))


class ParserExpressionsAndArrayNestingTest(unittest.TestCase):
  """Operator precedence, associativity, `ARRAY` nesting, and depth cap G5.7."""

  def test_expression_precedence_and_left_associativity(self):
    idl = ('interface demo {\n'
           '  const int32_t PREC = 1 | 2 << 3 + 4 * -5;\n'
           '  const int32_t ASSOC = 10 - 3 - 2 + 1;\n'
           '  const int32_t SHIFT_OR = 1 | 2 | 3 << 4 << 5;\n'
           '  const int32_t PAREN = (1 + 2) * -(-3);\n'
           '  const int32_t NAMES = A + b::C + d::e::F;\n'
           '}\n')
    tree, _ = testing_util.parse_text(idl)
    exprs = {d.name: _expr_tuple(d.expr) for d in tree.interfaces[0].decls}

    self.assertEqual(exprs['PREC'],
                     ('|', ('num', '1'), ('<<', ('num', '2'),
                                          ('+', ('num', '3'),
                                           ('*', ('num', '4'),
                                            ('-', ('num', '5')))))))
    self.assertEqual(exprs['ASSOC'],
                     ('+', ('-', ('-', ('num', '10'), ('num', '3')),
                            ('num', '2')), ('num', '1')))
    self.assertEqual(exprs['SHIFT_OR'],
                     ('|', ('|', ('num', '1'), ('num', '2')),
                      ('<<', ('<<', ('num', '3'), ('num', '4')), ('num', '5'))))
    self.assertEqual(exprs['PAREN'], ('*', ('+', ('num', '1'), ('num', '2')),
                                      ('-', ('-', ('num', '3')))))
    self.assertEqual(exprs['NAMES'],
                     ('+', ('+', ('name', ('A',)), ('name', ('b', 'C'))),
                      ('name', ('d', 'e', 'F'))))

  def test_nested_array_types(self):
    idl = ('interface demo {\n'
           '  typedef ARRAY(ARRAY(ARRAY(other::Box, 2), N | 1)) Nested;\n'
           '}\n')
    tree, _ = testing_util.parse_text(idl)
    outer = tree.interfaces[0].decls[0].type
    self.assertTrue(outer.is_array)
    self.assertIsNone(outer.size)

    mid = outer.element
    self.assertTrue(mid.is_array)
    self.assertEqual(
        _expr_tuple(mid.size), ('|', ('name', ('N',)), ('num', '1')))

    inner = mid.element
    self.assertTrue(inner.is_array)
    self.assertEqual(_expr_tuple(inner.size), ('num', '2'))
    self.assertEqual(inner.element.parts, ['other', 'Box'])

  def test_depth_cap_g5_7_counts_parens_and_arrays_together(self):
    # G5.7 gives the number.
    self.assertEqual(parser.MAX_DEPTH, 64)
    lim = parser.MAX_DEPTH
    ok_parens = '(' * lim + '1' + ')' * lim
    bad_parens = '(' * (lim + 1) + '1' + ')' * (lim + 1)

    ok_arrays = 'ARRAY(' * lim + 'uint32_t' + ')' * lim
    bad_arrays = 'ARRAY(' * (lim + 1) + 'uint32_t' + ')' * (lim + 1)

    # `half` arrays inside one another, and parentheses around the size of
    # the innermost one: the two are counted together.
    half = lim // 2

    def mixed(parens):
      size = '(' * parens + '1' + ')' * parens
      inner = f'uint32_t, {size})'
      return 'ARRAY(' * half + inner + ', 1)' * (half - 1)

    ok_mixed = mixed(lim - half)
    bad_mixed = mixed(lim - half + 1)

    for ok_idl in (
        f'interface a {{ const uint32_t X = {ok_parens}; }}\n',
        f'interface a {{ typedef {ok_arrays} Tt; }}\n',
        f'interface a {{ typedef {ok_mixed} Tt; }}\n',
    ):
      tree, _ = testing_util.parse_text(ok_idl)
      self.assertEqual(len(tree.interfaces), 1)

    for bad_idl in (
        f'interface a {{ const uint32_t X = {bad_parens}; }}\n',
        f'interface a {{ typedef {bad_arrays} Tt; }}\n',
        f'interface a {{ typedef {bad_mixed} Tt; }}\n',
    ):
      with self.assertRaises(SyntaxFailure) as ctx:
        testing_util.parse_text(bad_idl)
      self.assertEqual(ctx.exception.diagnostic.rule, 'G5.7')


class ParserSyntaxErrorsAndCommentsTest(unittest.TestCase):
  """Syntax error rules, first-error priority, and comment attachment."""

  def test_syntax_errors_raise_syntax_failure_with_expected_rule(self):
    cases = [
        ('// empty file\n', 'R4.3'),
        ('interface a {}\n#include "b.widl"\n', 'R4.6'),
        ('interface a { #include "b.widl"\n }\n', 'R4.6'),
        ('const uint32_t X = 1;\n', 'R4.5'),
        ('interface a {\ninterface b {}\n}\n', 'R4.3'),
        ('interface a {\nconst uint32_t X = 1;\n', 'R4.8'),
        ('interface a {};\n', 'R4.8'),
        ('#include\ninterface a {}\n', 'R4.15'),
        ('#include 123\ninterface a {}\n', 'R4.15'),
        ('#include "foo.h"\ninterface a {}\n', 'R4.15'),
        ('#include "a.widl" extra\ninterface a {}\n', 'R4.15'),
        ('interface a { void f(); }\n', 'R4.4'),
        ('interface a { enum Ee { A }; }\n', 'R6.7'),
        ('interface a { enum Ee { A = 0 B = 1 }; }\n', 'R6.5'),
        ('interface a { enum Ee { A, }; }\n', 'R6.7'),
        ('interface a { struct Ss { struct Inner { uint32_t x; }; }; }\n',
         'R6.32'),
        ('interface a { struct Ss { uint32_t x : 1; }; }\n', 'R8.1'),
        ('interface a { typedef void (*Cb)(); }\n', 'R8.1'),
        ('interface a { typedef void Cb(void); }\n', 'R6.45'),
        ('interface a { MODULE_IMPORT void f(void); }\n', 'R7.3'),
        ('interface a { MODULE_EXPORT void f(void); }\n', 'R7.9'),
        ('interface a { MODULE_IMPORT void f(uint32_t x = 1); }\n', 'R7.6'),
        ('interface a { MODULE_IMPORT void f() {} }\n', 'R8.1'),
        ('interface a { MODULE_IMPORT void f(const uint32_t x); }\n', 'R7.6'),
        ('interface a { MODULE_IMPORT void f(struct Ss x); }\n', 'R6.29'),
        ('interface a { MODULE_IMPORT void f(enum Ee x); }\n', 'R6.5'),
        ('interface a { MODULE_IMPORT void f(unsigned x); }\n', 'R6.2'),
        ('interface a { MODULE_IMPORT void f(union Uu x); }\n', 'R8.1'),
        ('interface a { typedef ARRAY(uint32_t*) Bad; }\n', 'R6.36'),
        ('interface a { const uint32_t X = a::b::c::D; }\n', 'R5.12'),
        ('interface a { const uint32_t X = --1; }\n', 'R6.13'),
        ('interface a { const uint32_t X = ("hi"); }\n', 'R6.13'),
        ('interface a { MODULE_IMPORT void f(uint32_t x,); }\n', None),
        ('interface a { const uint32_t X = a::', 'R5.10'),
        ('interface a { const 123 X = 1; }\n', 'R6.12'),
        ('interface a { const other::123 X = 1; }\n', 'R5.10'),
        ('interface a { const a::b::c X = 1; }\n', None),
    ]
    for bad_idl, expected_rule in cases:
      with self.subTest(bad_idl=bad_idl):
        with self.assertRaises(SyntaxFailure) as ctx:
          testing_util.parse_text(bad_idl)
        self.assertEqual(ctx.exception.diagnostic.rule, expected_rule)

  def test_earlier_syntax_error_reported_before_later_lexer_error(self):
    # Line 2 has a parser error (missing `;`), line 4 has a lexer error (`/*`).
    idl = ('interface demo {\n'
           '  const uint32_t X = 1\n'
           '  const uint32_t Y = 2;\n'
           '  /* block comment */\n'
           '}\n')
    with self.assertRaises(SyntaxFailure) as ctx:
      testing_util.parse_text(idl)
    diag = ctx.exception.diagnostic
    self.assertEqual(diag.rule, 'R6.12')
    self.assertEqual(diag.pos.line, 3)

  def test_comment_attachment_at_syntax_level(self):
    idl = ('// Detached top-of-file comment.\n'
           '#include "runtime.widl"\n'
           '\n'
           '// Interface doc 1.\n'
           '// Interface doc 2.\n'
           'interface demo {\n'
           '\n'
           '// Detached comment before blank line.\n'
           '\n'
           '// Const doc.\n'
           'const uint32_t LIMIT = 8; // max items\n'
           '// Typedef doc.\n'
           'typedef uint32_t Handle; // opaque\n'
           '// Enum doc.\n'
           'enum Mode {\n'
           '  // Idle doc.\n'
           '  IDLE = 0, // resting\n'
           '  BUSY = 1 // active\n'
           '};\n'
           '// Struct doc.\n'
           'struct Pair {\n'
           '  // First doc.\n'
           '  uint32_t a; uint32_t b; // only on b\n'
           '};\n'
           '// Callback doc.\n'
           'typedef void Cb();\n'
           '// Import doc.\n'
           'MODULE_IMPORT void imp();\n'
           '// Export doc.\n'
           'MODULE_EXPORT void exp();\n'
           '}\n')
    tree, _ = testing_util.parse_text(idl)
    iface = tree.interfaces[0]
    self.assertEqual(iface.doc, ['Interface doc 1.', 'Interface doc 2.'])

    c_lim, td_h, en_m, st_p, cb_d, imp_d, exp_d = iface.decls
    self.assertEqual((c_lim.doc, c_lim.trailing), (['Const doc.'], 'max items'))
    self.assertEqual((td_h.doc, td_h.trailing), (['Typedef doc.'], 'opaque'))
    self.assertEqual(en_m.doc, ['Enum doc.'])
    self.assertEqual((en_m.enumerators[0].doc, en_m.enumerators[0].trailing),
                     (['Idle doc.'], 'resting'))
    self.assertEqual((en_m.enumerators[1].doc, en_m.enumerators[1].trailing),
                     ([], 'active'))
    self.assertEqual(st_p.doc, ['Struct doc.'])
    # Comments go by lines (G6.6). Two fields on one line both have the
    # comment lines above that line; only the last one has the comment after
    # it.
    self.assertEqual([f.name for f in st_p.fields], ['a', 'b'])
    self.assertEqual((st_p.fields[0].doc, st_p.fields[0].trailing),
                     (['First doc.'], None))
    self.assertEqual((st_p.fields[1].doc, st_p.fields[1].trailing),
                     (['First doc.'], 'only on b'))
    self.assertEqual(cb_d.doc, ['Callback doc.'])
    self.assertEqual(imp_d.doc, ['Import doc.'])
    self.assertEqual(exp_d.doc, ['Export doc.'])


class ParserOptionalTypesTest(unittest.TestCase):
  """R6.49: `OPTIONAL(T)`, as a type is written."""

  def test_optional_types_of_a_field_and_of_a_parameter(self):
    idl = ('interface demo {\n'
           '  struct Holder {\n'
           '    OPTIONAL(other::Box) box;\n'
           '    OPTIONAL(ARRAY(float, 12)) matrix;\n'
           '  };\n'
           '  MODULE_IMPORT void f(OPTIONAL(Holder) holder);\n'
           '}\n')
    tree, _ = testing_util.parse_text(idl)
    holder, function = tree.interfaces[0].decls
    box = holder.fields[0].type
    self.assertTrue(box.is_optional)
    self.assertFalse(box.is_array)
    self.assertIsNone(box.parts)
    self.assertEqual(box.optional.parts, ['other', 'Box'])
    self.assertEqual(holder.fields[0].stars, 0)

    matrix = holder.fields[1].type
    self.assertTrue(matrix.is_optional)
    self.assertTrue(matrix.optional.is_array)
    self.assertEqual(matrix.optional.element.parts, ['float'])
    self.assertEqual(_expr_tuple(matrix.optional.size), ('num', '12'))

    param = function.params[0]
    self.assertTrue(param.type.is_optional)
    self.assertEqual(param.type.optional.parts, ['Holder'])
    # The echo of the declaration has the type as it is written.
    self.assertEqual(function.text,
                     'MODULE_IMPORT void f(OPTIONAL(Holder) holder);')
    # A type that is a name, or an array, is not optional.
    self.assertFalse(param.type.optional.is_optional)
    self.assertFalse(matrix.optional.is_optional)

  def test_optional_is_a_built_in_name(self):
    self.assertIn('OPTIONAL', parser.BUILTIN_NAMES)
    self.assertEqual(
        parser.name_error('OPTIONAL', 'upper', 'a constant'),
        "'OPTIONAL' is a built-in name: it can't be the name of a constant")

  def test_optional_syntax_errors(self):
    for idl, rule in (
        ('interface a { struct S { OPTIONAL Box b; }; }\n', 'R6.49'),
        ('interface a { struct S { OPTIONAL(Box, 2) b; }; }\n', 'R6.49'),
        ('interface a { struct S { OPTIONAL(Box b; }; }\n', 'R6.49'),
        ('interface a { struct S { OPTIONAL(Box*) b; }; }\n', 'R6.36'),
        ('interface a { struct S { OPTIONAL() b; }; }\n', None),
    ):
      with self.assertRaises(SyntaxFailure, msg=idl) as ctx:
        testing_util.parse_text(idl)
      self.assertEqual(ctx.exception.diagnostic.rule, rule, idl)

  def test_depth_cap_g5_7_counts_optional_types_too(self):
    lim = parser.MAX_DEPTH
    # The analyzer refuses an OPTIONAL in an OPTIONAL (R6.50). The parser
    # reads it, to the same depth as arrays and parentheses.
    ok = 'OPTIONAL(' * lim + 'Box' + ')' * lim
    bad = 'OPTIONAL(' * (lim + 1) + 'Box' + ')' * (lim + 1)
    mixed_ok = 'OPTIONAL(' + 'ARRAY(' * (lim - 1) + 'Box' + ')' * lim
    mixed_bad = 'OPTIONAL(' + 'ARRAY(' * lim + 'Box' + ')' * (lim + 1)
    for ok_idl in (ok, mixed_ok):
      tree, _ = testing_util.parse_text(
          f'interface a {{ struct S {{ {ok_idl} b; }}; }}\n')
      self.assertEqual(len(tree.interfaces), 1)
    for bad_idl in (bad, mixed_bad):
      with self.assertRaises(SyntaxFailure) as ctx:
        testing_util.parse_text(
            f'interface a {{ struct S {{ {bad_idl} b; }}; }}\n')
      self.assertEqual(ctx.exception.diagnostic.rule, 'G5.7')


if __name__ == '__main__':
  unittest.main()
