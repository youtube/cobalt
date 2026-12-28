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
"""Direct unit tests for `widl.lexer`."""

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
from widl import lexer
# pylint: enable=wrong-import-position


class LexerTokensAndPositionsTest(unittest.TestCase):
  """Token kinds, texts, positions, `repr`, and `describe`."""

  def test_identifiers_punctuation_and_positions(self):
    text = ('interface demo {\n'
            '  const uint32_t MAX_1 = (1 << 4) | 2 + 3 - 1 * _x;\n'
            '  typedef a::b* ptr_type;\n'
            '}\n')
    tokens, _ = testing_util.lex_text(text, 'pos.widl')
    summary = [
        (t.kind, t.text, t.pos.line, t.pos.col, t.pos.length) for t in tokens
    ]
    self.assertEqual(summary, [
        (lexer.IDENT, 'interface', 1, 1, 9),
        (lexer.IDENT, 'demo', 1, 11, 4),
        (lexer.PUNCT, '{', 1, 16, 1),
        (lexer.IDENT, 'const', 2, 3, 5),
        (lexer.IDENT, 'uint32_t', 2, 9, 8),
        (lexer.IDENT, 'MAX_1', 2, 18, 5),
        (lexer.PUNCT, '=', 2, 24, 1),
        (lexer.PUNCT, '(', 2, 26, 1),
        (lexer.NUMBER, '1', 2, 27, 1),
        (lexer.PUNCT, '<<', 2, 29, 2),
        (lexer.NUMBER, '4', 2, 32, 1),
        (lexer.PUNCT, ')', 2, 33, 1),
        (lexer.PUNCT, '|', 2, 35, 1),
        (lexer.NUMBER, '2', 2, 37, 1),
        (lexer.PUNCT, '+', 2, 39, 1),
        (lexer.NUMBER, '3', 2, 41, 1),
        (lexer.PUNCT, '-', 2, 43, 1),
        (lexer.NUMBER, '1', 2, 45, 1),
        (lexer.PUNCT, '*', 2, 47, 1),
        (lexer.IDENT, '_x', 2, 49, 2),
        (lexer.PUNCT, ';', 2, 51, 1),
        (lexer.IDENT, 'typedef', 3, 3, 7),
        (lexer.IDENT, 'a', 3, 11, 1),
        (lexer.PUNCT, '::', 3, 12, 2),
        (lexer.IDENT, 'b', 3, 14, 1),
        (lexer.PUNCT, '*', 3, 15, 1),
        (lexer.IDENT, 'ptr_type', 3, 17, 8),
        (lexer.PUNCT, ';', 3, 25, 1),
        (lexer.PUNCT, '}', 4, 1, 1),
        (lexer.EOF, '', 5, 1, 1),
    ])

  def test_single_colon_and_comma_punctuation(self):
    tokens, _ = testing_util.lex_text('a : , :: b')
    self.assertEqual(
        [(t.kind, t.text, t.pos.col, t.pos.length) for t in tokens[:-1]], [
            (lexer.IDENT, 'a', 1, 1),
            (lexer.PUNCT, ':', 3, 1),
            (lexer.PUNCT, ',', 5, 1),
            (lexer.PUNCT, '::', 7, 2),
            (lexer.IDENT, 'b', 10, 1),
        ])

  def test_token_describe_and_repr(self):
    tokens, _ = testing_util.lex_text('#include "a.widl"\nfoo')
    self.assertEqual(len(tokens), 4)
    inc_tok, str_tok, id_tok, eof_tok = (tokens[0], tokens[1], tokens[2],
                                         tokens[3])
    self.assertEqual(inc_tok.describe(), "'#include'")
    self.assertEqual(str_tok.describe(), 'the string "a.widl"')
    self.assertEqual(id_tok.describe(), "'foo'")
    self.assertEqual(eof_tok.describe(), 'the end of the file')
    self.assertIn("'a.widl'", repr(str_tok))


