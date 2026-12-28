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
"""The analyzer of the IDL: reads a set of IDL files, checks every rule of
cobalt_wasm_idl_spec.md, and builds the resolved model.

A syntax error stops the run at once. A declaration that breaks a rule is
reported and given up, and the check goes on with the next declaration, so
that one run reports every rule that is broken. A declaration that uses one
that was given up is given up too, without a message of its own.
"""

# Messages are formatted with `%`, as in the other files of the generators.
# pylint: disable=consider-using-f-string

import math
import os
import re
import struct
import sys

from widl import model as m
from widl import parser as p
from widl.diagnostics import DeclFailure, Source, SyntaxFailure

# C types that an author might try (R6.2).
_C_TYPES = ('char', 'short', 'int', 'long', 'size_t', 'int8_t', 'int16_t',
            'uint16_t', 'ssize_t', 'intptr_t', 'uintptr_t')

# Names that a field or a parameter can't have (R5.15).
_CPP_KEYWORDS = frozenset("""
alignas alignof and and_eq asm auto bitand bitor bool break case catch char
char8_t char16_t char32_t class compl concept const consteval constexpr
constinit const_cast continue co_await co_return co_yield decltype default
delete do double dynamic_cast else enum explicit export extern false float for
friend goto if inline int long mutable namespace new noexcept not not_eq
nullptr operator or or_eq private protected public register reinterpret_cast
requires return short signed sizeof static static_assert static_cast struct
switch template this thread_local throw true try typedef typeid typename union
unsigned using virtual void volatile wchar_t while xor xor_eq
""".split())
_RUST_KEYWORDS = frozenset("""
as break const continue crate else enum extern false fn for if impl in let
loop match mod move mut pub ref return self static struct super trait true
type unsafe use where while async await dyn abstract become box do final gen
macro override priv typeof unsized virtual yield try
""".split())
# Names that a field or a parameter can't have in C++, though they are no
# keywords (R5.15).
_CPP_TAKEN = {
    'size_t': 'a type that the generated code uses',
    'errno': 'a macro of the C library',
    'stdin': 'a macro of the C library',
    'stdout': 'a macro of the C library',
    'stderr': 'a macro of the C library',
    'linux': 'a macro that some compilers define',
    'unix': 'a macro that some compilers define',
}
# Names that the generated C++ uses (R5.16).
_RESERVED_PARAMS = ('env', 'base', 'std', 'host', 'raw', 'cobalt')

# The modules of the Rust support code (cobalt_wasm_idl_spec.md).
DEFAULT_SUPPORT_MODULES = ('callbacks', 'payload', 'wire')

_RUN_FUNCTION = re.compile(r'run_([vijfd][ijfd]*)\Z')

# An integer constant expression is computed exactly (R6.15), whatever its
# size: Python's limit on the digits of a number that is read or printed does
# not apply.
if hasattr(sys, 'set_int_max_str_digits'):
  sys.set_int_max_str_digits(0)


def _number(value):
  """A number for a message: its digits, unless they are very many."""
  text = str(value)
  if len(text) <= 40:
    return text
  return 'a number of %d digits' % len(text.lstrip('-'))


