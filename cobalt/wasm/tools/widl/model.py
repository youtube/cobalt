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
"""The resolved model of a set of IDL files: what the emitters read.

`widl.analyzer` builds it. Every name is resolved, every constant has its
value, and every wire ABI layout number (cobalt_wasm_idl_spec.md) is worked
out: the emitters decide nothing about the IDL, they only write it down.
"""

# Messages are formatted with `%`, as in the other files of the generators.
# pylint: disable=consider-using-f-string

import re

# The scalar types that are built in, with their Wasm type (R11.8).
WASM_TYPE = {
    'int32_t': 'i32',
    'uint32_t': 'i32',
    'bool': 'i32',
    'int64_t': 'i64',
    'uint64_t': 'i64',
    'float': 'f32',
    'double': 'f64',
}
INTEGER_RANGE = {
    'int32_t': (-2**31, 2**31 - 1),
    'uint32_t': (0, 2**32 - 1),
    'int64_t': (-2**63, 2**63 - 1),
    'uint64_t': (0, 2**64 - 1),
}
FLOAT_TYPES = ('float', 'double')
# The letter of a Wasm type in a callback signature (R13.5).
SIGNATURE_LETTER = {'i32': 'i', 'i64': 'j', 'f32': 'f', 'f64': 'd'}
# The type of a run function's parameter or result, by letter (R4.25).
LETTER_TYPE = {'i': 'uint32_t', 'j': 'uint64_t', 'f': 'float', 'd': 'double'}
# The export of `runtime` that gives the version of the guest's ABI (R4.27).
ABI_VERSION_EXPORT = 'abi_version'

# ---- Types ----


class Type:
  """A type, as a declaration uses it."""


class Prim(Type):
  """A built-in type: a number type, `bool`, `uint8_t`, `string`, `void`."""

  def __init__(self, name):
    self.name = name


class EnumType(Type):

  def __init__(self, decl):
    self.decl = decl


class StructType(Type):

  def __init__(self, decl):
    self.decl = decl


class CallbackRef(Type):

  def __init__(self, decl):
    self.decl = decl


class FixedArray(Type):
  """ARRAY(T, N)."""

  def __init__(self, element, count):
    self.element = element
    self.count = count


class VarArray(Type):
  """ARRAY(T)."""

  def __init__(self, element):
    self.element = element


class Optional(Type):
  """OPTIONAL(T): `inner` is T, a struct or a fixed-size array."""

  def __init__(self, inner):
    self.inner = inner


class Alias(Type):
  """A type that is written as the name of a typedef."""

  def __init__(self, decl):
    self.decl = decl
    self.target = decl.type


def strip(t):
  """The type that `t` names: `t` itself, unless it is a typedef."""
  while isinstance(t, Alias):
    t = t.target
  return t


def is_prim(t, *names):
  t = strip(t)
  return isinstance(t, Prim) and (not names or t.name in names)


def is_void(t):
  return is_prim(t, 'void')


def is_string(t):
  return is_prim(t, 'string')


def is_enum(t):
  return isinstance(strip(t), EnumType)


def is_scalar(t):
  """An integer type, a float type, `bool` or an enum."""
  t = strip(t)
  return isinstance(t, EnumType) or (isinstance(t, Prim) and
                                     t.name in WASM_TYPE)


def is_var_array(t):
  return isinstance(strip(t), VarArray)


def is_fixed_array(t):
  return isinstance(strip(t), FixedArray)


def is_struct(t):
  return isinstance(strip(t), StructType)


def is_optional(t):
  return isinstance(strip(t), Optional)


def is_callback(t):
  return isinstance(strip(t), CallbackRef)


def is_plain(t):
  """A scalar type, `uint8_t`, a fixed-size array or a plain struct."""
  t = strip(t)
  if isinstance(t, StructType):
    return t.decl.is_plain
  return is_scalar(t) or isinstance(t, FixedArray) or is_prim(t, 'uint8_t')


def holds_enum(t):
  """An enum, or a fixed-size array or a plain struct that holds an enum at
      any depth: a plain value that IsValid checks (R16.9)."""
  t = strip(t)
  if isinstance(t, EnumType):
    return True
  if isinstance(t, FixedArray):
    return holds_enum(t.element)
  if isinstance(t, StructType) and t.decl.is_plain:
    return any(holds_enum(field.type) for field in t.decl.fields)
  return False


