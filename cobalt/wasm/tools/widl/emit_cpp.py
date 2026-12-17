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
"""The C++ emitter: writes the host binding of Part IV of the specification.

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
    (r'\boffsetof\(|\bsize_t i\d+_ =', '<stddef.h>'),
    (r'\bu?int(8|32|64)_t\b', '<stdint.h>'),
    (r'\bmemset\(&wire_', '<string.h>'),
)
_STD_INCLUDES = (
    (r'\bstd::array\b', '<array>'),
    (r'\bstd::string_view\b', '<string_view>'),
)
_PROJECT_INCLUDES = (
    (r'\bDCHECK\(', 'base/check.h'),
    (r'\bbase::span\b', 'base/containers/span.h'),
    (r'\bbase::BindRepeating\b', 'base/functional/bind.h'),
    (r'\bbase::RepeatingCallback\b', 'base/functional/callback.h'),
)
_CORE_INCLUDES = (
    (r'\bPayload\b', 'payload.h'),
    (r'\b(WasmEnv|WasmEnvPtr)\b', 'wasm_env.h'),
    (r'\bPair\b', 'wire.h'),
)
_NOT_IN_GLUE = ('<stdint.h>', '<array>', '<string_view>',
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
  return m.type_name(t.decl)


def _wire_type(t, prefix='wire::'):
  """The C++ type of a field or an element as it is in memory: a pair for
    a string or an array, and the wire struct for an indirect struct."""
  if m.is_string(t) or m.is_var_array(t):
    return prefix + 'Pair'
  if m.is_indirect_struct(t):
    return prefix + m.type_name(m.strip(t).decl)
  return _type(t)


def _member(t, name, wire=False, prefix='wire::'):
  """The declaration of a struct member, without the `;`.

    The struct is one that has the layout of Part III: a plain struct, a
    wire struct, or the header of a payload. A 64-bit number, and a
    fixed-size array of them, gets `alignas(8)` (R16.11). Part III aligns these
    types to 8, and a C++ compiler for 32-bit x86 aligns them to 4 inside a
    struct. A member that is a struct needs nothing here: its own members
    give it its alignment.
    """
  text = '%s %s' % (_wire_type(t, prefix) if wire else _type(t), name)
  element = m.strip(t)
  while isinstance(element, m.FixedArray):
    element = m.strip(element.element)
  if m.is_prim(element, 'int64_t', 'uint64_t', 'double'):
    return 'alignas(8) ' + text
  return text


def _param_type(param):
  """The C++ type of a parameter of a host function (R16.13, R16.24)."""
  t = param.type
  if param.is_star:
    if m.is_var_array(t):
      return 'base::span<%s>' % _type(m.strip(t).element)
    return _type(t) + '*'
  if m.is_scalar(t) or m.is_string(t) or m.is_var_array(t) or m.is_callback(t):
    return _type(t)
  return 'const %s&' % _type(t)


def _result_type(decl):
  return 'void' if decl.result is None else _type(decl.result)


def _raw_result_type(decl):
  return RAW_TYPE[decl.wasm_results[0]] if decl.wasm_results else 'void'


def _host_params(decl, env='const WasmEnvPtr& env'):
  return ', '.join(
      [env] +
      ['%s %s' % (_param_type(param), param.name) for param in decl.params])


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


def _address_of(place):
  if place.startswith('UNSAFE_BUFFERS('):
    return 'UNSAFE_BUFFERS(&' + place[len('UNSAFE_BUFFERS('):]
  return '&' + place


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
      lines = doc + ['struct %s {' % name]
      for field in decl.fields:
        self._note_type(field.type)
        lines += c.comment_lines(field.doc)
        # Only a plain struct has the layout of Part III. The struct
        # of an indirect struct is a view for host code (R16.9).
        member = (
            _member(field.type, field.name) if decl.is_plain else '%s %s' %
            (_type(field.type), field.name))
        lines.append('%s;%s' % (member, self._trailing(field)))
      lines.append('};')
      if decl.is_plain:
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
                'return %s;' % ' && '.join(
                    'IsValid(value.%s)' % field.name for field in fields), '}'
            ]
      return lines
    if decl.kind == 'callback type':
      self._note(decl)
      params = ', '.join(
          '%s %s' % (_param_type(param), param.name) for param in decl.params)
      return doc + c.echo(decl.text) + [
          'using %s = base::RepeatingCallback<%s(%s)>;' %
          (name, _result_type(decl), params)
      ]
    return []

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
    self._deps = set()
    wire_deps = set()
    wire = []
    for decl in interface.of_kind('struct'):
      if decl.is_plain:
        continue
      name = m.type_name(decl)
      wire += ['', 'struct %s {' % name]
      for field in decl.fields:
        if m.is_indirect_struct(field.type):
          wire_deps.add(m.strip(field.type).decl.interface)
        elif not m.is_indirect(field.type):
          self._note_type(field.type)
        wire.append(_member(field.type, field.name, wire=True, prefix='') + ';')
      wire.append('};')
      wire += self._layout_checks(name, decl)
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
    if wire and raw:
      body = (['namespace cobalt::wasm {', '', 'namespace wire {'] + wire +
              ['', '}  // namespace wire', '', 'namespace raw {'] + raw +
              ['', '}  // namespace raw', '}  // namespace cobalt::wasm'])
    elif wire or raw:
      space = 'cobalt::wasm::' + ('wire' if wire else 'raw')
      body = (['namespace %s {' % space] + wire + raw +
              ['', '}  // namespace ' + space])
    else:
      body = []
    own = [self._host_path(other) for other in self._deps]
    own += [
        self._raw_path(other) for other in wire_deps if other is not interface
    ]
    return self._header(
        interface, '_raw.h',
        'The raw ABI of the interface `%s` (Part III): the raw function '
        'of each import and export, and the wire struct of each '
        'indirect struct.' % interface.name, body, own)

  # ---- <interface>_glue.cc ----

  def _glue(self, interface):
    helpers = []
    for decl in interface.received_structs:
      helpers += [''] + self._guest_value(decl)
    for decl in interface.passed_structs:
      helpers += [''] + self._to_wire(decl)
    for decl in interface.taken_callbacks:
      helpers += [''] + self._run_callback(decl)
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
    for decl in interface.received_structs + interface.passed_structs:
      own.add(self._raw_path(decl.interface))
    if interface.taken_callbacks:
      own.add(self._raw_path(self.model.runtime))
    lines += [''] + self._includes(body, own, is_glue=True) + body
    return '\n'.join(lines) + '\n'

  # -- Imports (R16.34 to R16.36) --

  def _raw_import(self, decl):
    fail = 'return;' if decl.result is None else 'return 0;'
    # The two DCHECKs find a bug of the host: an import that runs on another
    # thread, or inside another import. After a fault the function returns
    # with no EndImport(): the instance is dead.
    body = ['DCHECK(env.BeginImport());']
    arguments = ['env.GetWeakPtr()']
    for param in decl.params:
      code, argument = self._import_param(param, fail)
      body += code
      arguments.append(argument)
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

  def _import_param(self, param, fail):
    """The code that checks a parameter of an import, and the argument
        for the host's function (the table of R16.34)."""
    t = param.type
    name = param.name
    local = name + '_'

    def checked(declaration, check, arguments):
      # `check` is the start of the call: a check of WasmEnv, or, for an
      # indirect struct, the overload of GuestValue that the glue has for
      # it (R16.36).
      return [
          declaration,
          'if (!%s%s, &%s)) { %s }' % (check, arguments, local, fail)
      ]

    if param.is_star:
      if m.is_var_array(t):
        return checked(
            'base::span<%s> %s;' % (_type(m.strip(t).element), local),
            'env.GuestArray(', '%s, %s_count' % (name, name)), local
      return checked('%s* %s;' % (_type(t), local), 'env.GuestValue(',
                     name), local
    if m.is_enum(t):
      return [
          'const auto %s = static_cast<%s>(%s);' % (local, _type(t), name),
          'DCHECK(IsValid(%s));' % local
      ], local
    if m.is_scalar(t):
      return [], _from_wasm(name, t)
    if m.is_callback(t):
      return [], 'base::BindRepeating(&Run%s, env.GetWeakPtr(), %s)' % (
          m.type_name(m.strip(t).decl), name)
    if m.is_string(t):
      return checked('std::string_view %s;' % local, 'env.GuestString(',
                     '%s, %s_len' % (name, name)), local
    if m.is_var_array(t):
      element = m.strip(t).element
      if m.is_plain(element):
        code = checked('%s %s;' % (_type(t), local), 'env.GuestArray(',
                       '%s, %s_count' % (name, name))
        return code + _dchecks(local, t), local
      return self._read_array(name, name + '_count', element, name, 0,
                              fail), local
    if m.is_indirect_struct(t):
      return checked('%s %s;' % (_type(t), local), 'GuestValue(env, ',
                     name), local
    code = checked('const %s* %s;' % (_type(t), local), 'env.GuestValue(', name)
    return code + _dchecks('*' + local, t), '*' + local

  def _read_array(self, address, count, element, base, depth, fail):
    """Reads an array whose elements are not plain into a temporary
        array (R16.35). At depth 0 the result is `<base>_`; inside the loop
        of depth n - 1 it is `<base><n>_`."""
    # pylint: disable=too-many-positional-arguments
    level = str(depth) if depth else ''
    wire = '%s_wire%s_' % (base, level)
    data = '%s_data%s_' % (base, level)
    out = '%s%s_' % (base, level)
    index = 'i%d_' % depth
    wire_type = _wire_type(element)
    value_type = _type(element)
    lines = [
        'base::span<const %s> %s;' % (wire_type, wire),
        'if (!env.GuestArray(%s, %s, &%s)) { %s }' %
        (address, count, wire, fail),
        'auto* %s = static_cast<%s*>(env.import_arena().Allocate('
        '%s.size() * sizeof(%s)));' % (data, value_type, wire, value_type),
        'base::span<%s> %s = UNSAFE_BUFFERS(base::span<%s>(%s, '
        '%s.size()));' % (value_type, out, value_type, data, wire),
    ]
    at = '%s[%s]' % (wire, index)
    to = '&%s[%s]' % (out, index)
    if m.is_indirect_struct(element):
      # The index is used in an address: a uint32_t.
      lines.append('for (uint32_t %s = 0; %s < %s.size(); ++%s) {' %
                   (index, index, wire, index))
      lines.append('if (!GuestValue(env, %s + %s * sizeof(%s), %s)) '
                   '{ %s }' % (address, index, wire_type, to, fail))
    else:
      lines.append('for (size_t %s = 0; %s < %s.size(); ++%s) {' %
                   (index, index, wire, index))
      if m.is_string(element):
        lines.append('if (!env.GuestString(%s.address, %s.count, '
                     '%s)) { %s }' % (at, at, to, fail))
      elif m.is_plain(m.strip(element).element):
        lines.append('if (!env.GuestArray(%s.address, %s.count, '
                     '%s)) { %s }' % (at, at, to, fail))
        lines += _dchecks('%s[%s]' % (out, index), element, depth + 1)
      else:
        lines += self._read_array(at + '.address', at + '.count',
                                  m.strip(element).element, base, depth + 1,
                                  fail)
        lines.append('%s[%s] = %s%d_;' % (out, index, base, depth + 1))
    lines.append('}')
    return lines

  def _guest_value(self, decl):
    """The overload of GuestValue for an indirect struct (R16.36)."""
    name = m.type_name(decl)
    fail = 'return false;'
    lines = [
        'bool GuestValue(WasmEnv& env, uint32_t address, %s* out) {' % name,
        'const wire::%s* in_;' % name,
        'if (!env.GuestValue(address, &in_)) { %s }' % fail,
    ]
    for field in decl.fields:
      t = field.type
      at = 'in_->' + field.name
      to = '&out->' + field.name
      if m.is_string(t):
        lines.append('if (!env.GuestString(%s.address, %s.count, '
                     '%s)) { %s }' % (at, at, to, fail))
      elif m.is_var_array(t):
        element = m.strip(t).element
        if m.is_plain(element):
          lines.append('if (!env.GuestArray(%s.address, %s.count, '
                       '%s)) { %s }' % (at, at, to, fail))
          lines += _dchecks('out->' + field.name, t)
        else:
          lines += self._read_array(at + '.address', at + '.count', element,
                                    field.name, 0, fail)
          lines.append('out->%s = %s_;' % (field.name, field.name))
      elif m.is_indirect_struct(t):
        lines.append('if (!GuestValue(env, address + offsetof('
                     'wire::%s, %s), %s)) { %s }' %
                     (name, field.name, to, fail))
      else:
        lines.append('out->%s = %s;' % (field.name, at))
        lines += _dchecks('out->' + field.name, t)
    return lines + ['return true;', '}']

  # -- Exports and callbacks (R16.37 to R16.41) --

  def _put(self, place, value, t, payload, base, depth=0):
    """Puts a value in the payload: sets `place`, which is a member of
        the header, a member of a wire struct, or an element of an array
        that the glue builds (R16.38)."""
    # pylint: disable=too-many-positional-arguments
    if m.is_string(t):
      return ['%s = %s.AppendString(%s);' % (place, payload, value)]
    if m.is_indirect_struct(t):
      return ['%s = ToWire(%s, %s);' % (place, payload, value)]
    if not m.is_var_array(t):
      return ['%s = %s;' % (place, value)]
    element = m.strip(t).element
    if m.is_plain(element):
      return [
          '%s = %s.AppendArray(%s.data(), %s.size(), sizeof(%s));' %
          (place, payload, value, value, _type(element))
      ]
    array = '%s%s_' % (base, depth if depth else '')
    index = 'i%d_' % depth
    wire_type = _wire_type(element)
    lines = [
        'auto* %s = static_cast<%s*>(%s.AllocateArray(%s.size(), '
        'sizeof(%s), %s));' %
        (array, wire_type, payload, value, wire_type, _address_of(place)),
        'for (size_t %s = 0; %s < %s.size(); ++%s) {' %
        (index, index, value, index),
    ]
    lines += self._put('UNSAFE_BUFFERS(%s[%s])' % (array, index),
                       '%s[%s]' % (value, index), element, payload, base,
                       depth + 1)
    return lines + ['}']

  def _to_wire(self, decl):
    """ToWire for an indirect struct (R16.41)."""
    name = m.type_name(decl)
    lines = [
        'wire::%s ToWire(Payload& payload, const %s& value) {' % (name, name),
        'wire::%s wire_;' % name,
        'UNSAFE_BUFFERS(memset(&wire_, 0, sizeof(wire_)));',
    ]
    for field in decl.fields:
      lines += self._put('wire_.' + field.name, 'value.' + field.name,
                         field.type, 'payload', field.name)
    return lines + ['return wire_;', '}']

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
      lines.append('struct Header_ {')
      for param in decl.params:
        lines.append(_member(param.type, param.name, wire=True) + ';')
      lines += [
          '};',
          'static_assert(sizeof(Header_) == %d && alignof(Header_) == '
          '%d);' % (decl.header_size, decl.header_align),
          'Payload& payload_ = instance_->export_payload();',
          'auto* header_ = static_cast<Header_*>('
          'payload_.AllocateHeader(sizeof(Header_)));',
      ]
      for param in decl.params:
        lines += self._put('header_->' + param.name, param.name, param.type,
                           'payload_', param.name)
      arguments.append('payload_.size()')
    else:
      arguments += [_to_wasm(param.name, param.type) for param in decl.params]
    call = 'raw::%s(%s)' % (raw_function, ', '.join(arguments))
    # The instance can be dead or gone when the guest has run: `env` is null
    # then, and `instance_` is not used.
    end = 'DCHECK(!%s || instance_->EndExport());' % env
    if decl.result is None:
      lines += [call + ';', end]
    else:
      lines += [
          'const %s result_ = %s;' % (_raw_result_type(decl), call),
          end,
          'return %s;' % _from_wasm('result_', decl.result),
      ]
    return lines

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
