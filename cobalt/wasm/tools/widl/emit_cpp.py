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
"""The C++ emitter: writes the host binding (cobalt_wasm_idl_spec.md).

For each interface it writes `<interface>_host.h`, `<interface>_raw.h` and
`<interface>_glue.cc` (R16.1). The text is not laid out here: clang-format
does that afterwards.
"""

# The text that this file builds is C++, Rust or JSON, with braces of its own,
# so it is formatted with `%`, not with f-strings.
# pylint: disable=consider-using-f-string

import re

from widl import emit_common as c
from widl import model as m

# The C++ type of a Wasm value in a raw function (R16.27).
RAW_TYPE = {
    'i32': 'uint32_t',
    'i64': 'uint64_t',
    'f32': 'float',
    'f64': 'double'
}

# What a file includes for a name that its text uses.
_SYSTEM_INCLUDES = (
    (r'\boffsetof\(|\bsize_t\b', '<stddef.h>'),
    (r'\bu?int(8|32|64)_t\b', '<stdint.h>'),
)
_STD_INCLUDES = (
    (r'\bstd::array\b', '<array>'),
    (r'\bstd::optional\b', '<optional>'),
    (r'\bstd::string_view\b', '<string_view>'),
)
_PROJECT_INCLUDES = (
    (r'\bDCHECK\(', 'base/check.h'),
    (r'\bbase::span\b', 'base/containers/span.h'),
    (r'\bbase::Bind(Once|Repeating)\b', 'base/functional/bind.h'),
    (r'\bbase::RepeatingCallback\b', 'base/functional/callback.h'),
)
_CORE_INCLUDES = (
    (r'\b(PayloadWriter|PayloadAlign)\b', 'payload.h'),
    (r'\b(WasmEnv|WasmEnvPtr)\b', 'wasm_env.h'),
    (r'\bnamespace guest\b|\bguest::(optional|span|string_view)\b', 'guest.h'),
)
_NOT_IN_GLUE = ('<stdint.h>', '<array>', '<optional>', '<string_view>',
                'base/containers/span.h', 'base/functional/callback.h')


def _type(t):
  """The C++ type of a field or an element (R16.10)."""
  while isinstance(t, m.Alias):
    if t.decl.has_alias:
      return m.type_name(t.decl)
    t = t.target
  if isinstance(t, m.Prim):
    return 'std::string_view' if t.name == 'string' else t.name
  if isinstance(t, m.FixedArray):
    return 'std::array<%s, %d>' % (_type(t.element), t.count)
  if isinstance(t, m.VarArray):
    return 'base::span<const %s>' % _type(t.element)
  if isinstance(t, m.Optional):
    return 'std::optional<%s>' % _type(t.inner)
  return m.type_name(t.decl)


def _guest_type(t):
  """The C++ type of a field or an element as host code reads it in the
    guest's memory (R16.10). It has the wire ABI layout: `guest::span` or
    `guest::string_view` for an array or a string, `guest::optional` for an
    optional type, and the `guest::` struct for an indirect struct. A plain
    type is its own layout. The names have the prefix `guest::` also inside
    the namespace `guest`: a field of a struct there can have one of these
    names, `span` for example, and would hide the type for the fields after
    it."""
  stripped = m.strip(t)
  if m.is_string(t):
    return 'guest::string_view'
  if isinstance(stripped, m.VarArray):
    return 'guest::span<const %s>' % _guest_type(stripped.element)
  if isinstance(stripped, m.Optional):
    return 'guest::optional<const %s>' % _guest_type(stripped.inner)
  if m.is_indirect_struct(t):
    return 'guest::' + m.type_name(stripped.decl)
  return _type(t)


def _member(type_text, t, name):
  """The declaration of a struct member, without the `;`.

    The struct is one that has the wire ABI layout: a plain struct, a
    `guest::` struct, or the header of a payload. A 64-bit number, and a
    fixed-size array of them, gets `alignas(8)` (R16.11). The wire ABI aligns
    these types to 8, and a C++ compiler for 32-bit x86 aligns them to 4 inside
    a struct. A member that is a struct needs nothing here: its own members
    give it its alignment.
    """
  text = '%s %s' % (type_text, name)
  element = m.strip(t)
  while isinstance(element, m.FixedArray):
    element = m.strip(element.element)
  if m.is_prim(element, 'int64_t', 'uint64_t', 'double'):
    return 'alignas(8) ' + text
  return text