def is_indirect(t):
  """`string`, a variable-length array, an optional type or an indirect
    struct."""
  t = strip(t)
  if isinstance(t, StructType):
    return not t.decl.is_plain
  return is_string(t) or isinstance(t, (VarArray, Optional))


def is_indirect_struct(t):
  t = strip(t)
  return isinstance(t, StructType) and not t.decl.is_plain


def size_align(t):
  """The size and the alignment of a value in memory."""
  t = strip(t)
  if isinstance(t, Prim):
    if t.name in ('int32_t', 'uint32_t', 'float'):
      return 4, 4
    if t.name in ('int64_t', 'uint64_t', 'double'):
      return 8, 8
    if t.name in ('uint8_t', 'bool'):
      return 1, 1
    if t.name == 'string':
      return 8, 4
  if isinstance(t, EnumType):
    return 4, 4
  if isinstance(t, VarArray):
    return 8, 4
  if isinstance(t, Optional):
    return 4, 4
  if isinstance(t, FixedArray):
    size, align = size_align(t.element)
    return size * t.count, align
  if isinstance(t, StructType):
    return t.decl.size, t.decl.align
  raise AssertionError('a type with no layout')


def wasm_type(t):
  """The Wasm type of a scalar value (R11.8)."""
  t = strip(t)
  return 'i32' if isinstance(t, EnumType) else WASM_TYPE[t.name]


def layout(types):
  """The offsets of values that are laid out as the fields of a struct,
    and the size and the alignment of that struct (R6.34)."""
  offsets = []
  end = 0
  struct_align = 1
  for t in types:
    size, align = size_align(t)
    offset = (end + align - 1) // align * align
    offsets.append(offset)
    end = offset + size
    struct_align = max(struct_align, align)
  size = (end + struct_align - 1) // struct_align * struct_align
  return offsets, size, struct_align


# ---- Declarations ----


class Decl:
  """A declaration of an interface. `order` is its place among all the
    declarations of the run: a declaration only uses earlier ones."""
  kind = None

  def __init__(self, interface, node):
    self.interface = interface
    self.name = node.name
    self.pos = getattr(node, 'name_pos', node.pos)
    self.doc = list(getattr(node, 'doc', None) or [])
    self.trailing = getattr(node, 'trailing', None)
    self.order = 0
    self.broken = False


class ConstDecl(Decl):
  kind = 'constant'
  type_name = None  # 'uint32_t', ..., 'float', 'double' or 'string'
  value = None  # an int, a float or a str


class Enumerator:

  def __init__(self, node, value):
    self.name = node.name
    self.pos = node.pos
    self.value = value
    self.doc = list(node.doc or [])
    self.trailing = node.trailing


class EnumDecl(Decl):
  kind = 'enum'
  enumerators = ()


class Field:

  def __init__(self, node, type_):
    self.name = node.name
    self.pos = node.name_pos
    self.type = type_
    self.offset = 0
    self.doc = list(node.doc or [])
    self.trailing = node.trailing


class StructDecl(Decl):
  kind = 'struct'
  fields = ()
  size = 0
  align = 1
  is_plain = True


class TypedefDecl(Decl):
  kind = 'typedef'
  type = None

  @property
  def has_alias(self):
    """A typedef of a variable-length array has no generated type: the
        generated code writes the type that it names (R16.9, R17.8)."""
    return not is_var_array(self.type)


class Param:

  def __init__(self, node, type_, is_star):
    self.name = node.name
    self.type = type_
    self.is_star = is_star
    self.pos = node.name_pos


class Callable(Decl):
  """What an import, an export and a callback type share."""
  result = None  # a Type, or None for `void`
  params = ()
  text = ''  # the declaration, on one line
  # The Wasm parameters, as (Wasm type, name of the raw parameter). For a
  # callback type: those after the callback id.
  wasm_params = ()
  # Whether the parameters are passed in a payload (R13.9), and then the
  # layout of its header (R13.11).
  has_payload = False
  header_offsets = ()
  header_size = 0
  header_align = 1

  @property
  def wasm_results(self):
    return [wasm_type(self.result)] if self.result is not None else []


