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
"""The IDL generator of the Cobalt Wasm IDL.

Reads a set of IDL files (`.widl`), checks them against the specification,
and writes what the options ask for:

  --host-out-dir     the C++ host binding (Part IV of the specification):
                     <interface>_host.h, <interface>_raw.h, <interface>_glue.cc
  --guest-out-dir    the Rust guest binding (Part V): <interface>.rs,
                     <interface>_raw.rs, <interface>_glue.rs, and lib.rs
  --description-out  the binding description, for the engine generators
  --sources-gni-out  the list of the generated C++ files, for a BUILD.gn file

Every run reads all the IDL files, whatever it writes: the checks need them
all. With no output option, the run only checks the files.

  widl_gen.py --include-root=. \\
      --host-out-dir=cobalt/wasm/gen/host \\
      --guest-out-dir=cobalt/wasm/gen/guest \\
      --rust-support-dir=../../guest \\
      --description-out=cobalt/wasm/gen/host/binding_description.json \\
      cobalt/wasm/idl/*.widl

Exit status: 0 if the files are written, 1 if an IDL file breaks a rule,
2 if the generator can't run (a bad option, a formatter that fails).
"""

# Messages are formatted with `%`, as in the other files of the generators.
# pylint: disable=consider-using-f-string

import argparse
import os
import re
import sys

# This script is in the folder of its package, `widl`. Python's path has to
# have the folder above it, for `from widl import ...`, and not the folder of
# the package itself, which Python puts there for a script: its files have
# names that other modules can have too.
_PACKAGE_DIR = os.path.dirname(os.path.realpath(__file__))
_TOOLS_DIR = os.path.dirname(_PACKAGE_DIR)
if sys.path and os.path.realpath(sys.path[0]) == _PACKAGE_DIR:
  sys.path.pop(0)
if _TOOLS_DIR not in sys.path:
  sys.path.insert(0, _TOOLS_DIR)

# pylint: disable=wrong-import-position
from widl import analyzer
from widl import emit_common
from widl import emit_cpp
from widl import emit_description
from widl import emit_rust
from widl.diagnostics import Reporter
# pylint: enable=wrong-import-position


def _names(text):
  return [name for name in text.split(',') if name]


def _rust_path(text):
  """A path that can be written in a Rust string literal, between two
    quotes, as it is."""
  path = text.rstrip('/')
  if (not path or text.startswith('/') or '"' in path or '\\' in path or
      not path.isprintable()):
    raise argparse.ArgumentTypeError(
        "'%s' is not a path from the directory of lib.rs, with '/' between "
        'its parts' % text)
  return path


_INCLUDE_DIR = re.compile(
    r'[A-Za-z][A-Za-z0-9_.-]*(/[A-Za-z0-9_][A-Za-z0-9_.-]*)*\Z')


def _include_dir(text):
  """A directory as an #include line has it: a path from the root of the
    source tree. It is also written into GN, as a path and as a part of a
    name (G7.6), so it starts with a letter, and its parts have letters,
    digits, '_', '-' and '.' only."""
  path = text.rstrip('/')
  if not _INCLUDE_DIR.match(path) or text.startswith('/'):
    raise argparse.ArgumentTypeError(
        "'%s' is not a path from the root of the source tree, such as "
        "'cobalt/wasm/gen/host'" % text)
  return path


