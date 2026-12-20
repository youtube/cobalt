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
"""The parser of the IDL: the tokens of a file as a tree (Appendix A of the
specification). It checks the syntax only. `widl.analyzer` checks the rest."""

# Messages are formatted with `%`, as in the other files of the generators.
# pylint: disable=consider-using-f-string

import re

from widl import lexer
from widl.diagnostics import SyntaxFailure

_LOWER_NAME = re.compile(r'[a-z][a-z0-9]*(_[a-z0-9]+)*\Z')
_UPPER_NAME = re.compile(r'[A-Z][A-Z0-9]*(_[A-Z0-9]+)*\Z')
# One or more words with nothing between them, each an upper-case letter and
# then lower-case letters and digits: `VideoCodec`, not `HTTPServer` (R5.2).
_CAMEL_NAME = re.compile(r'([A-Z][a-z0-9]+)+\Z')

# The built-in names (4.6 of the specification).
NUMBER_TYPES = ('int32_t', 'uint32_t', 'int64_t', 'uint64_t', 'float', 'double')
BUILTIN_TYPES = NUMBER_TYPES + ('uint8_t', 'bool', 'string', 'void')
BUILTIN_NAMES = BUILTIN_TYPES + ('ARRAY', 'OPTIONAL', 'MODULE_IMPORT',
                                 'MODULE_EXPORT', 'interface', 'typedef',
                                 'struct', 'enum', 'const')

# The levels of parentheses, of arrays and of optional types that the
# generator accepts.
MAX_DEPTH = 64


def name_error(name, form, what):
  """Why `name` can't be the declared name of `what`, or None. `form` is
    'lower', 'upper' or 'camel' (5.1 of the specification)."""
  if name in BUILTIN_NAMES:
    return "'%s' is a built-in name: it can't be the name of %s" % (name, what)
  if form == 'camel':
    if _CAMEL_NAME.match(name):
      return None
    message = ("'%s' is not a CamelCase name: the name of %s consists of "
               'words with nothing between them, each an upper-case letter '
               'followed by lower-case letters and digits' % (name, what))
    if _LOWER_NAME.match(name):
      suggestion = ''.join(word.capitalize() for word in name.split('_'))
      if _CAMEL_NAME.match(suggestion):
        message += ", such as '%s'" % suggestion
    return message
  pattern = _LOWER_NAME if form == 'lower' else _UPPER_NAME
  if not pattern.match(name):
    return ("'%s' is not %s-case name: the name of %s consists of "
            '%s-case letters and digits, in words joined by single '
            'underscores, and starts with a letter' %
            (name, 'a lower' if form == 'lower' else 'an upper', what, form))
  return None


# ---- The tree ----


class Node:
  """A node of the tree. `pos` is where it starts in its source."""

  def __init__(self, pos, **fields):
    self.pos = pos
    self.__dict__.update(fields)


class File(Node):  # source, includes, interfaces
  pass


class Include(Node):  # path
  pass


class Interface(Node):  # name, decls, doc
  pass


class Const(Node):  # type_parts, type_pos, name, name_pos, expr, doc, trailing
  pass


class Enum(Node):  # name, name_pos, enumerators, doc
  pass


class Enumerator(Node):  # name, expr, doc, trailing
  pass


class Struct(Node):  # name, name_pos, fields, doc
  pass


class Field(Node):  # type, stars, name, name_pos, doc, trailing
  pass


class Typedef(Node):  # type, stars, name, name_pos, doc, trailing
  pass


class CallbackType(Node):  # result, name, name_pos, params, doc, text
  pass


class Function(Node):  # is_import, result, name, name_pos, params, doc, text
  pass


class Param(Node):  # type, stars, name, name_pos
  pass


class TypeRef(Node):
  """A type as it is written. One of:
      name:     `parts` is ['handle'] or ['player', 'handle']
      array:    `element` is a TypeRef, `size` an expression or None
      optional: `optional` is a TypeRef, the type in `OPTIONAL(...)`
    """

  def __init__(self, pos, parts=None, element=None, size=None, optional=None):
    # pylint: disable=too-many-positional-arguments
    super().__init__(
        pos, parts=parts, element=element, size=size, optional=optional)

  @property
  def is_array(self):
    return self.element is not None

  @property
  def is_optional(self):
    return self.optional is not None

  def is_builtin(self, name):
    return self.parts == [name]