class FunctionDecl(Callable):
  is_import = False

  @property
  def kind(self):
    return 'import' if self.is_import else 'export'


class CallbackDecl(Callable):
  kind = 'callback type'
  signature = ''  # R13.5
  run_function = None  # the run function of `runtime` for the signature


class Interface:
  """One interface: its declarations, in the order of the file."""

  def __init__(self, node, file):
    self.name = node.name
    self.pos = node.name_pos
    self.doc = list(node.doc or [])
    self.file = file  # the model.File that declares it
    self.has_bad_name = False
    self.decls = []  # in the order of the IDL file
    self.symbols = {}  # name -> Decl
    # For the C++ glue (R16.39, R16.41), in the order of `order`: the
    # callback types that an import takes, and the indirect structs that an
    # export or one of these callback types passes.
    self.taken_callbacks = []
    self.passed_structs = []
    # For the Rust layout checks (R17.27): the types that an OPTIONAL of the
    # interface names, each once, in the order in which they are first used.
    self.optional_types = []

  def of_kind(self, kind):
    return [d for d in self.decls if d.kind == kind]

  @property
  def imports(self):
    return self.of_kind('import')

  @property
  def exports(self):
    return self.of_kind('export')

  @property
  def is_runtime(self):
    return self.name == 'runtime'

  @property
  def has_declarations(self):
    return bool(self.decls)


class File:
  """One IDL file of the run."""

  def __init__(self, path, name, source):
    self.path = path  # the real path
    self.name = name  # as messages and generated comments show it
    self.source = source
    self.tree = None
    self.includes = []  # the Files that it includes
    self.visible = set()  # itself, and every File it includes, by path
    self.interfaces = []


class Model:
  """Everything that a run has read: the files and their interfaces."""

  def __init__(self):
    self.files = []  # in the order in which they are processed
    self.interfaces = []  # in the order of the IDL files
    self.runtime = None
    self.max_callback_params = None  # unknown until `runtime` is read
    self.run_functions = {}  # signature -> FunctionDecl

  def interface(self, name):
    for interface in self.interfaces:
      if interface.name == name:
        return interface
    return None


# ---- Generated names ----


def camel_words(name):
  """The words of a CamelCase name, which is the name of a type (R5.2):
    `VideoCodec` gives `Video` and `Codec`, and `H264V2` gives `H264` and
    `V2`. The form of a name is that of the thing it names (R5.3), and is not
    read from its letters: `H264V2` is also an upper-case name of one word."""
  found = re.findall(r'[A-Z][a-z0-9]+', name)
  return found if ''.join(found) == name else [name]


def camel(name):
  """A lower-case or an upper-case name in CamelCase: `key_id` and `KEY_ID`
    both give `KeyId`."""
  return ''.join(
      word[:1].upper() + word[1:].lower() for word in name.split('_'))


def type_name(decl):
  """The generated name of a type, whose own name is a CamelCase name."""
  return 'Cobalt%s%s' % (camel(decl.interface.name), decl.name)


def function_name(decl):
  """The generated name of an import or an export. For a callback type it
    is the name that its glue function is built from (R17.38): the words of
    the type's name in lower case."""
  name = decl.name
  if decl.kind == 'callback type':
    name = '_'.join(word.lower() for word in camel_words(name))
  return 'cobalt_%s_%s' % (decl.interface.name, name)


def const_name(decl):
  return 'COBALT_%s_%s' % (decl.interface.name.upper(), decl.name)


def enumerator_name(decl, enumerator):
  """The name of an enumerator in C++."""
  return 'COBALT_%s_%s_%s' % (decl.interface.name.upper(), '_'.join(
      word.upper() for word in camel_words(decl.name)), enumerator.name)


def exports_trait_name(interface):
  return 'Cobalt%sExports' % camel(interface.name)


def raw_param_names(param):
  """The names of the raw parameters of an import's parameter (R16.28)."""
  if is_string(param.type):
    return [param.name, param.name + '_len']
  if is_var_array(param.type):
    return [param.name, param.name + '_count']
  return [param.name]
