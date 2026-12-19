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
"""Makes the generated files of the Cobalt Wasm IDL again.

  cobalt/wasm/tools/regen.py

It takes no argument. It runs the IDL generator (widl/widl_gen.py) on every
`*.widl` file of cobalt/wasm/idl/, and the engine generator for V8
(v8_binding/v8_binding_gen.py) on the binding description that the first one
writes, with the formatters of the source tree. It writes:

  cobalt/wasm/gen/host/   the C++ host binding, binding_description.json and
                          sources.gni
  cobalt/wasm/gen/guest/  the Rust guest binding
  cobalt/wasm/gen/v8/     the engine binding for V8, and sources.gni

Each of the three directories has generated files only. This script
generates into a temporary directory, and puts the three directories in place
only after both generators have succeeded: a run that fails changes nothing,
and a file that is no longer generated does not stay.

Exit status: 0 if the files are written, 1 if there is no IDL file or an IDL
file breaks a rule, 2 if a generator can't run or a directory can't be
replaced.
"""

import argparse
import glob
import os
import shutil
import subprocess
import sys
import tempfile

_TOOLS_DIR = os.path.dirname(os.path.realpath(__file__))
# The root of the source tree: this file is cobalt/wasm/tools/regen.py.
_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(_TOOLS_DIR)))

_WIDL_GEN = os.path.join(_TOOLS_DIR, 'widl', 'widl_gen.py')
_V8_BINDING_GEN = os.path.join(_TOOLS_DIR, 'v8_binding', 'v8_binding_gen.py')

# Paths from the root of the source tree.
IDL_DIR = 'cobalt/wasm/idl'
HOST_GEN_DIR = 'cobalt/wasm/gen/host'
GUEST_GEN_DIR = 'cobalt/wasm/gen/guest'
V8_GEN_DIR = 'cobalt/wasm/gen/v8'
# The Rust support files are in cobalt/wasm/guest/. This is the path to them
# from the directory of the generated lib.rs, cobalt/wasm/gen/guest/.
_RUST_SUPPORT_DIR = '../../guest'


def tree_formatters():
  """The formatters of the source tree, as paths from its root:
    (clang-format, rustfmt)."""
  exe = '.exe' if sys.platform == 'win32' else ''
  if sys.platform == 'darwin':
    platform = 'mac_arm64' if os.uname().machine == 'arm64' else 'mac'
  elif sys.platform == 'win32':
    platform = 'win'
  else:
    platform = 'linux64'
  return (f'buildtools/{platform}-format/clang-format{exe}',
          f'third_party/rust-toolchain/bin/rustfmt{exe}')


def _run(script, args, root):
  return subprocess.run(
      [sys.executable, '-B', script] + args, cwd=root, check=False).returncode


def regen(root, clang_format, rustfmt):
  """Makes the generated files of the source tree at `root` again, with the
    two formatters, which are paths from `root`. Returns the exit status."""
  files = sorted(
      os.path.relpath(path, root).replace(os.sep, '/')
      for path in glob.glob(os.path.join(root, IDL_DIR, '*.widl')))
  if not files:
    print(f'regen: error: no IDL files in {IDL_DIR}', file=sys.stderr)
    return 1
  for tool in (clang_format, rustfmt):
    if not os.path.exists(os.path.join(root, tool)):
      print(f"regen: error: '{tool}' does not exist", file=sys.stderr)
      return 2

  directories = (HOST_GEN_DIR, GUEST_GEN_DIR, V8_GEN_DIR)
  # Both generators write into a temporary directory. No generated file has
  # the path of its output directory in it, so the files are the same as if
  # they were written in place.
  with tempfile.TemporaryDirectory() as staging:
    host, guest, v8 = (
        os.path.join(staging, name) for name in ('host', 'guest', 'v8'))
    description = os.path.join(host, 'binding_description.json')
    clang_format_options = [
        '--clang-format=' + clang_format,
        '--clang-format-style=file:.clang-format',
    ]
    # 1 if an IDL file breaks a rule, 2 if the generator can't run.
    status = _run(
        _WIDL_GEN, clang_format_options + [
            '--include-root=.',
            '--host-out-dir=' + host,
            '--gen-include-dir=' + HOST_GEN_DIR,
            '--description-out=' + description,
            '--sources-gni-out=' + os.path.join(host, 'sources.gni'),
            '--guest-out-dir=' + guest,
            '--rust-support-dir=' + _RUST_SUPPORT_DIR,
            '--rustfmt=' + rustfmt,
            '--rustfmt-config=.rustfmt.toml',
        ] + files, root)
    if status != 0:
      return status
    status = _run(
        _V8_BINDING_GEN, clang_format_options + [
            '--description=' + description,
            '--out-dir=' + v8,
            '--gen-include-dir=' + V8_GEN_DIR,
            '--sources-gni-out=' + os.path.join(v8, 'sources.gni'),
        ], root)
    if status != 0:
      return 2
    try:
      for staged, directory in zip((host, guest, v8), directories):
        target = os.path.join(root, directory)
        if os.path.lexists(target):
          shutil.rmtree(target)
        shutil.copytree(staged, target)
    except OSError as e:
      print(
          f"regen: error: can't replace '{directory}': {e.strerror or e}",
          file=sys.stderr)
      return 2
  for directory in directories:
    count = len(os.listdir(os.path.join(root, directory)))
    print(f'regen: {directory}: {count} files')
  return 0


def main(argv):
  parser = argparse.ArgumentParser(
      description='Makes the generated files of the Cobalt Wasm IDL again, '
      f'from the IDL files of {IDL_DIR}.')
  parser.parse_args(argv)
  return regen(_ROOT, *tree_formatters())


if __name__ == '__main__':
  sys.exit(main(sys.argv[1:]))