class Number(Node):  # text
  pass


class String(Node):  # text
  pass


class NameRef(Node):  # parts
  pass


class Unary(Node):  # op, operand
  pass


class Binary(Node):  # op, left, right
  pass


# ---- The parser ----


class Parser:
  """A recursive-descent parser for one file, by the grammar of the IDL."""

  def __init__(self, source, reporter):
    self.source = source
    self.reporter = reporter
    self.lexer = lexer.Lexer(source)
    self.tokens = self.lexer.tokens()
    self.index = 0
    # Of the parentheses, the arrays and the optional types that are open.
    self.depth = 0

  # -- Tokens --

  @property
  def token(self):
    token = self.tokens[self.index]
    if token.kind == lexer.ERROR:
      raise token.failure
    return token

  def _advance(self):
    token = self.tokens[self.index]
    if token.kind != lexer.EOF:
      self.index += 1
    return token

  def _fail(self, rule, message, token=None):
    raise SyntaxFailure((token or self.token).pos, rule, message)

  def _at(self, text):
    token = self.token
    return token.kind in (lexer.PUNCT, lexer.IDENT) and token.text == text

  def _accept(self, text):
    if self._at(text):
      return self._advance()
    return None

  def _expect(self, text, rule=None, where=''):
    if not self._at(text):
      self._fail(
          rule,
          "expected '%s'%s, found %s" % (text, where, self.token.describe()))
    return self._advance()

  def _name(self, what):
    """A declared name. Its form is checked later (`name_error`), so that
        a wrong name gives up its declaration, and not the run."""
    token = self.token
    if token.kind != lexer.IDENT:
      self._fail(None,
                 'expected the name of %s, found %s' % (what, token.describe()))
    self._advance()
    return token

  def _enter(self, token):
    """One more level of parentheses, of arrays or of optional types."""
    self.depth += 1
    if self.depth > MAX_DEPTH:
      self._fail(
          'G5.7', 'more than %d levels of parentheses, arrays and '
          'optional types' % MAX_DEPTH, token)

  def _doc(self, line):
    """The comment lines right above `line`, with no blank line between."""
    lines = []
    line -= 1
    while line in self.lexer.own_line_comments:
      lines.append(self.lexer.own_line_comments[line])
      line -= 1
    lines.reverse()
    return lines

  def _trailing(self):
    """The comment after the token that was read last, on its line."""
    line = self.tokens[self.index - 1].pos.line
    following = self.tokens[self.index]
    if (following.kind not in (lexer.EOF, lexer.ERROR) and
        following.pos.line == line):
      return None
    return self.lexer.trailing_comments.get(line)

  def _text(self, first, last):
    """The tokens from index `first` to `last`, as one line of IDL."""
    out = []
    for token in self.tokens[first:last + 1]:
      text = ('"%s"' % token.text if token.kind == lexer.STRING else token.text)
      glue_left = text in (')', ',', ';', '*', '::', '(')
      if out and not glue_left and out[-1] not in ('(', '::'):
        out.append(' ')
      out.append(text)
    return ''.join(out)

  # -- Files and interfaces --

  def parse_file(self):
    includes = []
    interfaces = []
    while self.token.kind != lexer.EOF:
      token = self.token
      if token.kind == lexer.INCLUDE:
        if interfaces:
          self._fail('R4.6', 'every include comes before the '
                     'first interface block')
        includes.append(self._include())
      elif self._at('interface'):
        interfaces.append(self._interface())
      else:
        self._fail(
            'R4.5', 'outside an interface block, a file '
            'contains only includes and comments; found %s' % token.describe())
    if not interfaces:
      self._fail('R4.3', 'a file has one or more interface blocks')
    return File(
        self.tokens[0].pos,
        source=self.source,
        includes=includes,
        interfaces=interfaces)

  def _include(self):
    start = self._advance()
    token = self.tokens[self.index]
    if token.kind == lexer.ERROR and token.pos.line == start.pos.line:
      raise token.failure
    if token.pos.line != start.pos.line:
      self._fail('R4.15', 'an include names an IDL file, in double '
                 'quotes', start)
    if token.kind != lexer.STRING:
      self._fail('R4.15', 'an include names an IDL file, in double '
                 'quotes')
    self._advance()
    if not token.text.endswith('.widl'):
      self._fail('R4.15', 'an include names an IDL file, with the '
                 "'.widl' extension", token)
    following = self.tokens[self.index]
    if (following.kind != lexer.EOF and following.pos.line == start.pos.line):
      self._fail('R4.15', 'an include ends at the end of its line')
    return Include(token.pos, path=token.text)

  def _interface(self):
    start = self._advance()
    name = self._name('an interface')
    self._expect('{', 'R4.8')
    decls = []
    while not self._at('}'):
      if self.token.kind == lexer.EOF:
        self._fail('R4.8', "the interface '%s' has no closing '}'" % name.text)
      decls.append(self._declaration())
    self._advance()
    if self._at(';'):
      self._fail('R4.8', "there is no ';' after the closing brace of "
                 'an interface')
    return Interface(
        start.pos,
        name=name.text,
        name_pos=name.pos,
        decls=decls,
        doc=self._doc(start.pos.line))

  def _declaration(self):
    token = self.token
    if token.kind == lexer.INCLUDE:
      self._fail('R4.6', 'every include comes before the first '
                 'interface block')
    if self._at('const'):
      return self._const()
    if self._at('enum'):
      return self._enum()
    if self._at('struct'):
      return self._struct()
    if self._at('typedef'):
      return self._typedef()
    if self._at('MODULE_IMPORT') or self._at('MODULE_EXPORT'):
      return self._function()
    if self._at('interface'):
      self._fail(
          'R4.3', "an interface block can't be inside another: "
          "the block before it has no closing '}'")
    self._fail(
        'R4.4', 'expected a declaration: a constant, an enum, a '
        'struct, a typedef, a callback type, an import or an '
        'export; found %s. A function starts with MODULE_IMPORT '
        'or MODULE_EXPORT (R7.1, R7.7)' % token.describe())

  # -- Declarations --

  def _const(self):
    start = self._advance()
    doc = self._doc(start.pos.line)
    type_token = self.token
    if type_token.kind != lexer.IDENT:
      self._fail(
          'R6.12',
          'expected the type of the constant, found %s' % type_token.describe())
    self._advance()
    # A built-in type, or the name of a typedef, which can have a qualifier.
    type_parts = [type_token.text]
    if self._accept('::'):
      second = self.token
      if second.kind != lexer.IDENT:
        self._fail('R5.10', "expected a name after '::'")
      self._advance()
      type_parts.append(second.text)
      if second.pos.line == type_token.pos.line:
        type_token.pos.length = (
            second.pos.col + second.pos.length - type_token.pos.col)
    name = self._name('a constant')
    self._expect('=', 'R6.12')
    if self.token.kind == lexer.STRING:
      token = self._advance()
      expr = String(token.pos, text=token.text)
    else:
      expr = self._expr()
    self._expect(';', 'R6.12')
    return Const(
        start.pos,
        type_parts=type_parts,
        type_pos=type_token.pos,
        name=name.text,
        name_pos=name.pos,
        expr=expr,
        doc=doc,
        trailing=self._trailing())

  def _enum(self):
    start = self._advance()
    doc = self._doc(start.pos.line)
    name = self._name('an enum')
    self._expect('{', 'R6.5')
    enumerators = []
    while not self._at('}'):
      first = self.token
      enumerator_doc = self._doc(first.pos.line)
      enumerator = self._name('an enumerator')
      if not self._at('='):
        self._fail('R6.7', 'every enumerator has an explicit value')
      self._advance()
      expr = self._expr()
      has_comma = self._accept(',') is not None
      enumerators.append(
          Enumerator(
              enumerator.pos,
              name=enumerator.text,
              expr=expr,
              doc=enumerator_doc,
              trailing=self._trailing()))
      if not has_comma and not self._at('}'):
        self._fail(
            'R6.5', "expected ',' or '}' after an enumerator, "
            'found %s' % self.token.describe())
    close = self._advance()
    if not enumerators:
      self.reporter.error(close.pos, 'R6.6',
                          'an enum has at least one enumerator')
    self._expect(';', 'R6.5', ' after an enum')
    return Enum(
        start.pos,
        name=name.text,
        name_pos=name.pos,
        enumerators=enumerators,
        doc=doc)

  def _struct(self):
    start = self._advance()
    doc = self._doc(start.pos.line)
    name = self._name('a struct')
    self._expect('{', 'R6.29')
    fields = []
    while not self._at('}'):
      first = self.token
      if first.kind == lexer.EOF:
        self._fail('R6.29', "the struct '%s' has no closing '}'" % name.text)
      if first.text in ('struct', 'enum', 'union'):
        self._fail(
            'R6.32', "a struct's body contains only fields: "
            'declare a struct or an enum first, on its own, '
            'and then name it')
      field_doc = self._doc(first.pos.line)
      type_ref, stars = self._type()
      field = self._name('a field')
      if self._at(':'):
        self._fail('R8.1', 'bit-fields are not part of the IDL')
      self._expect(';', 'R6.32', ' after a field')
      fields.append(
          Field(
              first.pos,
              type=type_ref,
              stars=stars,
              name=field.text,
              name_pos=field.pos,
              doc=field_doc,
              trailing=self._trailing()))
    close = self._advance()
    if not fields:
      self.reporter.error(close.pos, 'R6.30', 'a struct has at least one field')
    self._expect(';', 'R6.29', ' after a struct')
    return Struct(
        start.pos, name=name.text, name_pos=name.pos, fields=fields, doc=doc)

  def _typedef(self):
    first = self.index
    start = self._advance()
    doc = self._doc(start.pos.line)
    type_ref, stars = self._type()
    if self._at('('):
      self._fail(
          'R8.1', 'function pointers are not part of the IDL: '
          'a callback type is declared as '
          "'typedef <result> <name>(<parameters>);'")
    name = self._name('a typedef or a callback type')
    if self._at('('):
      params = self._params('a callback type', 'R6.45')
      self._expect(';', 'R6.45', ' after a callback type')
      return CallbackType(
          start.pos,
          result=type_ref,
          result_stars=stars,
          name=name.text,
          name_pos=name.pos,
          params=params,
          doc=doc,
          text=self._text(first, self.index - 1))
    self._expect(';', 'R6.41', ' after a typedef')
    return Typedef(
        start.pos,
        type=type_ref,
        stars=stars,
        name=name.text,
        name_pos=name.pos,
        doc=doc,
        trailing=self._trailing())

  def _function(self):
    first = self.index
    start = self._advance()
    doc = self._doc(start.pos.line)
    is_import = start.text == 'MODULE_IMPORT'
    type_ref, stars = self._type()
    name = self._name('an import' if is_import else 'an export')
    if not self._at('('):
      self._fail(
          'R7.1' if is_import else 'R7.7',
          "expected '(' after the name of a function, found %s" %
          self.token.describe())
    params = self._params('an import' if is_import else 'an export',
                          'R7.3' if is_import else 'R7.9')
    if self._at('{'):
      self._fail('R8.1', 'function bodies are not part of the IDL')
    self._expect(';', 'R7.1' if is_import else 'R7.7', ' after a function')
    return Function(
        start.pos,
        is_import=is_import,
        result=type_ref,
        result_stars=stars,
        name=name.text,
        name_pos=name.pos,
        params=params,
        doc=doc,
        text=self._text(first, self.index - 1))

  def _params(self, what, void_rule):
    self._expect('(')
    params = []
    if self._at('void') and self.tokens[self.index + 1].text == ')':
      self._fail(
          void_rule, 'a function with no parameters is declared '
          "with empty parentheses, '()': '(void)' can't be used")
    while not self._at(')'):
      first = self.token
      type_ref, stars = self._type()
      name = self._name('a parameter')
      if self._at('='):
        self._fail('R7.6', "a parameter can't have a default value")
      params.append(
          Param(
              first.pos,
              type=type_ref,
              stars=stars,
              name=name.text,
              name_pos=name.pos))
      if not self._accept(','):
        if not self._at(')'):
          self._fail(
              None, "expected ',' or ')' after a parameter "
              'of %s, found %s' % (what, self.token.describe()))
      elif self._at(')'):
        self._fail(None, "expected a parameter after ','")
    self._advance()
    return params

  # -- Types --

  def _type(self):
    """A type, and the number of `*` after it."""
    token = self.token
    if token.kind != lexer.IDENT:
      self._fail(None, 'expected a type, found %s' % token.describe())
    if token.text in ('const', 'static', 'extern', 'volatile', 'inline'):
      self._fail(
          'R7.6' if token.text == 'const' else 'R8.1',
          "'%s' can't be used here: it is not part of a type" % token.text)
    if token.text in ('struct', 'enum'):
      self._fail(
          'R6.29' if token.text == 'struct' else 'R6.5',
          'a %s is used as a type by its name alone: the IDL '
          "does not write '%s' before it" % (token.text, token.text))
    if token.text in ('unsigned', 'signed', 'union'):
      self._fail('R6.2' if token.text != 'union' else 'R8.1',
                 "'%s' is not part of the IDL" % token.text)
    self._advance()
    if token.text == 'ARRAY':
      self._expect('(', 'R6.20')
      self._enter(token)
      element, stars = self._type()
      if stars:
        self._fail('R6.36', "the element type of an array can't "
                   "have a '*'")
      size = None
      if self._accept(','):
        size = self._expr()
      self._expect(')', 'R6.20')
      self.depth -= 1
      type_ref = TypeRef(token.pos, element=element, size=size)
    elif token.text == 'OPTIONAL':
      self._expect('(', 'R6.49')
      self._enter(token)
      inner, stars = self._type()
      if stars:
        self._fail('R6.36', "the type in 'OPTIONAL(...)' can't have a '*'")
      self._expect(')', 'R6.49')
      self.depth -= 1
      type_ref = TypeRef(token.pos, optional=inner)
    else:
      parts = [token.text]
      if self._accept('::'):
        second = self.token
        if second.kind != lexer.IDENT:
          self._fail('R5.10', "expected a name after '::'")
        self._advance()
        parts.append(second.text)
      last = self.tokens[self.index - 1]
      if last.pos.line == token.pos.line:
        token.pos.length = last.pos.col + last.pos.length - token.pos.col
      type_ref = TypeRef(token.pos, parts=parts)
    stars = 0
    while self._accept('*'):
      stars += 1
    return type_ref, stars

  # -- Constant expressions --
  # One grammar for integer and float expressions. `widl.analyzer` checks
  # that a float expression has no '<<' and no '|' (R6.13).

  def _expr(self):
    left = self._shift()
    while self._at('|'):
      op = self._advance()
      left = Binary(op.pos, op='|', left=left, right=self._shift())
    return left

  def _shift(self):
    left = self._add()
    while self._at('<<'):
      op = self._advance()
      left = Binary(op.pos, op='<<', left=left, right=self._add())
    return left

  def _add(self):
    left = self._mul()
    while self._at('+') or self._at('-'):
      op = self._advance()
      left = Binary(op.pos, op=op.text, left=left, right=self._mul())
    return left

  def _mul(self):
    left = self._unary()
    while self._at('*'):
      op = self._advance()
      left = Binary(op.pos, op='*', left=left, right=self._unary())
    return left

  def _unary(self):
    if self._at('-'):
      op = self._advance()
      return Unary(op.pos, op='-', operand=self._primary())
    return self._primary()

  def _primary(self):
    token = self.token
    if token.kind == lexer.NUMBER:
      self._advance()
      return Number(token.pos, text=token.text)
    if self._at('('):
      self._enter(self._advance())
      inner = self._expr()
      self.depth -= 1
      self._expect(')')
      return inner
    if token.kind == lexer.IDENT:
      self._advance()
      parts = [token.text]
      while self._accept('::'):
        part = self.token
        if part.kind != lexer.IDENT:
          self._fail('R5.10', "expected a name after '::'")
        self._advance()
        parts.append(part.text)
      if len(parts) > 3:
        self._fail(
            'R5.12', 'a name has at most an interface, an '
            'enum and an enumerator', token)
      last = self.tokens[self.index - 1]
      if last.pos.line == token.pos.line:
        token.pos.length = last.pos.col + last.pos.length - token.pos.col
      return NameRef(token.pos, parts=parts)
    if token.kind == lexer.STRING:
      self._fail(
          'R6.13', 'a string literal can only be the whole '
          'value of a string constant')
    if self._at('-'):
      self._fail(
          'R6.13', "a '-' applies to a number, a name or an "
          'expression in parentheses')
    self._fail('R6.13',
               'expected a constant expression, found %s' % token.describe())


def parse(source, reporter):
  """Parses one source. Raises SyntaxFailure at the first syntax error."""
  return Parser(source, reporter).parse_file()
