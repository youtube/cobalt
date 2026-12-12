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
"""The lexer of the IDL: the text of a file as tokens (Appendix A of the
specification). It keeps the comments, by line, so that the parser can carry
them into the generated code."""

# Messages are formatted with `%`, as in the other files of the generators.
# pylint: disable=consider-using-f-string

from widl.diagnostics import Pos, SyntaxFailure

IDENT = 'identifier'
NUMBER = 'number'
STRING = 'string'
PUNCT = 'punctuation'
INCLUDE = '#include'
EOF = 'end of file'
# What the lexer can't read. The parser reports it when it gets there, so
# that an earlier syntax error is reported first.
ERROR = 'error'

_PUNCT2 = ('::', '<<')
_PUNCT1 = '{}();,=*|+-:'


class Token:
  """One token of a file, with its place and the comments around it."""

  def __init__(self, kind, text, pos, failure=None):
    self.kind = kind
    self.text = text  # For a string: its content, without the quotes.
    self.pos = pos
    self.failure = failure  # For ERROR: the SyntaxFailure.

  def __repr__(self):
    return '%s %r' % (self.kind, self.text)

  def describe(self):
    if self.kind == EOF:
      return 'the end of the file'
    if self.kind == STRING:
      return 'the string "%s"' % self.text
    return "'%s'" % self.text


def _is_ident_start(c):
  return c.isascii() and (c.isalpha() or c == '_')


def _is_ident_char(c):
  return c.isascii() and (c.isalnum() or c == '_')


class Lexer:
  """Reads the tokens of one source.

    After `tokens()`:
      own_line_comments: line -> text, for a comment that is alone on its line
      trailing_comments: line -> text, for a comment after a token
    The text of a comment is what follows `//`, without one leading space.
    """

  def __init__(self, source):
    self.source = source
    self.own_line_comments = {}
    self.trailing_comments = {}

  def _fail(self, line, col, rule, message, length=1):
    # pylint: disable=too-many-positional-arguments
    raise SyntaxFailure(Pos(self.source, line, col, length), rule, message)

  def tokens(self):
    """The tokens of the source. The last one is EOF, or ERROR at the
        first place that the lexer can't read."""
    out = []
    lines = self.source.lines
    try:
      for index, text in enumerate(lines):
        self._line(index + 1, text, out)
    except SyntaxFailure as failure:
      out.append(Token(ERROR, '', failure.diagnostic.pos, failure))
      return out
    out.append(Token(EOF, '', Pos(self.source, len(lines), len(lines[-1]) + 1)))
    return out

  def _check_comment(self, line, col, comment):
    """A comment goes into generated code: it has no control character."""
    for offset, c in enumerate(comment):
      if (c < ' ' and c != '\t') or c == '\x7f':
        self._fail(
            line, col + offset, 'R4.1',
            'an IDL file is text: it has no control '
            'character other than a tab')

  def _line(self, line, text, out):
    i = 0
    n = len(text)
    seen_token = False
    while i < n:
      c = text[i]
      col = i + 1
      if c in ' \t':
        i += 1
        continue
      if text.startswith('//', i):
        self._check_comment(line, col + 2, text[i + 2:])
        comment = text[i + 2:].rstrip()
        if comment.startswith(' '):
          comment = comment[1:]
        if seen_token:
          self.trailing_comments[line] = comment
        else:
          self.own_line_comments[line] = comment
        return
      if text.startswith('/*', i):
        self._fail(
            line, col, 'R4.19', "a comment starts with '//': block comments "
            "can't be used", 2)
      if not c.isascii():
        self._fail(
            line, col, 'R4.1', 'outside comments, an IDL file contains only '
            'ASCII characters')
      seen_token = True
      pos = Pos(self.source, line, col)
      if c == '#':
        j = i + 1
        while j < n and _is_ident_char(text[j]):
          j += 1
        word = text[i:j]
        if word != '#include':
          self._fail(line, col, 'R4.7',
                     "the only preprocessor line is '#include'", j - i)
        pos.length = j - i
        out.append(Token(INCLUDE, word, pos))
        i = j
        continue
      if c == '"':
        j = i + 1
        while j < n and text[j] != '"':
          if text[j] == '\\' or not ' ' <= text[j] <= '~':
            self._fail(
                line, j + 1, 'R6.18', 'a string literal contains printable '
                'ASCII characters, and has no escape '
                'sequences')
          j += 1
        if j >= n:
          self._fail(line, col, 'R6.18',
                     'this string literal has no closing quote')
        pos.length = j + 1 - i
        out.append(Token(STRING, text[i + 1:j], pos))
        i = j + 1
        continue
      if c.isascii() and c.isdigit():
        j = i
        while j < n and text[j].isascii() and text[j].isdigit():
          j += 1
        has_fraction = (
            j + 1 < n and text[j] == '.' and text[j + 1].isascii() and
            text[j + 1].isdigit())
        if has_fraction:
          j += 1
          while j < n and text[j].isascii() and text[j].isdigit():
            j += 1
        if j < n and (_is_ident_char(text[j]) or text[j] == '.'):
          if has_fraction or text[j] == '.':
            self._fail(
                line, col, 'R6.17', 'a number is written in decimal, with an '
                'optional fraction, and no exponent or '
                'suffix', j + 1 - i)
          self._fail(
              line, col, 'R6.14', 'an integer literal is written in decimal, '
              'with no suffix; there are no hexadecimal '
              'literals', j + 1 - i)
        pos.length = j - i
        out.append(Token(NUMBER, text[i:j], pos))
        i = j
        continue
      if _is_ident_start(c):
        j = i
        while j < n and _is_ident_char(text[j]):
          j += 1
        pos.length = j - i
        out.append(Token(IDENT, text[i:j], pos))
        i = j
        continue
      if text[i:i + 2] in _PUNCT2:
        pos.length = 2
        out.append(Token(PUNCT, text[i:i + 2], pos))
        i += 2
        continue
      if c in _PUNCT1:
        out.append(Token(PUNCT, c, pos))
        i += 1
        continue
      if c == '<':
        self._fail(
            line, col, 'R4.15', "'<' is not used in the IDL; an include names "
            'its file in double quotes')
      if c == '[':
        self._fail(
            line, col, 'R8.1', "'[' is not used in the IDL; an array is "
            'written ARRAY(T) or ARRAY(T, N)')
      if text.startswith('...', i):
        self._fail(line, col, 'R7.6',
                   'a function has no variable number of arguments', 3)
      if c == '.' and i + 1 < n and text[i + 1].isdigit():
        self._fail(line, col, 'R6.17', "a number has a digit before the '.'")
      if (c < ' ' and c != '\t') or c == '\x7f':
        self._fail(
            line, col, 'R4.1', 'an IDL file is text: it has no control '
            'character other than a tab')
      self._fail(line, col, None,
                 "the character '%s' is not used in the IDL" % c)
