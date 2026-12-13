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
"""Builds the app of the Wasm fetch demo: fetch_demo.wasm.

  cobalt/demos/content/wasm-fetch-demo/build_app.py

With no option, it builds the Rust crate of app/ for 32-bit WebAssembly with
the Rust toolchain of the source tree, and puts fetch_demo.wasm next to this
script, where the page loads it. The module is checked in: run the script
again, and check the new module in, when app/ or the IDL files of cobalt/wasm
change.

The toolchain of the tree has no Rust standard library for WebAssembly, so
Cargo builds it from the sources that the toolchain has, which is a feature of
Cargo that is not stable (-Zbuild-std). Nothing is downloaded. What Cargo
writes while it builds goes to out/wasm-fetch-demo, or to --work-dir.

The script compares the module that it has built with
cobalt/wasm/gen/host/binding_description.json: each import of a `cobalt_`
namespace is one that the IDL declares, with its Wasm type, and the module has
every export that the IDL declares. A module that fails the check is not one
that this tree's Cobalt instantiates, and the script does not put it next to
itself. With --check the script builds nothing, and checks the module that is
next to it.

Exit status: 0 if the module is built and passes the check, or with --check
if the module that is there passes it, and 1 if not.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys

_NAME = 'build_app'
_DEMO_DIR = os.path.dirname(os.path.realpath(__file__))
# The root of the source tree: this file is
# cobalt/demos/content/wasm-fetch-demo/build_app.py.
_ROOT = os.path.dirname(
    os.path.dirname(os.path.dirname(os.path.dirname(_DEMO_DIR))))

# Paths from the root of the source tree.
_RUST_TOOLCHAIN = 'third_party/rust-toolchain'
_RUST_VENDOR = _RUST_TOOLCHAIN + '/lib/rustlib/src/rust/library/vendor'
_WASM_LD = 'third_party/llvm-build/Release+Asserts/bin/wasm-ld'
_DESCRIPTION = 'cobalt/wasm/gen/host/binding_description.json'
_DEFAULT_WORK_DIR = 'out/wasm-fetch-demo'

_TARGET = 'wasm32-unknown-unknown'
_MODULE = 'fetch_demo.wasm'
# The namespace of the imports that the page gives: worker.js.
_PAGE_NAMESPACE = 'demo'

_VALUE_TYPES = {0x7f: 'i32', 0x7e: 'i64', 0x7d: 'f32', 0x7c: 'f64'}
# The kinds of an import or an export that is not a function.
_KINDS = {1: 'table', 2: 'memory', 3: 'global'}


def _error(message):
  print(f'{_NAME}: error: {message}', file=sys.stderr)


def build(work_dir):
  """Builds the app. Returns the path of the module that Cargo has made, in
    `work_dir`, or None if the build fails."""
  cargo = os.path.join(_ROOT, _RUST_TOOLCHAIN, 'bin', 'cargo')
  vendor = os.path.join(_ROOT, _RUST_VENDOR)
  wasm_ld = os.path.join(_ROOT, _WASM_LD)
  for path in (cargo, vendor, wasm_ld):
    if not os.path.exists(path):
      _error(f"'{path}' does not exist: the source tree has to have its "
             'Rust and Clang toolchains (gclient sync)')
      return None
  # Cargo finds the crates that the standard library uses among those that
  # the toolchain has: there is no network.
  cargo_home = os.path.join(work_dir, 'cargo_home')
  os.makedirs(cargo_home, exist_ok=True)
  with open(
      os.path.join(cargo_home, 'config.toml'), 'w', encoding='utf-8') as f:
    f.write('[source.crates-io]\n'
            'replace-with = "vendored"\n'
            '[source.vendored]\n'
            f'directory = {json.dumps(vendor)}\n')
  rustflags = [
      '-Clinker=' + wasm_ld,
      '-Dwarnings',
      # The module has paths of source files, in the messages of panics.
      # They are paths from the root of the source tree, so that the module
      # says nothing of the machine that built it.
      f'--remap-path-prefix={_ROOT}=.',
  ]
  # What the shell of the caller has for Cargo and for the Rust compiler, such
  # as RUSTFLAGS or RUSTC_WRAPPER, is not for this build: the module depends
  # on the source tree only.
  env = {
      name: value
      for name, value in os.environ.items()
      if not name.startswith(('CARGO', 'RUST'))
  }
  toolchain_bin = os.path.join(_ROOT, _RUST_TOOLCHAIN, 'bin')
  env.update({
      'PATH': toolchain_bin + os.pathsep + env.get('PATH', ''),
      'RUSTC': os.path.join(toolchain_bin, 'rustc'),
      # -Zbuild-std is not stable.
      'RUSTC_BOOTSTRAP': '1',
      'CARGO_HOME': cargo_home,
      'CARGO_TARGET_DIR': os.path.join(work_dir, 'target'),
      'CARGO_ENCODED_RUSTFLAGS': '\x1f'.join(rustflags),
  })
  app_dir = os.path.join(_DEMO_DIR, 'app')
  status = subprocess.run([
      cargo, 'build', '--release', '--offline', '--locked', '--target', _TARGET,
      '-Zbuild-std=std,panic_abort'
  ],
                          cwd=app_dir,
                          env=env,
                          check=False).returncode
  if status != 0:
    _error('cargo failed')
    return None
  built = os.path.join(work_dir, 'target', _TARGET, 'release', _MODULE)
  with open(built, 'rb') as f:
    if _ROOT.encode() in f.read():
      _error(f"'{built}' has the path of this source tree in it")
      return None
  return built


class _Reader:
  """Reads the numbers and the names of a part of a Wasm module."""

  def __init__(self, data):
    self.data = data
    self.position = 0

  def at_end(self):
    return self.position >= len(self.data)

  def byte(self):
    self.position += 1
    return self.data[self.position - 1]

  def bytes(self, size):
    self.position += size
    if self.position > len(self.data):
      raise IndexError('the module ends too early')
    return self.data[self.position - size:self.position]

  def u32(self):
    """An unsigned number in LEB128."""
    result = shift = 0
    while True:
      byte = self.byte()
      result |= (byte & 0x7f) << shift
      if not byte & 0x80:
        return result
      shift += 7

  def name(self):
    return self.bytes(self.u32()).decode('utf-8')

  def value_types(self):
    return [_VALUE_TYPES[self.byte()] for _ in range(self.u32())]

  def limits(self):
    flags = self.byte()
    self.u32()
    if flags & 1:
      self.u32()


def _imports_and_exports(data):
  """The imports and the exports of a Wasm module, as
    ({(namespace, name): type}, {name: type}). The type of a function is
    (parameters, results), each a list of names of Wasm value types. The type
    of anything else is its kind: 'table', 'memory' or 'global'."""
  if data[:8] != b'\0asm\x01\0\0\0':
    raise ValueError('not a Wasm module')
  reader = _Reader(data[8:])
  types = []
  # The type of each function of the module: the imports come first.
  functions = []
  imports = {}
  exports = {}
  while not reader.at_end():
    section_id = reader.byte()
    section = _Reader(reader.bytes(reader.u32()))
    if section_id == 1:
      for _ in range(section.u32()):
        if section.byte() != 0x60:
          raise ValueError('a type that is not of a function')
        types.append((section.value_types(), section.value_types()))
    elif section_id == 2:
      for _ in range(section.u32()):
        key = (section.name(), section.name())
        kind = section.byte()
        if kind == 0:
          imports[key] = types[section.u32()]
          functions.append(imports[key])
        elif kind == 1:
          section.byte()
          section.limits()
        elif kind == 2:
          section.limits()
        elif kind == 3:
          section.bytes(2)
        else:
          raise ValueError(f'an import of the kind {kind}')
        if kind != 0:
          imports[key] = _KINDS[kind]
    elif section_id == 3:
      functions += [types[section.u32()] for _ in range(section.u32())]
    elif section_id == 7:
      for _ in range(section.u32()):
        name = section.name()
        kind = section.byte()
        index = section.u32()
        if kind == 0:
          exports[name] = functions[index]
        else:
          exports[name] = _KINDS.get(kind, kind)
  return imports, exports


def check(module):
  """Compares the Wasm module in the file `module` with the binding
    description of the tree. Returns whether it is one that the Cobalt of
    this tree instantiates."""
  try:
    with open(module, 'rb') as f:
      data = f.read()
    with open(os.path.join(_ROOT, _DESCRIPTION), encoding='utf-8') as f:
      description = json.load(f)
    imports, exports = _imports_and_exports(data)
  except (OSError, ValueError, IndexError, KeyError) as e:
    _error(f"can't read '{module}' or '{_DESCRIPTION}': {e}")
    return False

  def wasm_type(function):
    return (function['params'], function['results'])

  declared_imports = {}
  declared_exports = {}
  for interface in description['interfaces']:
    for function in interface['imports']:
      declared_imports[(interface['namespace'],
                        function['name'])] = wasm_type(function)
    for function in interface['exports']:
      declared_exports[function['name']] = wasm_type(function)

  problems = []
  for (namespace, name), function in sorted(imports.items()):
    if namespace == _PAGE_NAMESPACE:
      # The page gives functions only: worker.js.
      if isinstance(function, str):
        problems.append(f'it imports the {function} {namespace}.{name}')
      continue
    if (namespace, name) not in declared_imports:
      problems.append(f'it imports {namespace}.{name}, which the IDL does '
                      'not declare')
    elif declared_imports[(namespace, name)] != function:
      problems.append(f'it imports {namespace}.{name} with another type than '
                      'the IDL declares')
  for name, function in sorted(declared_exports.items()):
    if exports.get(name) != function:
      problems.append(f'it does not export {name} as the IDL declares it')
  if exports.get('memory') != 'memory':
    problems.append('it does not export its memory')
  for problem in problems:
    _error(f"'{module}': {problem}")
  if problems:
    return False
  cobalt_imports = sum(
      1 for namespace, _ in imports if namespace != _PAGE_NAMESPACE)
  print(f'{_NAME}: {_MODULE}: {len(data)} bytes, {cobalt_imports} of the '
        f'{len(declared_imports)} Cobalt imports, '
        f'{len(declared_exports)} Cobalt exports')
  return True


def main(argv):
  parser = argparse.ArgumentParser(
      description='Builds the app of the Wasm fetch demo, '
      f'{_MODULE}, and checks it against the IDL of the tree.')
  parser.add_argument(
      '--check',
      action='store_true',
      help='do not build: only check the module that is checked in')
  parser.add_argument(
      '--work-dir',
      default=os.path.join(_ROOT, _DEFAULT_WORK_DIR),
      help='where Cargo writes while it builds (default: '
      f'{_DEFAULT_WORK_DIR} of the source tree)')
  args = parser.parse_args(argv)
  module = os.path.join(_DEMO_DIR, _MODULE)
  if args.check:
    return 0 if check(module) else 1
  built = build(os.path.abspath(args.work_dir))
  if not built or not check(built):
    return 1
  # The module that is checked in changes only for one that passes.
  shutil.copyfile(built, module + '.new')
  os.replace(module + '.new', module)
  return 0


if __name__ == '__main__':
  sys.exit(main(sys.argv[1:]))