def _parse_args(argv):
  parser = argparse.ArgumentParser(
      description='The IDL generator of the Cobalt Wasm IDL.')
  parser.add_argument(
      'files',
      nargs='+',
      metavar='FILE.widl',
      help='every IDL file of the build')
  parser.add_argument(
      '--include-root',
      default='.',
      help='the directory that the paths of #include '
      'lines are relative to')
  parser.add_argument(
      '--host-out-dir', help='where to write the C++ host binding')
  parser.add_argument(
      '--guest-out-dir', help='where to write the Rust guest binding')
  parser.add_argument(
      '--description-out', help='the file to write the binding description to')
  parser.add_argument(
      '--sources-gni-out',
      help='the file to write the list of the generated C++ files to, as '
      'a GN list of paths from the root of the source tree')
  parser.add_argument(
      '--gen-include-dir',
      type=_include_dir,
      default='cobalt/wasm/gen/host',
      help='the directory of the generated C++ files, as '
      'an #include line has it')
  parser.add_argument(
      '--core-include-dir',
      type=_include_dir,
      default='cobalt/wasm/host/core',
      help='the directory of the C++ support code, as an '
      '#include line has it')
  parser.add_argument(
      '--rust-support-modules',
      type=_names,
      default=['callbacks', 'panics', 'payload', 'wire'],
      help='the modules of the Rust support code, which '
      'lib.rs declares, separated by commas')
  parser.add_argument(
      '--rust-support-dir',
      type=_rust_path,
      help='the directory of the Rust support files, as a path from the '
      'directory of lib.rs, such as "../../guest": lib.rs then names each '
      'file with #[path]. Without it they are in the directory of lib.rs')
  parser.add_argument(
      '--clang-format',
      help='the clang-format to run on '
      'the C++ files; without it they are not laid out')
  parser.add_argument(
      '--clang-format-style',
      default='Chromium',
      help="the value of clang-format's --style")
  parser.add_argument(
      '--rustfmt',
      help='the rustfmt to run on the Rust '
      'files; without it they are not laid out')
  parser.add_argument(
      '--rustfmt-config', help="the rustfmt.toml for rustfmt's --config-path")
  parser.add_argument(
      '--werror', action='store_true', help='a warning fails the run')
  return parser.parse_args(argv)


def _write(directory, files):
  os.makedirs(directory, exist_ok=True)
  for name, text in sorted(files.items()):
    with open(
        os.path.join(directory, name), 'w', encoding='utf-8',
        newline='\n') as f:
      f.write(text)


def main(argv):
  args = _parse_args(argv)
  reporter = Reporter()
  model = analyzer.analyze(args.files, args.include_root, reporter,
                           args.rust_support_modules)
  reporter.print()
  if model is None:
    return 1
  if args.werror and reporter.diagnostics:
    return 1
  formatters = emit_common.Formatters(args.clang_format,
                                      args.clang_format_style, args.rustfmt,
                                      args.rustfmt_config)
  # Everything is generated before anything is written: a run that fails
  # leaves no half-written set of files.
  try:
    host = {}
    emitter = emit_cpp.CppEmitter(model, args.gen_include_dir,
                                  args.core_include_dir)
    if args.host_out_dir:
      host = {
          name: formatters.cpp(text, name)
          for name, text in emitter.files().items()
      }
    sources_gni = None
    if args.sources_gni_out:
      sources_gni = emitter.sources_gni()
    guest = {}
    if args.guest_out_dir:
      emitter = emit_rust.RustEmitter(model, args.rust_support_modules,
                                      args.rust_support_dir)
      guest = {
          name: formatters.rust(text) for name, text in emitter.files().items()
      }
    description = None
    if args.description_out:
      description = emit_description.text(model, args.gen_include_dir)
  except emit_common.FormatError as e:
    print('widl_gen: error: %s' % e, file=sys.stderr)
    return 2
  try:
    if args.host_out_dir:
      _write(args.host_out_dir, host)
    if args.guest_out_dir:
      _write(args.guest_out_dir, guest)
    for path, text in ((args.description_out, description),
                       (args.sources_gni_out, sources_gni)):
      if text is not None:
        directory, name = os.path.split(path)
        _write(directory or '.', {name: text})
  except OSError as e:
    print(
        "widl_gen: error: can't write '%s': %s" % (e.filename, e.strerror),
        file=sys.stderr)
    return 2
  return 0


if __name__ == '__main__':
  sys.exit(main(sys.argv[1:]))