def _param_type(param, is_import=False):
  """The C++ type of a parameter of a host function (R16.13, R16.24). An
    import reads what is not plain in the guest's memory, through the
    `guest::` types; an export or a callback is given the host's data. An
    optional value is a pointer, which is null if there is none."""
  t = param.type
  if param.is_star:
    if m.is_var_array(t):
      return 'base::span<%s>' % _type(m.strip(t).element)
    return _type(t) + '*'
  if m.is_scalar(t) or m.is_string(t) or m.is_callback(t):
    return _type(t)
  if m.is_optional(t):
    inner = m.strip(t).inner
    return 'const %s*' % (_guest_type(inner) if is_import else _type(inner))
  if not is_import:
    return _type(t) if m.is_var_array(t) else 'const %s&' % _type(t)
  if m.is_var_array(t):
    return 'base::span<const %s>' % _guest_type(m.strip(t).element)
  return 'const %s&' % _guest_type(t)


def _result_type(decl):
  return 'void' if decl.result is None else _type(decl.result)


def _raw_result_type(decl):
  return RAW_TYPE[decl.wasm_results[0]] if decl.wasm_results else 'void'


def _host_params(decl, env='const WasmEnvPtr& env'):
  is_import = decl.kind == 'import'
  return ', '.join([env] + [
      '%s %s' % (_param_type(param, is_import), param.name)
      for param in decl.params
  ])


def _raw_params(decl, first=()):
  return ', '.join(
      ['WasmEnv& env'] + list(first) +
      ['%s %s' % (RAW_TYPE[wasm], name) for wasm, name in decl.wasm_params])


def _to_wasm(expr, t):
  """A scalar of host code as a Wasm value."""
  if m.is_prim(t, 'bool'):
    return '%s ? 1 : 0' % expr
  if m.is_enum(t):
    return 'static_cast<uint32_t>(%s)' % expr
  return expr


def _from_wasm(expr, t):
  """A Wasm value as a scalar of host code."""
  if m.is_prim(t, 'bool'):
    return '%s != 0' % expr
  if m.is_enum(t):
    return 'static_cast<%s>(%s)' % (_type(t), expr)
  return expr


def _zero(t):
  """The zero value of a result type of host code (R15.4)."""
  if t is None:
    return ''
  if m.is_prim(t, 'bool'):
    return ' false'
  if m.is_enum(t):
    return ' static_cast<%s>(0)' % _type(t)
  return ' 0'


def _valid_checks(expr, t, depth=0):
  """The statements of IsValid of a plain struct for one of its fields:
      each returns false if an enum of `expr` is not declared (R16.9)."""
  t = m.strip(t)
  if isinstance(t, m.FixedArray):
    element = 'e%d_' % depth
    return (['for (const auto& %s : %s) {' % (element, expr)] +
            _valid_checks(element, t.element, depth + 1) + ['}'])
  return ['if (!IsValid(%s)) { return false; }' % expr]


def _dchecks(expr, t, depth=0):
  """The DCHECKs of the enums in a value from the guest, which is plain or
      an array of plain elements (R16.43). None if it holds no enum."""
  t = m.strip(t)
  if isinstance(t, (m.FixedArray, m.VarArray)):
    element = 'e%d_' % depth
    inner = _dchecks(element, t.element, depth + 1)
    if not inner:
      return []
    return ['for (const auto& %s : %s) {' % (element, expr)] + inner + ['}']
  if m.holds_enum(t):
    return ['DCHECK(IsValid(%s));' % expr]
  return []


def _payload_names(decl):
  """The names of the two structs that the glue has for a function with a
    payload (R16.37): the parameters as host code passes them, and the header
    of the payload. A callback type has them from the name of its type, and
    an export from the name of its function, so no two are the same."""
  if decl.kind == 'callback type':
    name = m.type_name(decl)
    return name + 'Params_', name + 'Header_'
  name = m.function_name(decl)
  return name + '_params_', name + '_header_'


def _count(value):
  return 'static_cast<uint32_t>(%s.size())' % value


_GUEST_OPEN = 'namespace guest {'
_GUEST_CLOSE = '}  // namespace guest'