class LexerCommentsTest(unittest.TestCase):
  """Leading (own-line) and trailing comments and UTF-8 / control characters."""

  def test_own_line_and_trailing_comment_maps(self):
    text = ('// Single space stripped.\n'
            '//No space.\n'
            '//  Two spaces keeps one.\n'
            '//   \n'
            'const uint32_t X = 1; // trailing spaces stripped   \t\n'
            '  // Indented own-line with UTF-8: caf\u00e9 \t ok\n'
            'const string S = "not // a comment"; // real trailing\n')
    tokens, lex = testing_util.lex_text(text)
    self.assertEqual(tokens[-1].kind, lexer.EOF)
    self.assertEqual(
        lex.own_line_comments, {
            1: 'Single space stripped.',
            2: 'No space.',
            3: ' Two spaces keeps one.',
            4: '',
            6: 'Indented own-line with UTF-8: caf\u00e9 \t ok',
        })
    self.assertEqual(lex.trailing_comments, {
        5: 'trailing spaces stripped',
        7: 'real trailing',
    })
    str_tokens = [t for t in tokens if t.kind == lexer.STRING]
    self.assertEqual([t.text for t in str_tokens], ['not // a comment'])

  def test_bare_cr_and_del_in_comment_produce_r4_1_error_token(self):
    for label, text, bad_col in (
        ('bare_cr', 'interface a {\n// harmless\rinjected();\n}\n', 12),
        ('del_char', 'interface a {\n// bad\x7ftext\n}\n', 7),
        ('bel_char', 'interface a {\n// bad\x07text\n}\n', 7),
    ):
      with self.subTest(label=label):
        tokens, _ = testing_util.lex_text(text)
        err = tokens[-1]
        self.assertEqual(err.kind, lexer.ERROR)
        self.assertEqual(err.failure.diagnostic.rule, 'R4.1')
        self.assertEqual((err.pos.line, err.pos.col), (2, bad_col))


class LexerLiteralsAndDirectivesTest(unittest.TestCase):
  """Numbers, strings, `#include`, and lexical errors."""

  def test_valid_integer_and_decimal_number_tokens(self):
    tokens, _ = testing_util.lex_text('0 42 007 0.0 12.345 999999999999999999')
    self.assertEqual([t.kind for t in tokens[:-1]], [lexer.NUMBER] * 6)
    self.assertEqual([t.text for t in tokens[:-1]],
                     ['0', '42', '007', '0.0', '12.345', '999999999999999999'])

  def test_invalid_number_tokens(self):
    cases = [
        ('0x10', 'R6.14', 2),
        ('42u', 'R6.14', 3),
        ('10L', 'R6.14', 3),
        ('1e5', 'R6.14', 2),
        ('1.', 'R6.17', 2),
        ('1.2.3', 'R6.17', 4),
        ('1.5e2', 'R6.17', 4),
        ('1.5f', 'R6.17', 4),
        ('.5', 'R6.17', 1),
    ]
    for bad_num, expected_rule, expected_len in cases:
      with self.subTest(bad_num=bad_num):
        tokens, _ = testing_util.lex_text(bad_num)
        self.assertEqual(len(tokens), 1)
        err = tokens[0]
        self.assertEqual(err.kind, lexer.ERROR)
        self.assertEqual(err.failure.diagnostic.rule, expected_rule)
        self.assertEqual(err.pos.col, 1)
        self.assertEqual(err.pos.length, expected_len)

  def test_valid_and_invalid_strings(self):
    tokens, _ = testing_util.lex_text('"" "hello, world! ~"')
    self.assertEqual(
        [(t.kind, t.text, t.pos.col, t.pos.length) for t in tokens[:-1]], [
            (lexer.STRING, '', 1, 2),
            (lexer.STRING, 'hello, world! ~', 4, 17),
        ])

    bad_strings = [
        ('"unclosed', 1),
        ('"esc\\n"', 5),
        ('"quote\\""', 7),
        ('"tab\there"', 5),
        ('"del\x7fhere"', 5),
        ('"utf8\u00e9"', 6),
    ]
    for text, expected_col in bad_strings:
      with self.subTest(text=text):
        tokens, _ = testing_util.lex_text(text)
        err = tokens[-1]
        self.assertEqual(err.kind, lexer.ERROR)
        self.assertEqual(err.failure.diagnostic.rule, 'R6.18')
        self.assertEqual(err.pos.col, expected_col)

  def test_include_and_rejected_preprocessor_directives(self):
    tokens, _ = testing_util.lex_text('#include"runtime.widl"\n')
    self.assertEqual(
        [(t.kind, t.text, t.pos.col, t.pos.length) for t in tokens[:-1]], [
            (lexer.INCLUDE, '#include', 1, 8),
            (lexer.STRING, 'runtime.widl', 9, 14),
        ])

    for bad_dir, expected_len in (('#define X 1', 7), ('#pragma once', 7),
                                  ('#', 1), ('#includes "a.widl"', 9)):
      with self.subTest(bad_dir=bad_dir):
        tokens, _ = testing_util.lex_text(bad_dir)
        err = tokens[0]
        self.assertEqual(err.kind, lexer.ERROR)
        self.assertEqual(err.failure.diagnostic.rule, 'R4.7')
        self.assertEqual(err.pos.length, expected_len)

  def test_disallowed_tokens_and_stops_at_first_lexical_error(self):
    cases = [
        ('/* block */', 'R4.19', 2),
        ('<runtime.widl>', 'R4.15', 1),
        ('uint32_t x[4]', 'R8.1', 1),
        ('void f(...)', 'R7.6', 3),
        ('const uint32_t CAF\u00c9 = 1;', 'R4.1', 1),
        ('\x07const uint32_t X = 1;', 'R4.1', 1),
        ('a.b', None, 1),
        ('@attr', None, 1),
        ('1 & 2', None, 1),
        ('~1', None, 1),
        ('1 / 2', None, 1),
    ]
    for snippet, expected_rule, expected_len in cases:
      with self.subTest(snippet=snippet):
        tokens, _ = testing_util.lex_text(snippet)
        err = tokens[-1]
        self.assertEqual(err.kind, lexer.ERROR)
        self.assertEqual(err.failure.diagnostic.rule, expected_rule)
        self.assertEqual(err.pos.length, expected_len)

    # Earlier valid tokens remain before the first ERROR, and tokens after the
    # error are not scanned (no EOF token follows ERROR).
    tokens, _ = testing_util.lex_text('interface a {\n/* stop */ const X\n}\n')
    self.assertEqual([t.kind for t in tokens],
                     [lexer.IDENT, lexer.IDENT, lexer.PUNCT, lexer.ERROR])


