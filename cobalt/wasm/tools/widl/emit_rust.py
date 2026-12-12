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
"""The Rust emitter: writes the guest binding of Part V of the specification.

For each interface it writes `<interface>.rs`, `<interface>_raw.rs` and
`<interface>_glue.rs` (R17.1), and once `lib.rs` (R17.2). The text is not
laid out here: rustfmt does that afterwards.
"""

# The text that this file builds is C++, Rust or JSON, with braces of its own,
# so it is formatted with `%`, not with f-strings.
# pylint: disable=consider-using-f-string

from widl import emit_common as c
from widl import model as m

_NUMBER = {
    'int32_t': 'i32',
    'uint32_t': 'u32',
    'int64_t': 'i64',
    'uint64_t': 'u64',
    'float': 'f32',
    'double': 'f64',
    'uint8_t': 'u8',
    'bool': 'bool',
}
# The Rust type of a Wasm value in a raw item (R17.26).
_RAW_TYPE = {'i32': 'u32', 'i64': 'u64', 'f32': 'f32', 'f64': 'f64'}


class _File:
  """The text of one generated file, and what it uses of other files."""

  def __init__(self, emitter, interface, module):
    self.emitter = emitter
    self.interface = interface
    self.module = module  # the name of this file's module
    self.uses = set()  # (module path, name or None)

  def use(self, path, name=None):
    if path != 'crate::' + self.module:
      self.uses.add((path, name))

  # -- Types --

  def name(self, decl):
    """The generated name of a type, which this file then uses."""
    self.use('crate::' + decl.interface.name, m.type_name(decl))
    return m.type_name(decl)

  def type(self, t, lifetime):
    """The Rust type of a field or an element (R17.9). `lifetime` is
        "'a " inside a struct, and '' in a parameter, where the lifetime of a
        reference is not written and that of a struct is `'_`."""
    while isinstance(t, m.Alias):
      if t.decl.has_alias:
        return self.name(t.decl)
      t = t.target
    if isinstance(t, m.Prim):
      if t.name == 'string':
        return '&%sstr' % lifetime
      return _NUMBER[t.name]
    if isinstance(t, m.FixedArray):
      return '[%s; %d]' % (self.type(t.element, lifetime), t.count)
    if isinstance(t, m.VarArray):
      return '&%s[%s]' % (lifetime, self.type(t.element, lifetime))
    name = self.name(t.decl)
    if isinstance(t, m.StructType) and not t.decl.is_plain:
      name += '<%s>' % (lifetime.strip() or "'_")
    return name

  def param_type(self, param):
    """The Rust type of a parameter of the API (R17.13, R17.22)."""
    t = param.type
    if param.is_star:
      if m.is_var_array(t):
        return '&mut [%s]' % self.type(m.strip(t).element, '')
      return '&mut ' + self.type(t, '')
    if m.is_scalar(t) or m.is_string(t) or m.is_var_array(t):
      return self.type(t, '')
    return '&' + self.type(t, '')

  def result(self, decl):
    if decl.result is None:
      return ''
    return ' -> ' + self.type(decl.result, '')

  def params(self, decl):
    return ', '.join('%s: %s' % (param.name, self.param_type(param))
                     for param in decl.params)

  def closure(self, decl):
    """The type of the closure of a callback type (R17.17)."""
    return 'impl FnMut(%s)%s + \'static' % (', '.join(
        self.param_type(param) for param in decl.params), self.result(decl))

  # -- The file --

  def text(self, first_comment, body, doc=()):
    lines = c.license_lines()
    lines += c.paragraph(first_comment, '//! ') + c.regen_lines('//! ')
    if doc:
      lines += [''] + c.comment_lines(doc)
    if not body:
      return '\n'.join(lines) + '\n'
    modules = {}
    for path, name in self.uses:
      modules.setdefault(path, set()).add(name)
    core = []
    crate = []
    for path in sorted(modules):
      names = sorted(name for name in modules[path] if name)
      out = core if path.startswith('core::') else crate
      if None in modules[path]:
        out.append('use %s;' % path)
      if len(names) == 1:
        out.append('use %s::%s;' % (path, names[0]))
      elif names:
        out.append('use %s::{%s};' % (path, ', '.join(names)))
    for group in (core, crate):
      if group:
        lines += [''] + group
    return '\n'.join(lines + body) + '\n'


