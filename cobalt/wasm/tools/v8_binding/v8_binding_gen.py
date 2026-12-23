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
"""The engine generator for V8 of the Cobalt Wasm IDL.

Reads the binding description that the IDL generator writes, and nothing else
of the IDL (E3.2 of cobalt_wasm_idl_engine_binding.md), and writes the engine
binding for V8:

  v8_binding_table.h    the imports and the exports, as the engine layer for
                        V8 needs them to instantiate a guest module
  v8_import_binding.cc  the fast and the slow function of each import, and
                        the definition of GetV8Imports()
  v8_export_binding.cc  the definition of each raw export function

With --sources-gni-out it also writes the list of these files, for a
BUILD.gn file.

  v8_binding_gen.py \\
      --description=cobalt/wasm/gen/host/binding_description.json \\
      --out-dir=cobalt/wasm/gen/v8

Exit status: 0 if the files are written, 1 if the binding description is not
one that this generator understands, 2 if the generator can't run.

This generator shares no code with the IDL generator: the binding
description is the whole contract between the two. `description.py` reads
and checks it, and `emit.py` writes the three files and the list of them.
"""

# Messages are formatted with `%`, as in the other files of the generators.
# pylint: disable=consider-using-f-string

import argparse
import os
import re
import subprocess
import sys

# This script is in the folder of its package, `v8_binding`. Python's path
# has to have the folder above it, for `from v8_binding import ...`, and not
# the folder of the package itself, which Python puts there for a script: its
# files have names that other modules can have too.
_PACKAGE_DIR = os.path.dirname(os.path.realpath(__file__))
_TOOLS_DIR = os.path.dirname(_PACKAGE_DIR)
if sys.path and os.path.realpath(sys.path[0]) == _PACKAGE_DIR:
  sys.path.pop(0)
if _TOOLS_DIR not in sys.path:
  sys.path.insert(0, _TOOLS_DIR)

# pylint: disable=wrong-import-position
from v8_binding import description
from v8_binding import emit
# pylint: enable=wrong-import-position


def _format(text, name, clang_format, style):
  if not clang_format:
    return text
  command = [clang_format, '--style=' + style, '--assume-filename=' + name]
  result = subprocess.run(
      command,
      input=text.encode('utf-8'),
      stdout=subprocess.PIPE,
      stderr=subprocess.PIPE,
      check=False)
  if result.returncode != 0:
    raise OSError(result.stderr.decode('utf-8', 'replace').strip())
  return result.stdout.decode('utf-8')


_INCLUDE_DIR = re.compile(
    r'[A-Za-z][A-Za-z0-9_.-]*(/[A-Za-z0-9_][A-Za-z0-9_.-]*)*\Z')


def _include_dir(text):
  """A directory as an #include line has it: a path from the root of the
    source tree. It is also written into GN, as a path and as a part of a
    name (G12.6), so it starts with a letter, and its parts have letters,
    digits, '_', '-' and '.' only."""
  path = text.rstrip('/')
  if not _INCLUDE_DIR.match(path) or text.startswith('/'):
    raise argparse.ArgumentTypeError(
        "'%s' is not a path from the root of the source tree, such as "
        "'cobalt/wasm/gen/v8'" % text)
  return path


def _parse_args(argv):
  parser = argparse.ArgumentParser(
      description='The engine generator for V8 of the Cobalt Wasm IDL.')
  parser.add_argument(
      '--description', required=True, help='the binding description to read')
  parser.add_argument(
      '--out-dir', required=True, help='where to write the engine binding')
  parser.add_argument(
      '--sources-gni-out',
      help='the file to write the list of the three files to, as a GN list '
      'of paths from the root of the source tree')
  parser.add_argument(
      '--gen-include-dir',
      type=_include_dir,
      default='cobalt/wasm/gen/v8',
      help='the directory of the files that this '
      'generator writes, as an #include line has it')
  parser.add_argument(
      '--engine-include-dir',
      type=_include_dir,
      default='cobalt/wasm/v8',
      help='the directory of the engine layer for V8, as '
      'an #include line has it')
  parser.add_argument(
      '--core-include-dir',
      type=_include_dir,
      default='cobalt/wasm/host/core',
      help='the directory of the C++ support code, as an '
      '#include line has it')
  parser.add_argument(
      '--clang-format',
      help='the clang-format to run on '
      'the files; without it they are not laid out')
  parser.add_argument(
      '--clang-format-style',
      default='Chromium',
      help="the value of clang-format's --style")
  return parser.parse_args(argv)


def main(argv):
  args = _parse_args(argv)
  try:
    imports, exports = description.read_description(args.description)
  except description.DescriptionError as e:
    print(
        'v8_binding_gen: error: %s: %s' % (args.description, e),
        file=sys.stderr)
    return 1
  files = {
      'v8_binding_table.h':
          emit.binding_table(exports, args.gen_include_dir),
      'v8_import_binding.cc':
          emit.import_binding(imports, args.gen_include_dir,
                              args.engine_include_dir, args.core_include_dir),
      'v8_export_binding.cc':
          emit.export_binding(exports, args.gen_include_dir,
                              args.engine_include_dir, args.core_include_dir),
  }
  try:
    files = {
        name: _format(text, name, args.clang_format, args.clang_format_style)
        for name, text in files.items()
    }
    # Everything is made before anything is written (G6.1).
    outputs = [(os.path.join(args.out_dir, name), text)
               for name, text in sorted(files.items())]
    if args.sources_gni_out:
      outputs.append(
          (args.sources_gni_out, emit.sources_gni(args.gen_include_dir)))
    for path, text in outputs:
      os.makedirs(os.path.dirname(path) or '.', exist_ok=True)
      with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
  except OSError as e:
    print('v8_binding_gen: error: %s' % e, file=sys.stderr)
    return 2
  return 0


if __name__ == '__main__':
  sys.exit(main(sys.argv[1:]))