class LexerLineEndingsAndEofTest(unittest.TestCase):
  """CRLF vs LF normalization, tab handling, and EOF positions."""

  def test_crlf_and_tabs_match_lf_tokens_and_comments(self):
    lf = ('#include "runtime.widl"\n'
          'interface\tdemo\t{\n'
          '\tconst\tuint32_t\tVAL\t=\t123;\t// trailing\n'
          '}')
    crlf = lf.replace('\n', '\r\n')
    tok_lf, lex_lf = testing_util.lex_text(lf)
    tok_crlf, lex_crlf = testing_util.lex_text(crlf)
    self.assertEqual(
        [(t.kind, t.text, t.pos.line, t.pos.col, t.pos.length) for t in tok_lf],
        [(t.kind, t.text, t.pos.line, t.pos.col, t.pos.length) for t in tok_crlf
        ])
    self.assertEqual(lex_lf.own_line_comments, lex_crlf.own_line_comments)
    self.assertEqual(lex_lf.trailing_comments, lex_crlf.trailing_comments)

  def test_eof_positions_with_and_without_trailing_newlines(self):
    tok_empty, _ = testing_util.lex_text('')
    self.assertEqual(
        (tok_empty[-1].kind, tok_empty[-1].pos.line, tok_empty[-1].pos.col),
        (lexer.EOF, 1, 1))

    no_nl = 'interface demo { const uint32_t X = 1; }'
    tok_no_nl, _ = testing_util.lex_text(no_nl)
    self.assertEqual((tok_no_nl[-1].pos.line, tok_no_nl[-1].pos.col),
                     (1, len(no_nl) + 1))

    with_nl = 'interface demo {}\n'
    tok_nl, _ = testing_util.lex_text(with_nl)
    self.assertEqual((tok_nl[-1].pos.line, tok_nl[-1].pos.col), (2, 1))

    two_nl = 'interface demo {}\n\n'
    tok_two_nl, _ = testing_util.lex_text(two_nl)
    self.assertEqual((tok_two_nl[-1].pos.line, tok_two_nl[-1].pos.col), (3, 1))


if __name__ == '__main__':
  unittest.main()