def _raw_params(decl, first=()):
  return ', '.join(
      list(first) +
      ['%s: %s' % (name, _RAW_TYPE[wasm]) for wasm, name in decl.wasm_params])


def _raw_result(decl):
  return ' -> ' + _RAW_TYPE[decl.wasm_results[0]] if decl.wasm_results else ''


def _to_wasm(expr, t):
  """A scalar of app code as a Wasm value (R17.36, R17.37)."""
  name = m.strip(t).name if m.is_prim(t) else None
  if m.is_enum(t) or name in ('bool', 'int32_t'):
    return expr + ' as u32'
  if name == 'int64_t':
    return expr + ' as u64'
  return expr


def _from_wasm(file, expr, t):
  """A Wasm value as a scalar of app code (R17.36, R17.37)."""
  if m.is_enum(t):
    return '%s::from_raw(%s)' % (file.name(m.strip(t).decl), expr)
  name = m.strip(t).name
  if name == 'bool':
    return expr + ' != 0'
  if name == 'int32_t':
    return expr + ' as i32'
  if name == 'int64_t':
    return expr + ' as i64'
  return expr


def _needs_resolving(t):
  return m.is_indirect(t)


class RustEmitter:
  """Writes the Rust files of every interface, and `lib.rs`."""

  def __init__(self, model, support_modules=(), support_dir=None):
    self.model = model
    self.support_modules = sorted(support_modules)
    # Where the support files are, from the directory of `lib.rs`. None if
    # they are in that directory.
    self.support_dir = support_dir

  def files(self):
    """The files of the binding crate: name -> text."""
    out = {}
    for interface in self.model.interfaces:
      if not interface.has_declarations:
        continue
      name = interface.name
      out[name + '.rs'] = self._api(interface)
      out[name + '_raw.rs'] = self._raw(interface)
      out[name + '_glue.rs'] = self._glue(interface)
    out['lib.rs'] = self._lib()
    return out

  @staticmethod
  def _source(interface):
    return interface.file.source.name.split('/')[-1]

  # ---- lib.rs (R17.2) ----

  def _lib(self):
    lines = c.license_lines()
    lines += c.paragraph(
        'Generated, once for all IDL files. The crate of the guest '
        'binding: the support code and the generated files of every '
        'interface. It uses `core` and `alloc` only, so it builds with '
        'or without the standard library.', '//! ')
    lines += c.regen_lines('//! ', all_files=True)
    lines += ['#![no_std]', '', 'extern crate alloc;', '']
    lines += c.paragraph(
        "Support code. App code can't use it (R17.6). The interfaces of "
        'a build need not use all of it.')
    for module in self.support_modules:
      lines.append('#[allow(dead_code)]')
      if self.support_dir:
        lines.append('#[path = "%s/%s.rs"]' % (self.support_dir, module))
      lines.append('mod %s;' % module)
    lines.append('')
    lines += c.paragraph(
        'Generated, three files for each interface. App code sees '
        '`<interface>.rs` only: `<interface>_raw.rs` and '
        '`<interface>_glue.rs` are private.')
    names = sorted(interface.name
                   for interface in self.model.interfaces
                   if interface.has_declarations)
    for name in names:
      lines += [
          'pub mod %s;' % name,
          'mod %s_glue;' % name,
          'mod %s_raw;' % name
      ]
    return '\n'.join(lines) + '\n'

  # ---- <interface>.rs: the API (17.3 to 17.6) ----

  def _api(self, interface):
    file = _File(self, interface, interface.name)
    glue = interface.name + '_glue'
    body = []
    previous = None
    for decl in interface.decls:
      lines = self._api_type(file, decl, glue)
      if (lines and decl.kind in ('constant', 'typedef') and
          decl.kind == previous and not decl.doc):
        lines = lines[1:]
      if lines:
        previous = decl.kind
      body += lines
    if not interface.is_runtime:
      if interface.imports:
        body += ['', '// Imports: app code calls these.']
      for decl in interface.imports:
        file.use('crate::' + glue)
        body += [''] + c.comment_lines(decl.doc) + c.echo(decl.text)
        body += [
            'pub fn %s(%s)%s {' %
            (m.function_name(decl), file.params(decl), file.result(decl)),
            '%s::%s(%s)' % (glue, m.function_name(decl), ', '.join(
                param.name for param in decl.params)),
            '}',
        ]
      if interface.exports:
        body.append('')
        body += c.paragraph(
            'Exports: the app implements this trait for a type of '
            'its own, and invokes `cobalt_%s_exports!` once with '
            'that type.' % interface.name)
        body.append('pub trait %s {' % m.exports_trait_name(interface))
        for decl in interface.exports:
          body += c.comment_lines(decl.doc) + c.echo(decl.text, 4)
          body.append(
              'fn %s(%s)%s;' %
              (m.function_name(decl), file.params(decl), file.result(decl)))
        body += ['}', '', 'pub use crate::cobalt_%s_exports;' % interface.name]
    return file.text(
        'Generated from %s. The API of the interface `%s`, for app '
        'code.' % (self._source(interface), interface.name), body,
        interface.doc)

  @staticmethod
  def _trailing(item):
    return ' // ' + item.trailing if item.trailing else ''

  def _api_type(self, file, decl, glue):
    doc = [''] + c.comment_lines(decl.doc)
    if decl.kind == 'constant':
      type_ = ('&str'
               if decl.type_name == 'string' else _NUMBER[decl.type_name])
      return doc + [
          'pub const %s: %s = %s;%s' %
          (m.const_name(decl), type_, c.rust_literal(decl),
           self._trailing(decl))
      ]
    name = m.type_name(decl)
    if decl.kind == 'typedef':
      if not decl.has_alias:
        return []
      return doc + [
          'pub type %s = %s;%s' %
          (name, file.type(decl.type, ''), self._trailing(decl))
      ]
    if decl.kind == 'enum':
      lines = doc + [
          '#[repr(u32)]', '#[derive(Clone, Copy, PartialEq, Eq, Debug)]',
          'pub enum %s {' % name
      ]
      for item in decl.enumerators:
        lines += c.comment_lines(item.doc)
        lines.append('%s = %d,%s' %
                     (m.variant_name(item), item.value, self._trailing(item)))
      return lines + ['}']
    if decl.kind == 'struct':
      lifetime = '' if decl.is_plain else "<'a>"
      lines = doc + [
          '#[repr(C)]', '#[derive(Clone, Copy, Debug)]',
          'pub struct %s%s {' % (name, lifetime)
      ]
      for field in decl.fields:
        lines += c.comment_lines(field.doc)
        lines.append(
            'pub %s: %s,%s' %
            (field.name, file.type(field.type, "'a "), self._trailing(field)))
      return lines + ['}']
    if decl.kind == 'callback type':
      file.use('crate::' + glue)
      return doc + c.echo(decl.text) + [
          'pub struct %s {' % name,
          'pub(crate) id: u32,',
          '}',
          '',
          'impl %s {' % name,
          'pub fn new(f: %s) -> %s {' % (file.closure(decl), name),
          '%s::new_%s(f)' % (glue, m.function_name(decl)),
          '}',
          '}',
      ]
    return []

  # ---- <interface>_raw.rs: the raw ABI (17.7) ----

  def _raw(self, interface):
    file = _File(self, interface, interface.name + '_raw')
    glue = interface.name + '_glue'
    body = []
    structs = interface.of_kind('struct')
    enums = interface.of_kind('enum')
    if structs:
      file.use('core::mem', 'offset_of')
      body.append('')
      body += c.paragraph(
          'Layouts of the structs: the size, the alignment, where '
          'each field is, and that an array of the struct is passed '
          'as an address and a count (`wire.rs`).')
    for decl in structs:
      name = file.name(decl)
      file.use('crate::wire', 'assert_slice_layout')
      body += [
          'const _: () = {',
          'assert!(size_of::<%s>() == %d && align_of::<%s>() == %d);' %
          (name, decl.size, name, decl.align),
      ]
      for field in decl.fields:
        body.append('assert!(offset_of!(%s, %s) == %d);' %
                    (name, field.name, field.offset))
      body += ['assert_slice_layout::<%s>(&[]);' % name, '};']
    if enums:
      body.append('')
      body += c.paragraph(
          'The enums: an array of the enum is passed as an address '
          'and a count too.')
    for decl in enums:
      file.use('crate::wire', 'assert_slice_layout')
      body.append('const _: () = assert_slice_layout::<%s>(&[]);' %
                  file.name(decl))
    if interface.imports:
      body += [
          '', '// Imports: the Wasm imports of the guest module.',
          '#[link(wasm_import_module = "cobalt_%s")]' % interface.name,
          'unsafe extern "C" {'
      ]
      for decl in interface.imports:
        body += [
            '#[link_name = "%s"]' % decl.name,
            'pub(crate) fn %s(%s)%s;' %
            (m.function_name(decl), _raw_params(decl), _raw_result(decl)),
        ]
      body.append('}')
    if interface.exports:
      body.append('')
      if interface.is_runtime:
        body += c.paragraph(
            'Exports: the Wasm exports of the guest module. These '
            'are the run functions (R13.6).')
      else:
        body += c.paragraph(
            'Exports: the Wasm exports of the guest module. They '
            'are always defined.')
    for index, decl in enumerate(interface.exports):
      file.use('crate::' + glue)
      name = m.function_name(decl)
      body += [''] if index else []
      body += [
          '#[unsafe(no_mangle)]',
          'pub extern "C" fn %s(%s)%s {' %
          (name, _raw_params(decl), _raw_result(decl)),
          '%s::%s(%s)' %
          (glue, name, ', '.join(name for _, name in decl.wasm_params)),
          '}',
      ]
    return file.text(
        'Generated from %s. The raw ABI of the interface `%s` (Part '
        'III): Wasm values and layouts only.' %
        (self._source(interface), interface.name), body)

  # ---- <interface>_glue.rs: the glue (17.8) ----

  def _glue(self, interface):
    file = _File(self, interface, interface.name + '_glue')
    body = []
    enums = interface.of_kind('enum')
    if enums:
      body += [
          '', '// ---- Enums: a value that the host sent '
          '(R17.12) ----'
      ]
    for decl in enums:
      body += [''] + self._from_raw(file, decl)
    structs = [
        decl for decl in interface.of_kind('struct') if not decl.is_plain
    ]
    if structs:
      body += ['', '// ---- Indirect structs: resolved in a payload '
               '----']
    for decl in structs:
      body += [''] + self._resolve(file, decl)
    if interface.is_runtime:
      body += self._registries(file, interface)
    callbacks = interface.of_kind('callback type')
    if callbacks:
      body += ['', '// ---- Callback types ----']
    for decl in callbacks:
      body += [''] + self._callback(file, decl)
    if interface.is_runtime:
      comment = ('Generated from %s. The glue of the interface '
                 '`runtime`: the callbacks in use, and what the run '
                 'functions do.' % self._source(interface))
    else:
      if interface.imports:
        body += ['', '// ---- Imports ----']
      for decl in interface.imports:
        body += [''] + self._import(file, decl)
      if interface.exports:
        body += ['', '// ---- Exports ----']
        body += self._exports(file, interface)
      comment = ('Generated from %s. The glue of the interface `%s`: '
                 'the code between the API (`%s.rs`) and the raw ABI '
                 '(`%s_raw.rs`).' % (self._source(interface), interface.name,
                                     interface.name, interface.name))
    return file.text(comment, body)

  @staticmethod
  def _from_raw(file, decl):
    """`from_raw` of an enum (R17.42)."""
    name = file.name(decl)
    file.use('crate::panics', 'undeclared_enum_value')
    lines = ['impl %s {' % name]
    if not decl.is_checked:
      lines.append('#[allow(dead_code)]')
    lines += [
        'pub(crate) fn from_raw(value_: u32) -> %s {' % name, 'match value_ {'
    ]
    for item in decl.enumerators:
      lines.append('%d => %s::%s,' % (item.value, name, m.variant_name(item)))
    lines += ['_ => undeclared_enum_value("%s", value_),' % name, '}', '}', '}']
    return lines

  def _resolve_code(self, file, place, t, payload):
    """The code that resolves a value in a payload, where it is: `place`
        is its address (the table of R17.37)."""
    if m.is_string(t):
      return 'payload_.resolve_str(%s)' % place
    if m.is_indirect_struct(t):
      return '%s::resolve(%s, %s)' % (file.name(
          m.strip(t).decl), place, payload)
    element = m.strip(t).element
    if m.is_plain(element):
      return 'payload_.resolve_slice(%s)' % place
    return 'payload_.resolve_slice_with(%s, |payload_, element_| %s)' % (
        place, self._resolve_code(file, 'element_', element, 'payload_'))

  def _resolve(self, file, decl):
    """`resolve` of an indirect struct (R17.41)."""
    file.use('crate::payload', 'Payload')
    lines = [
        "impl %s<'_> {" % file.name(decl),
        '/// Resolves the struct at `at_`, in place.',
        '///',
        '/// # Safety',
        '/// `at_` is in `payload_`, and holds the struct as the host '
        'wrote it',
        '/// (R13.11): it is not resolved yet.',
        '#[allow(dead_code)]',
        'pub(crate) unsafe fn resolve(at_: *mut Self, payload_: &mut '
        'Payload) {',
        "// SAFETY: the caller's condition: each field is in the "
        'payload.',
        'unsafe {',
    ]
    for field in decl.fields:
      if _needs_resolving(field.type):
        lines.append(
            self._resolve_code(file, '&raw mut (*at_).%s' %
                               field.name, field.type, 'payload_') + ';')
    return lines + ['}', '}', '}']

  def _take(self, file, decl, what):
    """Takes the payload of an export or a callback, and resolves its
        header (R17.37, step 1). Returns the code, and the arguments for the
        app's function or the closure."""
    file.use('crate::payload', 'Payload')
    members = []
    resolves = []
    arguments = []
    for param in decl.params:
      t = param.type
      at = 'header_.' + param.name
      if m.is_enum(t):
        member = 'u32'
        arguments.append(_from_wasm(file, at, t))
      elif m.is_scalar(t) or m.is_string(t) or m.is_var_array(t):
        member = file.type(t, "'a ")
        arguments.append(at)
      else:
        member = file.type(t, "'a ")
        arguments.append('&' + at)
      members.append('%s: %s,' % (param.name, member))
      if _needs_resolving(t):
        resolves.append(
            self._resolve_code(file, '&raw mut (*at_).%s' %
                               param.name, t, '&mut payload_') + ';')
    has_lifetime = any(_needs_resolving(param.type) for param in decl.params)
    header = "Header_<'_>" if has_lifetime else 'Header_'
    lines = [
        '#[repr(C)]',
        'struct Header_%s {' % ("<'a>" if has_lifetime else '')
    ]
    lines += members + ['}']
    lines.append('const _: () = assert!(size_of::<%s>() == %d && '
                 'align_of::<%s>() == %d);' %
                 (header, decl.header_size, header, decl.header_align))
    if resolves:
      lines += [
          'let mut payload_ = Payload::take(payload_size);',
          '// SAFETY: `Header_` is the header of this %s (R13.11). '
          'Each string and' % what,
          '// array of it is resolved, once, before it is used.',
          'let header_ = unsafe {',
          'let at_ = payload_.header_ptr::<%s>();' % header,
      ]
      lines += resolves
      lines += ['payload_.header::<%s>()' % header, '};']
    else:
      lines += [
          'let payload_ = Payload::take(payload_size);',
          '// SAFETY: `Header_` is the header of this %s (R13.11).' % what,
          'let header_ = unsafe { payload_.header::<%s>() };' % header,
      ]
    return lines, arguments

  def _host_call(self, file, decl, function, what):
    """The body of the glue function of an export, or of the function
        that wraps the closure of a callback (R17.37)."""
    if decl.has_payload:
      lines, arguments = self._take(file, decl, what)
    else:
      lines = []
      arguments = [
          _from_wasm(file, param.name, param.type) for param in decl.params
      ]
    call = '%s(%s)' % (function, ', '.join(arguments))
    if decl.result is None:
      return lines + [call]
    converted = _to_wasm('result_', decl.result)
    if converted == 'result_':
      return lines + [call]
    return lines + ['let result_ = %s;' % call, converted]

  def _callback(self, file, decl):
    """What `new` of a callback type does, and what dropping one does
        (R17.39)."""
    name = file.name(decl)
    file.use('crate::runtime_glue')
    # In `runtime_glue.rs` itself, a registry is named with no path.
    registry = '%sCALLBACKS_%s' % ('' if file.interface.is_runtime else
                                   'runtime_glue::', decl.signature.upper())
    if decl.wasm_params:
      # A tuple of the Wasm parameters after the id.
      pattern = '(%s,): (%s,)' % (', '.join(
          name for _, name in decl.wasm_params), ', '.join(
              _RAW_TYPE[wasm] for wasm, _ in decl.wasm_params))
    else:
      pattern = '()'
    lines = c.echo(decl.text)
    lines += [
        'pub(crate) fn new_%s(mut f_: %s) -> %s {' %
        (m.function_name(decl), file.closure(decl), name),
        'let run_ = move |%s|%s {' % (pattern, _raw_result(decl)),
    ]
    lines += self._host_call(file, decl, 'f_', 'callback type')
    lines += [
        '};',
        '%s { id: %s.register(run_) }' % (name, registry),
        '}',
        '',
        'impl Drop for %s {' % name,
        'fn drop(&mut self) {',
        '%s.unregister(self.id);' % registry,
        '}',
        '}',
    ]
    return lines

  @staticmethod
  def _import(file, decl):
    """The glue function of an import (R17.36)."""
    raw = file.interface.name + '_raw'
    file.use('crate::' + raw)
    arguments = []
    rules = set()
    for param in decl.params:
      t = param.type
      name = param.name
      if param.is_star:
        rules.add('R12.5')
        if m.is_var_array(t):
          rules.add('R12.7')
          arguments += [
              '%s.as_mut_ptr() as u32' % name,
              '%s.len() as u32' % name
          ]
        else:
          rules.add('R12.6')
          arguments.append('%s as *mut %s as u32' % (name, file.type(t, '')))
      elif m.is_scalar(t):
        arguments.append(_to_wasm(name, t))
      elif m.is_callback(t):
        arguments.append(name + '.id')
      else:
        rules |= {'R12.4', 'R12.5'}
        if m.is_string(t) or m.is_var_array(t):
          arguments += ['%s.as_ptr() as u32' % name, '%s.len() as u32' % name]
        elif m.is_fixed_array(t):
          arguments.append('%s.as_ptr() as u32' % name)
        else:
          arguments.append('%s as *const %s as u32' % (name, file.type(t, '')))
    call = 'unsafe { %s::%s(%s) }' % (raw, m.function_name(decl),
                                      ', '.join(arguments))
    lines = c.echo(decl.text)
    lines.append('pub(crate) fn %s(%s)%s {' %
                 (m.function_name(decl), file.params(decl), file.result(decl)))
    if rules:
      lines.append('// SAFETY: the addresses are valid for the call '
                   '(%s).' % ', '.join(sorted(rules)))
    converted = (None if decl.result is None else _from_wasm(
        file, 'result_', decl.result))
    if converted in (None, 'result_'):
      lines.append(call)
    else:
      lines += ['let result_ = %s;' % call, converted]
    return lines + ['}']

  def _exports(self, file, interface):
    """The glue functions of the exports, the app's functions that they
        call, and the macro that defines those (R17.37, R17.38)."""
    trait = m.exports_trait_name(interface)
    lines = ['']
    lines += c.paragraph(
        "The app's functions, one for each export. "
        '`cobalt_%s_exports!` defines them, with these signatures.' %
        interface.name)
    lines.append('unsafe extern "Rust" {')
    for decl in interface.exports:
      lines.append(
          'safe fn __%s(%s)%s;' %
          (m.function_name(decl), file.params(decl), file.result(decl)))
    lines.append('}')
    for decl in interface.exports:
      name = m.function_name(decl)
      lines += [''] + c.echo(decl.text)
      lines.append('pub(crate) fn %s(%s)%s {' %
                   (name, _raw_params(decl), _raw_result(decl)))
      lines += self._host_call(file, decl, '__' + name, 'export')
      lines.append('}')
    # The macro is expanded in the app's crate: it names a generated
    # type by its path from the binding crate, and so uses nothing of
    # this file.
    macro = _File(self, interface, '')
    macro.name = lambda decl: '$crate::%s::%s' % (decl.interface.name,
                                                  m.type_name(decl))
    lines += [
        '',
        '/// Connects the exports of `%s` to the app\'s implementation. '
        'The app' % interface.name,
        '/// invokes it once, with the type that implements `%s`.' % trait,
        '#[macro_export]',
        'macro_rules! cobalt_%s_exports {' % interface.name,
        '($app:ty) => {',
        'const _: () = {',
    ]
    for index, decl in enumerate(interface.exports):
      name = m.function_name(decl)
      params = ', '.join('%s_: %s' % (param.name, macro.param_type(param))
                         for param in decl.params)
      lines += [''] if index else []
      lines += [
          '#[unsafe(no_mangle)]',
          'fn __%s(%s)%s {' % (name, params, macro.result(decl)),
          '<$app as $crate::%s::%s>::%s(%s)' %
          (interface.name, trait, name, ', '.join(
              param.name + '_' for param in decl.params)),
          '}',
      ]
    return lines + ['};', '};', '}']

  @staticmethod
  def _registries(file, interface):
    """`runtime_glue.rs`: the registries of the callbacks, and the glue
        functions of the run functions (R17.43)."""
    if not interface.exports:
      return []
    file.use('crate::callbacks', 'Registry')
    lines = ['']
    lines += c.paragraph(
        'The callbacks in use, by signature (R13.5). The first type is '
        "a tuple of the run function's parameters after the id, and the "
        'second is its result.')

    def registry(decl):
      return 'CALLBACKS_%s' % decl.name[len('run_'):].upper()

    for decl in interface.exports:
      types = ''.join(
          '%s, ' % _RAW_TYPE[wasm] for wasm, _ in decl.wasm_params[1:])
      lines.append(
          'pub(crate) static %s: Registry<(%s), %s> = Registry::new();' %
          (registry(decl), types.rstrip(' '),
           _RAW_TYPE[decl.wasm_results[0]] if decl.wasm_results else '()'))
    lines.append('')
    lines += c.paragraph(
        'The run functions (R13.6). An id that is not in use for the '
        'signature does nothing (R13.8).')
    for index, decl in enumerate(interface.exports):
      names = ''.join('%s, ' % name for _, name in decl.wasm_params[1:])
      lines += [''] if index else []
      lines += [
          'pub(crate) fn %s(%s)%s {' %
          (m.function_name(decl), _raw_params(decl), _raw_result(decl)),
          '%s.run(id, (%s))' % (registry(decl), names.rstrip(' ')),
          '}',
      ]
    return lines