class CppEmitter:
  """Writes the three C++ files of every interface."""

  def __init__(self,
               model,
               gen_dir='cobalt/wasm/gen/host',
               core_dir='cobalt/wasm/host/core'):
    self.model = model
    self.gen_dir = gen_dir
    self.core_dir = core_dir

  def files(self):
    """The files of every interface that has declarations: name -> text."""
    out = {}
    for interface in self.model.interfaces:
      if not interface.has_declarations:
        continue
      name = interface.name
      out[name + '_host.h'] = self._host_header(interface)
      out[name + '_raw.h'] = self._raw_header(interface)
      if not interface.is_runtime:
        out[name + '_glue.cc'] = self._glue(interface)
    return out

  # ---- Files ----

  def _first_comment(self, interface, what):
    lines = c.license_lines()
    lines += c.paragraph('Generated from %s. %s Do not edit.' %
                         (interface.file.source.name.split('/')[-1], what))
    if interface.doc and what.startswith('The host API'):
      lines += ['//'] + c.comment_lines(interface.doc)
    return lines + c.regen_lines()

  def sources_gni(self):
    """The text of `sources.gni`: the generated C++ files, as one GN list
        of paths from the root of the source tree (G7.6)."""
    variable = re.sub(r'[^a-z0-9]+', '_', self.gen_dir.lower()).strip('_')
    lines = c.license_lines('#')
    lines += c.paragraph(
        'Generated from the IDL files. The generated C++ files of the host '
        'binding, for a BUILD.gn file. Do not edit.', '# ')
    lines += c.regen_lines('# ', all_files=True)
    lines += ['', '%s_sources = [' % variable]
    lines += [
        '  "//%s/%s",' % (self.gen_dir, name) for name in sorted(self.files())
    ]
    lines.append(']')
    return '\n'.join(lines) + '\n'

  def _includes(self, body, own=(), is_glue=False):
    """The include lines for `body`: what its text uses, and `own`. A
        glue file does not repeat what the two headers of its interface
        include: the fixed-width integers, and the types of the API."""
    # The code of the file, without its string literals and comments.
    code = '\n'.join(
        re.sub(r'//.*', '', re.sub(r'"[^"]*"', '""', line)) for line in body)

    def used(table, prefix=''):
      return sorted(prefix + header
                    for pattern, header in table
                    if re.search(pattern, code) and
                    not (is_glue and header in _NOT_IN_GLUE))

    project = used(_PROJECT_INCLUDES) + used(_CORE_INCLUDES,
                                             self.core_dir + '/') + list(own)
    blocks = [
        used(_SYSTEM_INCLUDES),
        used(_STD_INCLUDES),
        ['"%s"' % header for header in sorted(set(project))],
    ]
    lines = []
    for block in blocks:
      if block:
        lines += ['#include ' + header for header in block] + ['']
    return lines

  def _header(self, interface, suffix, what, body, own):
    # pylint: disable=too-many-positional-arguments
    lines = self._first_comment(interface, what)
    if not body:
      return '\n'.join(lines) + '\n'
    guard = re.sub(r'[^A-Za-z0-9]', '_', '%s/%s%s' %
                   (self.gen_dir, interface.name, suffix)).upper() + '_'
    lines += ['', '#ifndef ' + guard, '#define ' + guard, '']
    lines += self._includes(body, own)
    lines += body
    lines += ['', '#endif  // ' + guard]
    return '\n'.join(lines) + '\n'

  def _host_path(self, interface):
    return '%s/%s_host.h' % (self.gen_dir, interface.name)

  def _raw_path(self, interface):
    return '%s/%s_raw.h' % (self.gen_dir, interface.name)

  # ---- <interface>_host.h ----

  def _host_header(self, interface):
    self._deps = set()
    body = []
    previous = None
    for decl in interface.decls:
      lines = self._host_type(decl)
      # Constants are written one under the other, and so are type
      # aliases, unless one has a comment of its own.
      if (lines and decl.kind in ('constant', 'typedef') and
          decl.kind == previous and not decl.doc):
        lines = lines[1:]
      if lines:
        previous = decl.kind
      body += lines
    if not interface.is_runtime:
      for decls, title in ((interface.imports,
                            'Imports: the host implements these.'),
                           (interface.exports,
                            'Exports: the host calls these.')):
        if decls:
          body += ['', '// ' + title]
        for decl in decls:
          self._note(decl)
          body += [''] + c.comment_lines(decl.doc) + c.echo(decl.text)
          body.append(
              '%s %s(%s);' %
              (_result_type(decl), m.function_name(decl), _host_params(decl)))
    if body:
      body = (['namespace cobalt::wasm {'] + body +
              ['', '}  // namespace cobalt::wasm'])
    own = [
        self._host_path(other) for other in self._deps if other is not interface
    ]
    return self._header(
        interface, '_host.h',
        'The host API of the interface `%s`: its constants and types, '
        'and the functions that host code implements (imports) and '
        'calls (exports).' % interface.name, body, own)

  def _note(self, decl):
    """Records the interfaces whose types a callable names."""
    for t in [decl.result] + [param.type for param in decl.params]:
      self._note_type(t)

  def _note_type(self, t):
    while t is not None:
      if isinstance(t, m.Alias):
        if t.decl.has_alias:
          self._deps.add(t.decl.interface)
          return
        t = t.target
      elif isinstance(t, (m.FixedArray, m.VarArray)):
        t = t.element
      elif isinstance(t, m.Optional):
        t = t.inner
      elif isinstance(t, m.Prim):
        return
      else:
        self._deps.add(t.decl.interface)
        return

  @staticmethod
  def _trailing(decl):
    return '  // ' + decl.trailing if decl.trailing else ''

  def _host_type(self, decl):
    """A constant, an enum, a typedef, a struct or a callback type."""
    name = m.type_name(decl) if decl.kind != 'constant' else ''
    doc = [''] + c.comment_lines(decl.doc)
    if decl.kind == 'constant':
      type_ = ('std::string_view'
               if decl.type_name == 'string' else decl.type_name)
      return doc + [
          'inline constexpr %s %s = %s;%s' %
          (type_, m.const_name(decl), c.cpp_literal(decl), self._trailing(decl))
      ]
    if decl.kind == 'enum':
      lines = doc + ['enum %s : uint32_t {' % name]
      for item in decl.enumerators:
        lines += c.comment_lines(item.doc)
        lines.append(
            '%s = %d,%s' %
            (m.enumerator_name(decl, item), item.value, self._trailing(item)))
      lines += [
          '};', '', '// True for the values that the enum declares.',
          'inline constexpr bool IsValid(%s value) {' % name, 'switch (value) {'
      ]
      lines += [
          'case %s:' % m.enumerator_name(decl, item)
          for item in decl.enumerators
      ]
      return lines + ['return true;', '}', 'return false;', '}']
    if decl.kind == 'typedef':
      if not decl.has_alias:
        return []
      self._note_type(decl.type)
      return doc + [
          'using %s = %s;%s' % (name, _type(decl.type), self._trailing(decl))
      ]
    if decl.kind == 'struct':
      return (self._plain_struct(decl, doc)
              if decl.is_plain else self._indirect_struct(decl, doc))
    if decl.kind == 'callback type':
      self._note(decl)
      params = ', '.join(
          '%s %s' % (_param_type(param), param.name) for param in decl.params)
      return doc + c.echo(decl.text) + [
          'using %s = base::RepeatingCallback<%s(%s)>;' %
          (name, _result_type(decl), params)
      ]
    return []

  def _struct(self, decl, doc, member, with_docs=True):
    """The declaration of a struct. `member` gives the declaration of a
        field, without the `;`."""
    lines = doc + ['struct %s {' % m.type_name(decl)]
    for field in decl.fields:
      self._note_type(field.type)
      if with_docs:
        lines += c.comment_lines(field.doc)
      lines.append('%s;%s' %
                   (member(field), self._trailing(field) if with_docs else ''))
    return lines + ['};']

  def _plain_struct(self, decl, doc):
    """A plain struct: one type, which has the wire ABI layout (R16.9)."""
    name = m.type_name(decl)

    def member(field):
      return _member(_type(field.type), field.type, field.name)

    lines = self._struct(decl, doc, member)
    lines += self._layout_checks(name, decl)
    if m.holds_enum(m.StructType(decl)):
      lines += [
          '', '// True if all of its enums are declared.',
          'inline constexpr bool IsValid(const %s& value) {' % name
      ]
      fields = [field for field in decl.fields if m.holds_enum(field.type)]
      if any(m.is_fixed_array(field.type) for field in fields):
        for field in fields:
          lines += _valid_checks('value.' + field.name, field.type)
        lines += ['return true;', '}']
      else:
        lines += [
            'return %s;' %
            ' && '.join('IsValid(value.%s)' % field.name for field in fields),
            '}'
        ]
    return lines

  def _indirect_struct(self, decl, doc):
    """An indirect struct (R16.9): two structs. The struct that host code
        fills comes first: it has views of the host's data, and no layout
        that matters. The glue writes it in a payload, for an export or a
        callback, and host code can fill it with what it has read of the
        guest's struct. Its `guest::` struct has the wire ABI layout:
        host code reads it in the guest's memory, and the glue writes it in
        a payload."""
    name = m.type_name(decl)

    def host_member(field):
      return '%s %s' % (_type(field.type), field.name)

    def guest_member(field):
      return _member(_guest_type(field.type), field.type, field.name)

    lines = self._struct(decl, doc, host_member)
    # The comments of the declaration are on the struct above.
    doc = [
        '',
        "// `%s` as it is in the guest's memory and in a payload." % name
    ]
    lines += ['', _GUEST_OPEN]
    lines += self._struct(decl, doc, guest_member, with_docs=False)
    lines += self._layout_checks(name, decl)
    return lines + ['', _GUEST_CLOSE]

  @staticmethod
  def _layout_checks(name, decl):
    """The compile-time checks of a struct's layout (R16.11, R16.31)."""
    lines = [
        'static_assert(sizeof(%s) == %d && alignof(%s) == %d);' %
        (name, decl.size, name, decl.align)
    ]
    for field in decl.fields:
      lines.append('static_assert(offsetof(%s, %s) == %d);' %
                   (name, field.name, field.offset))
    return lines

  # ---- <interface>_raw.h ----

  def _raw_header(self, interface):
    raw = []
    imports_title = ('Imports: the support code defines this.'
                     if interface.is_runtime else
                     'Imports: the glue defines these.')
    for decls, title in ((interface.imports, imports_title),
                         (interface.exports, "Exports: the engine's "
                          'export binding defines these.')):
      if decls:
        raw += ['', '// ' + title]
      for decl in decls:
        raw.append(
            '%s %s(%s);' %
            (_raw_result_type(decl), m.function_name(decl), _raw_params(decl)))
    body = []
    if raw:
      body = (['namespace cobalt::wasm::raw {'] + raw +
              ['', '}  // namespace cobalt::wasm::raw'])
    return self._header(
        interface, '_raw.h',
        'The raw ABI of the interface `%s`: the raw function '
        'of each import and export.' % interface.name, body, [])

  # ---- <interface>_glue.cc ----

  def _glue(self, interface):
    helpers = []
    for decl in interface.passed_structs:
      helpers += [''] + self._struct_payload(decl)
    for decl in interface.taken_callbacks:
      if decl.has_payload:
        helpers += [''] + self._params_payload(decl)
      helpers += [''] + self._run_callback(decl)
    for decl in interface.exports:
      if decl.has_payload:
        helpers += [''] + self._params_payload(decl)
    imports = []
    for decl in interface.imports:
      imports += [''] + self._raw_import(decl)
    exports = []
    for decl in interface.exports:
      exports += [''] + self._export(decl)
    lines = self._first_comment(
        interface, 'The glue of the interface `%s`: the code between '
        'the raw functions (`%s_raw.h`) and the functions of host code '
        '(`%s_host.h`).' % (interface.name, interface.name, interface.name))
    if not (helpers or imports or exports):
      return '\n'.join(lines) + '\n'
    body = ['namespace cobalt::wasm {']
    if helpers:
      body += ['', 'namespace {'] + helpers + ['', '}  // namespace']
    if imports:
      body += ['', 'namespace raw {'] + imports + ['', '}  // namespace raw']
    body += exports + ['', '}  // namespace cobalt::wasm']
    own = {self._host_path(interface), self._raw_path(interface)}
    if interface.taken_callbacks:
      own.add(self._raw_path(self.model.runtime))
    lines += [''] + self._includes(body, own, is_glue=True) + body
    return '\n'.join(lines) + '\n'

  # -- Imports (R16.34) --

  def _raw_import(self, decl):
    fail = 'return;' if decl.result is None else 'return 0;'
    # The two DCHECKs find a bug of the host: an import that runs on another
    # thread, or inside another import. After a fault the function returns
    # with no EndImport(): the instance is dead.
    body = ['DCHECK(env.BeginImport());']
    arguments = ['env.GetWeakPtr()']
    # The DCHECKs that read what a check gave: they come after the test of
    # the checks.
    dchecks = []
    has_check = False
    for param in decl.params:
      code, argument, is_checked, after = self._import_param(param)
      body += code
      arguments.append(argument)
      has_check = has_check or is_checked
      dchecks += after
    if has_check:
      # One test for every check: a check that fails reports a fault, which
      # makes the instance dead.
      body.append('if (env.is_dead()) { %s }' % fail)
    body += dchecks
    call = 'cobalt::wasm::%s(%s)' % (m.function_name(decl),
                                     ', '.join(arguments))
    if decl.result is None:
      body += [call + ';', 'DCHECK(env.EndImport());']
    else:
      body += [
          'const %s result_ = %s;' % (_result_type(decl), call),
          'DCHECK(env.EndImport());',
          'return %s;' % _to_wasm('result_', decl.result),
      ]
    return (c.echo(decl.text) + [
        '%s %s(%s) {' %
        (_raw_result_type(decl), m.function_name(decl), _raw_params(decl))
    ] + body + ['}'])

  @staticmethod
  def _import_param(param):
    """For a parameter of an import (the table of R16.34): the code that
        makes its local variable, the argument for the host's function,
        whether the code is a check of an address, and the DCHECKs of the
        enums that the check gives."""
    t = param.type
    name = param.name
    local = name + '_'

    def value(type_text):
      return [
          '%s* %s = env.GuestValue<%s>(%s);' %
          (type_text, local, type_text, name)
      ]

    def array(type_text):
      return [
          'const base::span<%s> %s = env.GuestArray<%s>(%s, %s_count);' %
          (type_text, local, type_text, name, name)
      ]

    if param.is_star:
      if m.is_var_array(t):
        return array(_type(m.strip(t).element)), local, True, []
      return value(_type(t)), local, True, []
    if m.is_enum(t):
      return [
          'const auto %s = static_cast<%s>(%s);' % (local, _type(t), name),
          'DCHECK(IsValid(%s));' % local
      ], local, False, []
    if m.is_scalar(t):
      return [], _from_wasm(name, t), False, []
    if m.is_callback(t):
      return [], 'base::BindRepeating(&Run%s, env.GetWeakPtr(), %s)' % (
          m.type_name(m.strip(t).decl), name), False, []
    if m.is_string(t):
      return [
          'const std::string_view %s = env.GuestString(%s, %s_len);' %
          (local, name, name)
      ], local, True, []
    if m.is_optional(t):
      # The address 0 says that there is no value: it is not checked, and
      # host code gets null. Another address is checked as that of a struct
      # or of a fixed-size array is.
      inner = m.strip(t).inner
      type_text = 'const ' + _guest_type(inner)
      dchecks = _dchecks('*' + local, inner) if m.is_plain(inner) else []
      if dchecks:
        dchecks = ['if (%s) {' % local] + dchecks + ['}']
      return [
          '%s* %s = %s == 0 ? nullptr : env.GuestValue<%s>(%s);' %
          (type_text, local, name, type_text, name)
      ], local, True, dchecks
    if m.is_var_array(t):
      element = m.strip(t).element
      # The elements are read in place. If they are not plain, they are
      # `guest::` values: host code reads what they refer to, and that is
      # checked then.
      dchecks = _dchecks(local, t) if m.is_plain(element) else []
      return array('const ' + _guest_type(element)), local, True, dchecks
    # A struct or a fixed-size array, in place.
    dchecks = _dchecks('*' + local, t) if m.is_plain(t) else []
    return value('const ' + _guest_type(t)), '*' + local, True, dchecks

  # -- Exports and callbacks (R16.37 to R16.41) --

  def _size_lines(self, value, t, depth=0):
    """The statements that add, to `size_`, what the data of `value` takes
        in a payload (R16.38). None for a plain value: it has no data."""
    if m.is_string(t):
      return ['size_ += PayloadAlign(%s.size());' % value]
    if m.is_indirect_struct(t):
      return ['size_ += DataSize(%s);' % value]
    if m.is_optional(t):
      # A value that there is: the value, as it is in memory, and its data.
      inner = m.strip(t).inner
      return ([
          'if (%s) {' % value,
          'size_ += PayloadAlign(sizeof(%s));' % _guest_type(inner)
      ] + self._size_lines('*' + value, inner, depth) + ['}'])
    if not m.is_var_array(t):
      return []
    element = m.strip(t).element
    if m.is_plain(element):
      return ['size_ += PayloadAlign(%s.size_bytes());' % value]
    # The elements, as they are in memory, and then the data of each.
    each = 'e%d_' % depth
    return [
        'size_ += PayloadAlign(%s.size() * sizeof(%s));' %
        (value, _guest_type(element)),
        'for (const auto& %s : %s) {' % (each, value)
    ] + self._size_lines(each, element, depth + 1) + ['}']

  def _pair(self, value, t):
    """For a string or an array of plain elements: the expression that
        appends its bytes to the payload, and gives its address and count."""
    if m.is_string(t):
      return '{writer.AppendString(%s), %s}' % (value, _count(value))
    return '{writer.Append(%s.data(), %s.size_bytes()), %s}' % (value, value,
                                                                _count(value))

  def _write_array(self, value, t, base, depth):
    """Writes an array whose elements are not plain: reserves the elements,
        as they are in memory, and writes each of them, with its data.
        Returns the statements, and the variable that has the address of the
        elements: `<base>_`, and `<base><n>_` at depth n."""
    element = m.strip(t).element
    array = '%s%s_' % (base, depth if depth else '')
    index = 'i%d_' % depth
    guest_type = _guest_type(element)
    at = '%s + %s * uint32_t{sizeof(%s)}' % (array, index, guest_type)
    item = '%s[%s]' % (value, index)
    lines = [
        'const uint32_t %s = writer.Reserve(%s.size() * sizeof(%s));' %
        (array, value, guest_type),
        'for (uint32_t %s = 0; %s < %s.size(); ++%s) {' %
        (index, index, value, index),
    ]
    if m.is_indirect_struct(element):
      lines.append('WriteStruct(writer, %s, %s);' % (at, item))
    elif m.is_var_array(element) and not m.is_plain(m.strip(element).element):
      inner, inner_array = self._write_array(item, element, base, depth + 1)
      lines += inner
      lines.append('writer.Write(%s, %s{%s, %s});' %
                   (at, guest_type, inner_array, _count(item)))
    else:
      lines.append('writer.Write(%s, %s%s);' %
                   (at, guest_type, self._pair(item, element)))
    return lines + ['}'], array

  def _write_members(self, target, layout, at, members):
    """The statements that fill `target`, a local struct with the layout
        `layout`, from the members of `value`, and append their data to the
        payload. And the statements for after `target` is written at `at`:
        a member that is an indirect struct is written there, in place."""
    lines = []
    after = []
    for member in members:
      t = member.type
      place = '%s.%s' % (target, member.name)
      value = 'value.' + member.name
      if m.is_indirect_struct(t):
        after.append('WriteStruct(writer, %suint32_t{offsetof(%s, %s)}, %s);' %
                     (at, layout, member.name, value))
      elif m.is_string(t) or (m.is_var_array(t) and
                              m.is_plain(m.strip(t).element)):
        lines.append('%s = %s;' % (place, self._pair(value, t)))
      elif m.is_var_array(t):
        inner, array = self._write_array(value, t, member.name, 0)
        lines += inner
        lines.append('%s = {%s, %s};' % (place, array, _count(value)))
      elif m.is_optional(t):
        # 0 if there is no value. Else the value is in the data: a plain one
        # is copied there, and an indirect struct is written there, with its
        # own data after it. A parameter is a pointer already, and a field
        # is a std::optional.
        inner = m.strip(t).inner
        guest_type = _guest_type(inner)
        lines += ['%s = {0};' % place, 'if (%s) {' % value]
        if m.is_indirect_struct(inner):
          lines += [
              '%s = {writer.Reserve(sizeof(%s))};' % (place, guest_type),
              'WriteStruct(writer, %s.address, *%s);' % (place, value)
          ]
        else:
          pointer = value if isinstance(member, m.Param) else '&*' + value
          lines.append('%s = {writer.Append(%s, sizeof(%s))};' %
                       (place, pointer, guest_type))
        lines.append('}')
      else:
        lines.append('%s = %s;' % (place, value))
    return lines, after

  def _struct_payload(self, decl):
    """DataSize and WriteStruct for an indirect struct that is sent
        (R16.41)."""
    name = m.type_name(decl)
    lines = [
        '// The bytes that `value` needs in the data of a payload.',
        'size_t DataSize(const %s& value) {' % name, 'size_t size_ = 0;'
    ]
    for field in decl.fields:
      lines += self._size_lines('value.' + field.name, field.type)
    lines += ['return size_;', '}', '']
    fill, after = self._write_members('guest_', 'guest::' + name, 'address + ',
                                      decl.fields)
    lines += [
        "// Writes `value` at `address`, which is in the guest's memory and "
        'in a', '// payload, and its data at the end of that payload.',
        'void WriteStruct(PayloadWriter& writer, uint32_t address, '
        'const %s& value) {' % name,
        'guest::%s guest_;' % name
    ]
    return lines + fill + ['writer.Write(address, guest_);'] + after + ['}']

  def _params_payload(self, decl):
    """For an export or a callback type with a payload (R16.37): the struct
        of its parameters, the header of its payload, and PayloadSize and
        WriteParams for the parameters."""
    params_name, header_name = _payload_names(decl)
    function = ('Run' + m.type_name(decl)
                if decl.kind == 'callback type' else m.function_name(decl))
    lines = c.paragraph('The parameters of %s(), as host code passes them.' %
                        function) + ['struct %s {' % params_name]
    for param in decl.params:
      lines.append('%s %s;' % (_param_type(param), param.name))
    lines += ['};'] + c.paragraph(
        'The header of its payload: the parameters, as they are in the '
        "guest's memory.") + ['struct %s {' % header_name]
    for param in decl.params:
      lines.append(
          _member(_guest_type(param.type), param.type, param.name) + ';')
    lines += [
        '};',
        'static_assert(sizeof(%s) == %d && alignof(%s) == %d);' %
        (header_name, decl.header_size, header_name, decl.header_align), '',
        '// The size of the payload: the header, and the data.',
        'size_t PayloadSize(const %s& value) {' % params_name,
        'size_t size_ = PayloadAlign(sizeof(%s));' % header_name
    ]
    for param in decl.params:
      lines += self._size_lines('value.' + param.name, param.type)
    lines += ['return size_;', '}', '']
    fill, after = self._write_members('header_', header_name,
                                      'header_address_ + ', decl.params)
    lines += [
        '// Writes the parameters into a payload. It makes room for the '
        'header, which',
        '// is the first thing in the payload, and then does what '
        'WriteStruct() does',
        '// for a struct: it fills the header, with its data after it, and '
        'writes it.',
        'void WriteParams(PayloadWriter& writer, const %s& value) {' %
        params_name,
        '%s header_;' % header_name,
        'const uint32_t header_address_ = writer.Reserve(sizeof(header_));'
    ]
    return lines + fill + ['writer.Write(header_address_, header_);'
                          ] + after + ['}']

  def _call_guest(self, decl, env, raw_function, first=()):
    """The body of the function of an export, or of the function that a
        callback runs (R16.37)."""
    lines = [
        'WasmEnv* instance_ = %s.get();' % env,
        'if (!instance_) { return%s; }' % _zero(decl.result),
        'DCHECK(instance_->BeginExport());',
    ]
    arguments = ['*instance_'] + list(first)
    if decl.has_payload:
      arguments.append('static_cast<uint32_t>(size_)')
    else:
      arguments += [_to_wasm(param.name, param.type) for param in decl.params]
    call = 'raw::%s(%s)' % (raw_function, ', '.join(arguments))
    # The instance can be dead or gone when the guest has run: `env` is null
    # then, and `instance_` is not used.
    end = 'DCHECK(!%s || instance_->EndExport());' % env
    if decl.result is None:
      call_lines = [call + ';']
      return_lines = []
    else:
      call_lines = ['const %s result_ = %s;' % (_raw_result_type(decl), call)]
      return_lines = ['return %s;' % _from_wasm('result_', decl.result)]
    if not decl.has_payload:
      return lines + call_lines + [end] + return_lines
    params_name, _ = _payload_names(decl)
    lines += [
        'const %s params_{%s};' %
        (params_name, ', '.join(param.name for param in decl.params)),
        'const size_t size_ = PayloadSize(params_);',
        # The fast path makes the call and returns, so that only the slow
        # path, after it, has the callback and ClearPayload().
        'if (size_ <= instance_->payload_capacity()) {',
        "// The payload fits the guest's buffer: it is written there now, "
        'and the',
        '// guest calls no take.',
        'PayloadWriter& writer_ = instance_->StartPayloadWrite();',
        'WriteParams(writer_, params_);',
        'DCHECK(writer_.size() == size_);',
    ] + call_lines + [end] + (return_lines or ['return;']) + [
        '}',
        '// It does not fit: take writes it, during the call. The callback '
        'has the',
        '// address of `params_`: the env drops it below, before `params_` '
        'is gone.',
        'instance_->KeepPayloadForTake(size_, base::BindOnce('
        '[](const %s* value_, PayloadWriter& writer_) {' % params_name,
        'WriteParams(writer_, *value_);',
        '}, base::Unretained(&params_)));',
    ] + call_lines + [
        '// The env drops a payload that the guest did not take. A dead '
        'instance',
        '// has done so already (Fault()).',
        'if (%s) { instance_->ClearPayload(); }' % env,
        end,
    ]
    return lines + return_lines

  def _export(self, decl):
    name = m.function_name(decl)
    return (c.echo(decl.text) +
            ['%s %s(%s) {' % (_result_type(decl), name, _host_params(decl))] +
            self._call_guest(decl, 'env', name) + ['}'])

  def _run_callback(self, decl):
    """The function that a callback of a callback type runs (R16.39)."""
    params = _host_params(decl, 'const WasmEnvPtr& env_, uint32_t id_')
    return (
        c.echo(decl.text) +
        ['%s Run%s(%s) {' %
         (_result_type(decl), m.type_name(decl), params)] + self._call_guest(
             decl, 'env_', m.function_name(decl.run_function), ['id_']) + ['}'])