class Analyzer:
  """Checks the parsed files, and builds the model that the emitters read."""

  def __init__(self, reporter):
    self.reporter = reporter
    self.model = m.Model()
    self._order = 0
    self._struct_name = None  # the struct whose body is being checked
    self._enum_name = None  # the enum whose body is being checked

  # ---- Files ----

  def load(self, paths, include_root):
    """Reads and parses the files. Returns False if one can't be used."""
    files = {}
    ok = True
    for path in paths:
      real = os.path.realpath(path)
      if real in files:
        continue
      if not path.endswith('.widl'):
        self.reporter.error(
            None, 'R4.1', "'%s': an IDL file has the extension '.widl'" % path)
        ok = False
        continue
      try:
        with open(path, 'rb') as f:
          text = f.read().decode('utf-8')
      except OSError as e:
        self.reporter.error(None, None,
                            "can't read '%s': %s" % (path, e.strerror))
        ok = False
        continue
      except UnicodeDecodeError:
        self.reporter.error(None, 'R4.1',
                            "'%s': an IDL file is UTF-8 text" % path)
        ok = False
        continue
      file = m.File(real, path, Source(path, text))
      files[real] = file
      file.tree = p.parse(file.source, self.reporter)
    if not ok:
      return False
    for file in files.values():
      for include in file.tree.includes:
        real = os.path.realpath(os.path.join(include_root, include.path))
        if real == file.path:
          self.reporter.error(include.pos, 'R4.17',
                              "a file can't include itself")
          ok = False
        elif real not in files:
          self.reporter.error(
              include.pos, None,
              "'%s' is included, but is not in the list of IDL "
              'files given to the generator' % include.path)
          ok = False
        else:
          file.includes.append((files[real], include))
    if not ok:
      return False
    # The order in which the files are processed: the order in which they
    # are given, each after the files that it includes.
    state = {}

    def visit(first):
      # Depth first, with a stack of its own: a chain of includes can
      # be long.
      stack = [(first, iter(first.includes))]
      state[first.path] = 'open'
      first.visible = {first.path}
      while stack:
        file, includes = stack[-1]
        for included, include in includes:
          if state.get(included.path) == 'open':
            self.reporter.error(
                include.pos, 'R4.17',
                "a file can't include itself, directly or "
                "indirectly: '%s' includes '%s'" % (included.name, file.name))
            return False
          if included.path not in state:
            state[included.path] = 'open'
            included.visible = {included.path}
            stack.append((included, iter(included.includes)))
            break
        else:
          stack.pop()
          for included, _ in file.includes:
            file.visible |= included.visible
          state[file.path] = 'done'
          self.model.files.append(file)
      return True

    for file in files.values():
      if file.path not in state and not visit(file):
        return False
    return True

  # ---- Names ----

  def _find_interface(self, name, pos, interface):
    target = self.model.interface(name)
    if target is None or target.file.path not in interface.file.visible:
      raise DeclFailure(
          pos, 'R5.10',
          "the interface '%s' is not declared earlier in this file or "
          'in an included file' % name)
    return target

  def _runtime_for(self, interface):
    """`runtime`, if `interface` can use its names (R4.23)."""
    runtime = self.model.runtime
    if (runtime is None or runtime is interface or
        runtime.file.path not in interface.file.visible):
      return None
    return runtime

  def _lookup(self, parts, pos, interface):
    """The declaration that a name refers to."""
    if len(parts) == 2:
      qualifier, name = parts
      if qualifier in (interface.name, 'runtime'):
        raise DeclFailure(
            pos, 'R5.11', "a name of the current interface or of 'runtime' is "
            "written without a qualifier: '%s'" % name)
      target = self._find_interface(qualifier, pos, interface)
      decl = target.symbols.get(name)
      if decl is None:
        raise DeclFailure(
            pos, 'R5.10',
            "the interface '%s' declares no '%s'" % (qualifier, name))
    else:
      name = parts[0]
      if name == self._struct_name:
        raise DeclFailure(pos, 'R6.33', "a struct can't refer to itself")
      decl = interface.symbols.get(name)
      runtime = self._runtime_for(interface)
      if decl is None and runtime is not None:
        decl = runtime.symbols.get(name)
      if decl is None:
        if name in _C_TYPES:
          raise DeclFailure(
              pos, 'R6.2', "'%s' is not a type of the IDL: the number types "
              'are %s' % (name, ', '.join(p.NUMBER_TYPES)))
        if (self.model.runtime is not None and runtime is None and
            interface is not self.model.runtime and
            name in self.model.runtime.symbols):
          raise DeclFailure(
              pos, 'R4.23',
              "'%s' is declared in 'runtime': a file that uses it "
              "includes the file that declares 'runtime'" % name)
        raise DeclFailure(
            pos, 'R4.13',
            "'%s' is not declared: a name is declared before it is "
            'used' % name)
    if decl.broken:
      raise DeclFailure()
    return decl

  @staticmethod
  def _check_name(name, pos, form, what, rule='R5.3'):
    """The form of a declared name."""
    message = p.name_error(name, form, what)
    if message is not None:
      # Nothing else can be given a built-in name: R5.15 for a field or a
      # parameter, and R5.20 for every other name.
      if name in p.BUILTIN_NAMES:
        rule = ('R5.15' if what in ('a field', 'a parameter') else 'R5.20')
      raise DeclFailure(pos, rule, message)

  def _check_member_name(self, name, pos, what):
    self._check_name(name, pos, 'lower', what)
    if name in _CPP_KEYWORDS:
      raise DeclFailure(
          pos, 'R5.15', "'%s' is a C++ keyword: it can't be the name "
          'of %s' % (name, what))
    if name in _RUST_KEYWORDS:
      raise DeclFailure(
          pos, 'R5.15', "'%s' is a Rust keyword: it can't be the name "
          'of %s' % (name, what))
    if name in _CPP_TAKEN:
      raise DeclFailure(
          pos, 'R5.15', "'%s' can't be the name of %s: in C++ it is %s" %
          (name, what, _CPP_TAKEN[name]))

  # ---- Types ----

  def _type(self, ref, interface, element_of=None):
    """Resolves a type as it is written. `element_of` is 'fixed' or 'var'
        for the element type of an array, and 'optional' for the type in an
        `OPTIONAL(...)`."""
    if ref.is_optional:
      if element_of in ('fixed', 'var'):
        raise DeclFailure(
            ref.pos, 'R6.21', "the element of an array can't be an optional "
            'type')
      inner = self._type(ref.optional, interface, 'optional')
      if not (m.is_struct(inner) or m.is_fixed_array(inner)):
        if m.is_string(inner) or m.is_var_array(inner):
          hint = (': a string or a variable-length array that is empty says '
                  'that there is none')
        else:
          hint = ''
        raise DeclFailure(
            ref.optional.pos, 'R6.50',
            "the type in 'OPTIONAL(...)' is a struct or a fixed-size array" +
            hint)
      return m.Optional(inner)
    if ref.is_array:
      if ref.element.is_array:
        self.reporter.warning(
            ref.element.pos, 'R6.43',
            'an array that is the element of another array should '
            'be given a name with a typedef')
      if ref.size is None:
        element = self._type(ref.element, interface, 'var')
        if m.is_callback(element) or m.is_void(element):
          raise DeclFailure(
              ref.element.pos, 'R6.21',
              "the element of an array can't be a callback type "
              'or void')
        return m.VarArray(element)
      count = self._int_expr(ref.size, interface)
      if count < 1:
        raise DeclFailure(
            ref.size.pos, 'R6.22', 'the size of a fixed-size array is at '
            'least 1; this one is %s' % _number(count))
      element = self._type(ref.element, interface, 'fixed')
      if (m.is_callback(element) or m.is_void(element) or
          m.is_indirect(element)):
        raise DeclFailure(
            ref.element.pos, 'R6.21',
            'the elements of a fixed-size array are stored inline: '
            "they can't be strings, variable-length arrays, "
            'optional types, indirect structs, callback types or void')
      array = m.FixedArray(element, count)
      if m.size_align(array)[0] >= 2**32:
        raise DeclFailure(
            ref.pos, 'R6.48', 'the size of a fixed-size array is less '
            'than 2^32 bytes')
      return array
    if len(ref.parts) == 1 and ref.parts[0] in p.BUILTIN_TYPES:
      name = ref.parts[0]
      if name == 'uint8_t' and element_of is None:
        raise DeclFailure(
            ref.pos, 'R6.1', "'uint8_t' is used only as the element type of an "
            'array')
      return m.Prim(name)
    decl = self._lookup(ref.parts, ref.pos, interface)
    if decl.kind == 'enum':
      return m.EnumType(decl)
    if decl.kind == 'struct':
      return m.StructType(decl)
    if decl.kind == 'typedef':
      return m.Alias(decl)
    if decl.kind == 'callback type':
      return m.CallbackRef(decl)
    raise DeclFailure(
        ref.pos, 'R4.13',
        "'%s' is %s, not a type" % ('::'.join(ref.parts), _a(decl.kind)))

  def _result(self, ref, stars, interface, rule):
    if stars:
      raise DeclFailure(ref.pos, 'R6.36', "a result can't have a '*'")
    if ref.is_builtin('void'):
      return None
    result = self._type(ref, interface)
    if not m.is_scalar(result):
      raise DeclFailure(
          ref.pos, rule,
          'a result is void or a scalar type: an integer type, a '
          'float type, bool or an enum')
    return result

  def _params(self, node, interface, kind):
    """The parameters of an import ('import'), an export ('export') or
        a callback type ('callback')."""
    params = []
    names = set()
    for param in node.params:
      self._check_name(param.name, param.name_pos, 'lower', 'a parameter')
      if param.name in names:
        raise DeclFailure(
            param.name_pos, 'R5.8', "two parameters can't have the same "
            "name: '%s'" % param.name)
      names.add(param.name)
      self._check_member_name(param.name, param.name_pos, 'a parameter')
      if param.name in _RESERVED_PARAMS:
        raise DeclFailure(
            param.name_pos, 'R5.16', "a parameter can't be named '%s': the "
            'generated C++ uses that name' % param.name)
      if kind == 'export' and param.name == 'payload_size':
        raise DeclFailure(
            param.name_pos, 'R5.16', "a parameter of an export can't be named "
            "'payload_size'")
      if param.stars > 1:
        raise DeclFailure(
            param.type.pos, 'R7.6', "'**' can't be used: a parameter has at "
            "most one '*'")
      if param.stars and kind != 'import':
        raise DeclFailure(
            param.type.pos, 'R7.10' if kind == 'export' else 'R6.36',
            "a '*' is written only after the type of an import "
            'parameter')
      type_ = self._type(param.type, interface)
      if m.is_void(type_):
        raise DeclFailure(param.type.pos, 'R8.1', "a parameter can't be void")
      if m.is_callback(type_) and (kind != 'import' or param.stars):
        raise DeclFailure(
            param.type.pos, 'R6.46',
            'a callback type is used only as the type of an import '
            "parameter, without '*'")
      if param.stars and not self._takes_star(type_):
        raise DeclFailure(
            param.type.pos, 'R6.37',
            "this type can't have a '*': the types that can are "
            'the scalar types, plain structs, fixed-size arrays, '
            'and variable-length arrays of plain elements')
      params.append(m.Param(param, type_, bool(param.stars)))
    # The raw function of an import has `p_len` and `p_count` (R16.28). An
    # export and a callback type pass a string or an array in the payload.
    for param in params if kind == 'import' else ():
      if m.is_string(param.type) and param.name + '_len' in names:
        raise DeclFailure(
            param.pos, 'R5.17',
            "the string parameter '%s' is passed as '%s' and "
            "'%s_len': no other parameter can be named '%s_len'" %
            (param.name, param.name, param.name, param.name))
      if m.is_var_array(param.type) and param.name + '_count' in names:
        raise DeclFailure(
            param.pos, 'R5.17',
            "the array parameter '%s' is passed as '%s' and "
            "'%s_count': no other parameter can be named '%s_count'" %
            (param.name, param.name, param.name, param.name))
    return params

  @staticmethod
  def _takes_star(type_):
    """Whether an import parameter of this type can have a `*` (R6.37)."""
    if m.is_var_array(type_):
      return m.is_plain(m.strip(type_).element)
    return m.is_plain(type_)

  # ---- Constant expressions ----

  @staticmethod
  def _check_literal(node):
    whole = node.text.split('.')[0]
    if len(whole) > 1 and whole.startswith('0'):
      raise DeclFailure(node.pos, 'R6.14',
                        "a literal other than 0 can't start with 0")

  def _int_expr(self, node, interface, scope=None):
    """The value of an integer constant expression (R6.13 to R6.15).
        `scope` holds the earlier enumerators of the enum that it is in."""
    # A chain such as `a + b + c` is a tree that is deep on its left. It
    # is computed from its first operand on, with no recursion, so that a
    # long chain is not a deep one.
    chain = []
    while isinstance(node, p.Binary):
      chain.append(node)
      node = node.left
    value = self._int_operand(node, interface, scope)
    for binary in reversed(chain):
      right = self._int_expr(binary.right, interface, scope)
      if binary.op == '<<':
        if not 0 <= right <= 63:
          raise DeclFailure(
              binary.right.pos, 'R6.15', 'a shift count is from 0 to 63; this '
              'one is %s' % _number(right))
        value <<= right
      elif binary.op == '|':
        value |= right
      elif binary.op == '*':
        value *= right
      elif binary.op == '+':
        value += right
      else:
        value -= right
    return value

  def _int_operand(self, node, interface, scope):
    """A literal, a name, or `-` and an operand."""
    if isinstance(node, p.Number):
      if '.' in node.text:
        raise DeclFailure(
            node.pos, 'R6.13', 'an integer constant expression has only '
            'integer literals')
      self._check_literal(node)
      return int(node.text)
    if isinstance(node, p.Unary):
      return -self._int_expr(node.operand, interface, scope)
    if isinstance(node, p.String):
      raise DeclFailure(node.pos, 'R6.13',
                        'expected an integer constant expression')
    parts = node.parts
    if len(parts) == 1:
      if scope is not None and parts[0] in scope:
        return scope[parts[0]]
      return self._int_const(self._lookup(parts, node.pos, interface), node)
    if len(parts) == 2:
      local = self._local(parts[0], node.pos, interface)
      if local is None:
        return self._int_const(self._lookup(parts, node.pos, interface), node)
      if local.kind != 'enum':
        raise DeclFailure(
            node.pos, 'R5.12',
            "'%s' is %s, not an enum: an enumerator is written with "
            "its enum's name and '::'" % (parts[0], _a(local.kind)))
      return self._enumerator(local, parts[1], node.pos)
    if parts[0] in (interface.name, 'runtime'):
      raise DeclFailure(
          node.pos, 'R5.11',
          "a name of the current interface or of 'runtime' is written "
          "without a qualifier: '%s::%s'" % (parts[1], parts[2]))
    target = self._find_interface(parts[0], node.pos, interface)
    enum = target.symbols.get(parts[1])
    if enum is None or not (enum.broken or enum.kind == 'enum'):
      raise DeclFailure(
          node.pos, 'R5.12',
          "the interface '%s' declares no enum '%s'" % (parts[0], parts[1]))
    return self._enumerator(enum, parts[2], node.pos)

  def _local(self, name, pos, interface):
    """The declaration `name` of the current interface, or else of
        `runtime`, for the `x` of `x::NAME`: an enum, if there is such a
        declaration, and an interface otherwise."""
    if name == self._enum_name:
      raise DeclFailure(
          pos, 'R5.12', 'inside its own enum, an earlier enumerator '
          'is written on its own')
    decl = interface.symbols.get(name)
    runtime = self._runtime_for(interface)
    if decl is None and runtime is not None:
      decl = runtime.symbols.get(name)
    if decl is not None and decl.broken:
      raise DeclFailure()
    return decl

  @staticmethod
  def _enumerator(enum, name, pos):
    if enum.broken:
      raise DeclFailure()
    for enumerator in enum.enumerators:
      if enumerator.name == name:
        return enumerator.value
    raise DeclFailure(
        pos, 'R5.12',
        "the enum '%s' has no enumerator '%s'" % (enum.name, name))

  @staticmethod
  def _int_const(decl, node):
    if decl.kind != 'constant' or decl.type_name not in m.INTEGER_RANGE:
      raise DeclFailure(
          node.pos, 'R6.13',
          "'%s' is not an integer constant" % '::'.join(node.parts))
    return decl.value

  def _float_expr(self, node, interface):
    """The value of a float constant expression, in 64-bit arithmetic,
        in the order written (R6.17)."""
    chain = []
    while isinstance(node, p.Binary):
      chain.append(node)
      node = node.left
    value = self._float_operand(node, interface)
    for binary in reversed(chain):
      if binary.op in ('<<', '|'):
        raise DeclFailure(binary.pos, 'R6.13',
                          "a float constant expression has no '%s'" % binary.op)
      right = self._float_expr(binary.right, interface)
      if binary.op == '*':
        value *= right
      elif binary.op == '+':
        value += right
      else:
        value -= right
    return value

  def _float_operand(self, node, interface):
    if isinstance(node, p.Number):
      self._check_literal(node)
      return float(node.text)
    if isinstance(node, p.Unary):
      return -self._float_expr(node.operand, interface)
    if isinstance(node, p.String):
      raise DeclFailure(node.pos, 'R6.13',
                        'expected a float constant expression')
    no_enumerator = DeclFailure(
        node.pos, 'R6.13',
        "a float constant expression can't use an enumerator")
    if len(node.parts) > 2:
      raise no_enumerator
    if len(node.parts) == 2:
      local = self._local(node.parts[0], node.pos, interface)
      if local is not None:
        raise no_enumerator
    decl = self._lookup(node.parts, node.pos, interface)
    if decl.kind != 'constant' or decl.type_name == 'string':
      raise DeclFailure(
          node.pos, 'R6.13',
          "'%s' is not an integer constant or a float constant" %
          '::'.join(node.parts))
    try:
      return float(decl.value)
    except OverflowError as e:
      raise DeclFailure(node.pos, 'R6.17',
                        'the value is not a finite 64-bit number') from e

  # ---- Declarations ----

  def _const_type(self, interface, node):
    """The built-in type of a constant: the type that is written, or the
        one that a typedef names (R6.13)."""
    parts = node.type_parts
    if len(parts) == 1 and parts[0] in p.BUILTIN_NAMES:
      name = parts[0]
    else:
      target = self._lookup(parts, node.type_pos, interface)
      named = m.strip(target.type) if target.kind == 'typedef' else None
      name = named.name if isinstance(named, m.Prim) else None
    if (name == 'string' or name in m.INTEGER_RANGE or name in m.FLOAT_TYPES):
      return name
    raise DeclFailure(
        node.type_pos, 'R6.13',
        'the type of a constant is an integer type, a float type, a '
        "typedef of one of them, or string; not '%s'" % '::'.join(parts))

  def _const(self, interface, node):
    decl = m.ConstDecl(interface, node)
    # The generated constant has the built-in type, also when the IDL file
    # names it with a typedef.
    type_name = self._const_type(interface, node)
    decl.type_name = type_name
    if type_name == 'string':
      if not isinstance(node.expr, p.String):
        raise DeclFailure(
            node.expr.pos, 'R6.13', 'the value of a string constant is a '
            'string literal')
      decl.value = node.expr.text
    elif type_name in m.INTEGER_RANGE:
      value = self._int_expr(node.expr, interface)
      low, high = m.INTEGER_RANGE[type_name]
      if not low <= value <= high:
        raise DeclFailure(
            node.expr.pos, 'R6.16', "the value %s does not fit the type '%s'" %
            (_number(value), type_name))
      decl.value = value
    else:
      try:
        value = self._float_expr(node.expr, interface)
        if type_name == 'float':
          value = struct.unpack('<f', struct.pack('<f', value))[0]
      except OverflowError:
        value = math.inf
      if not math.isfinite(value):
        raise DeclFailure(node.expr.pos, 'R6.17',
                          "the value is not a finite value of '%s'" % type_name)
      decl.value = value
    return decl

  def _enum(self, interface, node):
    decl = m.EnumDecl(interface, node)
    if node.name == 'Exports':
      raise DeclFailure(decl.pos, 'R5.14', "a type can't be named 'Exports'")
    scope = {}
    by_value = {}
    enumerators = []
    for item in node.enumerators:
      self._check_name(item.name, item.pos, 'upper', 'an enumerator')
      if item.name in scope:
        raise DeclFailure(
            item.pos, 'R5.7', "two enumerators of one enum can't have "
            "the same name: '%s'" % item.name)
      self._enum_name = node.name
      try:
        value = self._int_expr(item.expr, interface, scope)
      finally:
        self._enum_name = None
      if not 0 <= value <= 2**32 - 1:
        raise DeclFailure(
            item.expr.pos, 'R6.7', 'the value of an enumerator is from 0 to '
            '2^32 - 1; this one is %s' % _number(value))
      if value in by_value:
        raise DeclFailure(
            item.expr.pos, 'R6.8',
            "two enumerators of one enum can't have the same "
            "value: '%s' is %d too" % (by_value[value], value))
      scope[item.name] = value
      by_value[value] = item.name
      enumerators.append(m.Enumerator(item, value))
    if not enumerators:
      raise DeclFailure()  # The parser has reported it (R6.6).
    decl.enumerators = enumerators
    return decl

  def _struct(self, interface, node):
    decl = m.StructDecl(interface, node)
    if node.name == 'Exports':
      raise DeclFailure(decl.pos, 'R5.14', "a type can't be named 'Exports'")
    fields = []
    names = set()
    self._struct_name = node.name
    try:
      for item in node.fields:
        self._check_name(item.name, item.name_pos, 'lower', 'a field')
        if item.name in names:
          raise DeclFailure(
              item.name_pos, 'R5.8', "two fields of one struct can't have "
              "the same name: '%s'" % item.name)
        names.add(item.name)
        self._check_member_name(item.name, item.name_pos, 'a field')
        if item.stars:
          raise DeclFailure(item.type.pos, 'R6.31', "a field can't have a '*'")
        type_ = self._type(item.type, interface)
        if m.is_callback(type_) or m.is_void(type_):
          raise DeclFailure(
              item.type.pos, 'R6.31',
              'the type of a field is a scalar type, string, an '
              'array type, an optional type or a struct; not a '
              'callback type or void')
        fields.append(m.Field(item, type_))
    finally:
      self._struct_name = None
    if not fields:
      raise DeclFailure()  # The parser has reported it (R6.30).
    offsets, decl.size, decl.align = m.layout([f.type for f in fields])
    for field, offset in zip(fields, offsets):
      field.offset = offset
    if decl.size >= 2**32:
      raise DeclFailure(decl.pos, 'R6.48',
                        'the size of a struct is less than 2^32 bytes')
    decl.fields = fields
    decl.is_plain = all(m.is_plain(f.type) for f in fields)
    return decl

  def _typedef(self, interface, node):
    decl = m.TypedefDecl(interface, node)
    if node.name == 'Exports':
      raise DeclFailure(decl.pos, 'R5.14', "a type can't be named 'Exports'")
    if node.stars:
      raise DeclFailure(node.type.pos, 'R6.36', "a typedef can't have a '*'")
    type_ = self._type(node.type, interface)
    if not (isinstance(type_, (m.Alias, m.FixedArray, m.VarArray)) or
            m.is_prim(type_, *m.WASM_TYPE)):
      raise DeclFailure(
          node.type.pos, 'R6.41',
          'a typedef gives a name to an integer type, a float type, '
          'bool, an array type or another typedef; not to string, a '
          'struct, an enum, a callback type, an optional type, uint8_t '
          'or void')
    decl.type = type_
    return decl

  def _callback(self, interface, node):
    decl = m.CallbackDecl(interface, node)
    if node.name == 'Exports':
      raise DeclFailure(decl.pos, 'R5.14', "a type can't be named 'Exports'")
    decl.text = node.text
    decl.result = self._result(node.result, node.result_stars, interface,
                               'R6.44')
    decl.params = self._params(node, interface, 'callback')
    return decl

  def _function(self, interface, node):
    decl = m.FunctionDecl(interface, node)
    decl.is_import = node.is_import
    decl.text = node.text
    decl.result = self._result(node.result, node.result_stars, interface,
                               'R7.2' if node.is_import else 'R7.8')
    decl.params = self._params(node, interface,
                               'import' if node.is_import else 'export')
    if node.is_import:
      wasm_params = []
      for param in decl.params:
        names = m.raw_param_names(param)
        if len(names) == 1 and not param.is_star and m.is_scalar(param.type):
          wasm_params.append((m.wasm_type(param.type), names[0]))
        else:
          wasm_params += [('i32', name) for name in names]
      decl.wasm_params = wasm_params
    else:
      self._host_to_guest(decl, None)
      if decl.header_size >= 2**32:
        raise DeclFailure(
            decl.pos, 'R13.11',
            'the header of a payload is laid out as a struct: its '
            'size is less than 2^32 bytes')
    return decl

  @staticmethod
  def _host_to_guest(decl, max_values):
    """How an export or a callback type passes its parameters (R13.9)."""
    scalars = all(m.is_scalar(param.type) for param in decl.params)
    decl.has_payload = not scalars or (max_values is not None and
                                       len(decl.params) > max_values)
    if decl.has_payload:
      decl.wasm_params = [('i32', 'payload_size')]
      decl.header_offsets, decl.header_size, decl.header_align = (
          m.layout([param.type for param in decl.params]))
    else:
      decl.wasm_params = [
          (m.wasm_type(param.type), param.name) for param in decl.params
      ]

  _DECLS = {
      p.Const: _const,
      p.Enum: _enum,
      p.Struct: _struct,
      p.Typedef: _typedef,
      p.CallbackType: _callback,
      p.Function: _function,
  }

  def _interface(self, file, node):
    if self.model.interface(node.name) is not None:
      self.reporter.error(
          node.name_pos, 'R4.11', "two interface blocks can't have the same "
          "name: '%s'" % node.name)
      return
    interface = m.Interface(node, file)
    self.model.interfaces.append(interface)
    file.interfaces.append(interface)
    if interface.is_runtime:
      self.model.runtime = interface
    message = p.name_error(node.name, 'lower', 'an interface')
    if message is not None:
      self.reporter.error(node.name_pos,
                          'R5.20' if node.name in p.BUILTIN_NAMES else 'R4.10',
                          message)
      interface.has_bad_name = True
    for item in node.decls:
      pos = getattr(item, 'name_pos', item.pos)
      if item.name in interface.symbols:
        self.reporter.error(
            pos, 'R5.4', 'the names declared in one interface are all '
            "different: '%s' is declared twice" % item.name)
        continue
      try:
        # A constant has an upper-case name, a function a lower-case name,
        # and a type a CamelCase name (R5.3).
        if isinstance(item, p.Const):
          form = 'upper'
        elif isinstance(item, p.Function):
          form = 'lower'
        else:
          form = 'camel'
        self._check_name(item.name, pos, form, _WHAT[type(item)](item))
        decl = self._DECLS[type(item)](self, interface, item)
      except DeclFailure as failure:
        self.reporter.fail(failure)
        decl = m.Decl(interface, item)
        decl.broken = True
      self._order += 1
      decl.order = self._order
      interface.symbols[item.name] = decl
      if not decl.broken:
        interface.decls.append(decl)

  # ---- Checks of the whole set ----

  def _check_runtime(self):
    """4.7: what `runtime` has to declare."""
    runtime = self.model.runtime
    error = self.reporter.error
    if runtime is None:
      error(None, 'R4.20', "the IDL files declare no interface named 'runtime'")
      return

    def is_type(type_, name):
      if name is None:
        return type_ is None
      return isinstance(type_, m.Prim) and type_.name == name

    for name, rule in (('ABI_VERSION_MAJOR', 'R4.21'),
                       ('ABI_VERSION_MINOR', 'R4.21'), ('MAX_CALLBACK_PARAMS',
                                                        'R4.22')):
      decl = runtime.symbols.get(name)
      if decl is None or (not decl.broken and (decl.kind != 'constant' or
                                               decl.type_name != 'uint32_t')):
        error(runtime.pos, rule,
              "'runtime' declares the uint32_t constant '%s'" % name)
      elif not decl.broken and rule == 'R4.21' and decl.value > 0xFFFF:
        error(decl.pos, rule, "'%s' is at most 65535" % name)
    limit = runtime.symbols.get('MAX_CALLBACK_PARAMS')
    if limit is not None and limit.kind == 'constant' and isinstance(
        limit.value, int):
      if limit.value < 1:
        error(limit.pos, 'R4.22', "'MAX_CALLBACK_PARAMS' is at least 1")
      else:
        self.model.max_callback_params = limit.value
    take = runtime.symbols.get('take')
    if take is None or (
        not take.broken and
        not (take.kind == 'import' and is_type(take.result, 'bool') and
             [param.name
              for param in take.params] == ['dst', 'size', 'capacity'] and all(
                  is_type(param.type, 'uint32_t') and not param.is_star
                  for param in take.params))):
      error(
          take.pos if take else runtime.pos, 'R4.24',
          "'runtime' declares the import 'take' exactly as "
          "'MODULE_IMPORT bool take(uint32_t dst, uint32_t size, "
          "uint32_t capacity);'")
    for decl in runtime.imports:
      if decl.name != 'take':
        error(decl.pos, 'R4.26',
              "'runtime' declares no import other than 'take'")
    for decl in runtime.exports:
      if decl.name == m.ABI_VERSION_EXPORT:
        if decl.params or not is_type(decl.result, 'uint32_t'):
          error(
              decl.pos, 'R4.27', "'runtime' declares the export 'abi_version' "
              "exactly as 'MODULE_EXPORT uint32_t abi_version();'")
        continue
      match = _RUN_FUNCTION.match(decl.name)
      if not match:
        error(
            decl.pos, 'R4.26',
            "'runtime' declares no export other than 'abi_version' and the "
            "run functions, 'run_<signature>'")
        continue
      signature = match.group(1)
      expected = self._run_function_text(signature)
      params = decl.params
      if not (is_type(decl.result, m.LETTER_TYPE.get(signature[0])) and
              len(params) == len(signature) and params and params[0].name
              == 'id' and is_type(params[0].type, 'uint32_t') and all(
                  is_type(param.type, m.LETTER_TYPE[letter])
                  for param, letter in zip(params[1:], signature[1:]))):
        error(
            decl.pos, 'R4.25',
            "the run function of the signature '%s' is declared "
            "as '%s' (the names after 'id' are free)" % (signature, expected))
        continue
      if (self.model.max_callback_params is not None and
          len(signature) - 1 > self.model.max_callback_params):
        error(
            decl.pos, 'R4.22',
            'a run function has at most MAX_CALLBACK_PARAMS (%d) '
            "parameters after 'id'" % self.model.max_callback_params)
        continue
      self.model.run_functions[signature] = decl

  @staticmethod
  def _run_function_text(signature):
    params = ['uint32_t id'] + [
        '%s a%d' % (m.LETTER_TYPE[letter], index)
        for index, letter in enumerate(signature[1:])
    ]
    result = 'void' if signature[0] == 'v' else m.LETTER_TYPE[signature[0]]
    return 'MODULE_EXPORT %s run_%s(%s);' % (result, signature,
                                             ', '.join(params))

  def _finish_callbacks(self):
    """The signature of each callback type, and its run function."""
    limit = self.model.max_callback_params
    if limit is None:
      return  # `runtime` is missing or wrong, which is reported.
    for interface in self.model.interfaces:
      for decl in interface.of_kind('callback type'):
        self._host_to_guest(decl, limit)
        if decl.header_size >= 2**32:
          self.reporter.error(
              decl.pos, 'R13.11',
              'the header of a payload is laid out as a struct: its '
              'size is less than 2^32 bytes')
          continue
        result = ('v' if decl.result is None else
                  m.SIGNATURE_LETTER[m.wasm_type(decl.result)])
        decl.signature = result + ''.join(
            m.SIGNATURE_LETTER[wasm] for wasm, _ in decl.wasm_params)
        decl.run_function = self.model.run_functions.get(decl.signature)
        # A run function that is declared, and wrong, is reported
        # where it is.
        declared = self.model.runtime and (
            self.model.runtime.symbols.get('run_' + decl.signature))
        is_reported = declared is not None and (declared.broken or declared.kind
                                                in ('import', 'export'))
        if (decl.run_function is None and self.model.runtime and
            not is_reported):
          self.reporter.error(
              decl.pos, 'R4.25',
              "the callback type '%s' has the signature '%s', "
              "and 'runtime' declares no run function for it: "
              "'%s'" % (decl.name, decl.signature,
                        self._run_function_text(decl.signature)))

  def _check_names(self):
    """R5.5, R5.6 and R5.14: names across the interfaces."""
    runtime = self.model.runtime
    generated = {}

    def claim(name, pos, what):
      if name in generated:
        self.reporter.error(
            pos, 'R5.14', "%s would have the generated name '%s', which %s "
            'has already' % (what, name, generated[name]))
      else:
        generated[name] = what

    interfaces = [
        interface for interface in self.model.interfaces
        if not interface.has_bad_name
    ]
    for interface in interfaces:
      if interface.exports and not interface.is_runtime:
        claim(
            m.exports_trait_name(interface), interface.pos,
            "the exports of '%s'" % interface.name)
    for interface in interfaces:
      for decl in interface.decls:
        what = "'%s' of '%s'" % (decl.name, interface.name)
        if (runtime is not None and interface is not runtime and
            decl.name in runtime.symbols):
          self.reporter.error(
              decl.pos, 'R5.5',
              "'%s' is a name that 'runtime' declares: another "
              "interface can't declare it" % decl.name)
        if self.model.interface(decl.name) is not None:
          self.reporter.error(
              decl.pos, 'R5.6',
              "'%s' is the name of an interface: a declaration "
              "can't have it" % decl.name)
        if decl.kind in ('import', 'export'):
          claim(m.function_name(decl), decl.pos, what)
        elif decl.kind == 'constant':
          claim(m.const_name(decl), decl.pos, what)
        else:
          claim(m.type_name(decl), decl.pos, what)
        if decl.kind == 'enum':
          for enumerator in decl.enumerators:
            claim(
                m.enumerator_name(decl, enumerator), enumerator.pos,
                "the enumerator '%s' of '%s' in '%s'" %
                (enumerator.name, decl.name, interface.name))

  def _check_files(self):
    """R4.12: a file should contain one interface, and have its name."""
    for file in self.model.files:
      base = os.path.basename(file.name)[:-len('.widl')]
      nodes = file.tree.interfaces
      # Each name once: a second block of a name is an error (R4.11).
      names = list(dict.fromkeys(node.name for node in nodes))
      if names != [base]:
        self.reporter.warning(
            nodes[0].name_pos, 'R4.12',
            "'%s' declares %s: a file should contain one "
            'interface, and have its name' %
            (file.name, ' and '.join("'%s'" % name for name in names)))

  def _check_modules(self, support_modules):
    """R5.19: the modules of the binding crate have different names, and
        none is a Rust keyword."""
    taken = {'lib': 'the root of the binding crate'}
    # `lib.rs` has `extern crate alloc;`, and the generated code names
    # `core` (R17.2, R17.6).
    for crate in ('alloc', 'core', 'std'):
      taken[crate] = "the Rust library '%s'" % crate
    for module in support_modules:
      taken[module] = 'the support code'
    for interface in self.model.interfaces:
      name = interface.name
      if interface.has_bad_name:
        continue
      if name in _RUST_KEYWORDS:
        self.reporter.error(
            interface.pos, 'R5.19',
            "'%s' is a Rust keyword: it can't be the name of an "
            'interface, which is the name of a Rust module' % name)
        continue
      for module in (name, name + '_raw', name + '_glue'):
        if module in taken:
          self.reporter.error(
              interface.pos, 'R5.19',
              "the interface '%s' would have the Rust module "
              "'%s', which is a module of %s" % (name, module, taken[module]))
          break
      else:
        for module in (name, name + '_raw', name + '_glue'):
          taken[module] = "the interface '%s'" % name

  # The names of the local variables that the C++ glue builds from the
  # name of a parameter or a field (R16.34 to R16.41).

  @staticmethod
  def _array_locals(name, type_):
    """For an array whose elements are not plain, in a WriteParams or a
        WriteStruct: the variables at each depth, and the indexes of the
        loops."""
    names = []
    indexes = []
    depth = 0
    type_ = m.strip(type_)
    while m.is_var_array(type_) and not m.is_plain(type_.element):
      level = str(depth) if depth else ''
      names.append('%s%s_' % (name, level))
      indexes.append('i%d_' % depth)
      type_ = m.strip(type_.element)
      depth += 1
    return names, indexes

  @staticmethod
  def _enum_loop_locals(type_):
    """For a fixed-size array, or an array of plain elements, that holds an
        enum: the variables of the loops of its DCHECKs (R16.43), one for
        each depth of arrays."""
    names = []
    depth = 0
    type_ = m.strip(type_)
    while isinstance(type_, (m.FixedArray, m.VarArray)):
      names.append('e%d_' % depth)
      type_ = m.strip(type_.element)
      depth += 1
    return names if names and m.holds_enum(type_) else []

  def _check_locals(self, fixed, members, is_import, what):
    """R5.18: no two local variables of one function of the C++ glue have
        the same name. `fixed` are the names that the function always has,
        and `members` its parameters, or the fields of its struct. The
        function is the raw function of an import, or a WriteParams or a
        WriteStruct, which writes the parameters or a struct into a
        payload."""
    taken = {}
    indexes = set()
    for member in members:
      type_ = member.type
      names = []
      if is_import:
        if (member.is_star or m.is_enum(type_) or
            not (m.is_callback(type_) or m.is_scalar(type_))):
          names = [member.name + '_']
        # An array is given as it is in memory, with no loop over it,
        # unless its elements are plain. An optional value is checked as
        # the value that it names is.
        checked = type_
        if m.is_var_array(type_):
          checked = m.strip(type_).element
        elif m.is_optional(type_):
          checked = m.strip(type_).inner
        if not member.is_star and m.is_plain(checked):
          indexes.update(
              self._enum_loop_locals(
                  checked if m.is_optional(type_) else type_))
      elif m.is_var_array(type_) and not m.is_plain(m.strip(type_).element):
        names, loops = self._array_locals(member.name, type_)
        indexes.update(loops)
      for name in names:
        if name in fixed or name in taken:
          self.reporter.error(
              member.pos, 'R5.18',
              'the C++ glue of %s would have two variables named '
              "'%s': one for '%s', and one %s" %
              (what, name, member.name, 'of its own'
               if name in fixed else "for '%s'" % taken[name].name))
          return
        taken[name] = member
    for name in sorted(indexes):
      if name in taken:
        self.reporter.error(
            taken[name].pos, 'R5.18',
            "the C++ glue of %s would have a variable named '%s' "
            "for '%s', and the index of a loop of that name" %
            (what, name, taken[name].name))
        return

  def _check_glue_locals(self):
    for interface in self.model.interfaces:
      for decl in interface.decls:
        what = "'%s'" % decl.name
        if decl.kind == 'import':
          # Its raw function. With a result, it keeps it in `result_`.
          fixed = ['result_'] if decl.result is not None else []
          self._check_locals(fixed, decl.params, True, what)
        elif decl.kind in ('export', 'callback type'):
          # WriteParams for its parameters, which fills `header_`, and
          # keeps its address in `header_address_`. Its own function has no
          # variable that is named after a parameter.
          self._check_locals(['header_', 'header_address_'], decl.params, False,
                             what)
        elif decl.kind == 'struct' and not decl.is_plain:
          # Its WriteStruct, which fills `guest_`.
          self._check_locals(['guest_'], decl.fields, False, what)

  def _collect_usage(self):
    """What the glue of each interface needs."""

    def indirect_structs(type_, out):
      """Adds the indirect structs of a type, and those inside them."""
      todo = [type_]
      while todo:
        type_ = m.strip(todo.pop())
        if isinstance(type_, (m.FixedArray, m.VarArray)):
          todo.append(type_.element)
        elif isinstance(type_, m.Optional):
          todo.append(type_.inner)
        elif (isinstance(type_, m.StructType) and not type_.decl.is_plain and
              type_.decl not in out):
          out.add(type_.decl)
          todo += [field.type for field in type_.decl.fields]

    def optional_key(type_):
      """What says that two types in an OPTIONAL are the same type."""
      type_ = m.strip(type_)
      if isinstance(type_, m.FixedArray):
        return ('array', optional_key(type_.element), type_.count)
      if isinstance(type_, m.Prim):
        return type_.name
      return type_.decl

    def in_order(decls):
      return sorted(decls, key=lambda decl: decl.order)

    for interface in self.model.interfaces:
      optional_types = {}
      for decl in interface.decls:
        members = (
            decl.fields if decl.kind == 'struct' else getattr(
                decl, 'params', ()))
        for member in members:
          if m.is_optional(member.type):
            inner = m.strip(member.type).inner
            optional_types.setdefault(optional_key(inner), inner)
      interface.optional_types = list(optional_types.values())
      taken, passed = set(), set()
      for decl in interface.imports:
        for param in decl.params:
          if m.is_callback(param.type):
            taken.add(m.strip(param.type).decl)
      for decl in interface.exports + in_order(taken):
        for param in decl.params:
          indirect_structs(param.type, passed)
      interface.taken_callbacks = in_order(taken)
      interface.passed_structs = in_order(passed)

  def analyze(self, support_modules=DEFAULT_SUPPORT_MODULES):
    for file in self.model.files:
      for node in file.tree.interfaces:
        self._interface(file, node)
    self._check_runtime()
    self._finish_callbacks()
    self._check_names()
    self._check_modules(support_modules)
    self._check_glue_locals()
    self._check_files()
    self._collect_usage()


_WHAT = {
    p.Const: lambda item: 'a constant',
    p.Enum: lambda item: 'an enum',
    p.Struct: lambda item: 'a struct',
    p.Typedef: lambda item: 'a typedef',
    p.CallbackType: lambda item: 'a callback type',
    p.Function: lambda item: 'an import' if item.is_import else 'an export',
}


def _a(kind):
  return ('an ' if kind[0] in 'aeiou' else 'a ') + kind


def analyze(paths,
            include_root,
            reporter,
            support_modules=DEFAULT_SUPPORT_MODULES):
  """Reads and checks the IDL files `paths`. Returns the model, or None if
    there is an error: `reporter` then has it."""
  analyzer = Analyzer(reporter)
  try:
    if not analyzer.load(paths, include_root):
      return None
  except SyntaxFailure as failure:
    reporter.diagnostics.append(failure.diagnostic)
    return None
  analyzer.analyze(support_modules)
  return None if reporter.error_count else analyzer.model
