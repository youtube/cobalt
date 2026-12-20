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
"""Shared helpers for the Cobalt Wasm IDL generator unit tests."""

import contextlib
import io
import os
import sys
import tempfile

sys.dont_write_bytecode = True

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
WIDL_DIR = os.path.dirname(TESTS_DIR)
TOOLS_DIR = os.path.dirname(WIDL_DIR)
TESTDATA_DIR = os.path.join(WIDL_DIR, 'testdata')
ZOO_DIR = os.path.join(TESTDATA_DIR, 'zoo')
WIDE_DIR = os.path.join(TESTDATA_DIR, 'wide')
ERRORS_DIR = os.path.join(TESTDATA_DIR, 'errors')
OK_DIR = os.path.join(TESTDATA_DIR, 'ok')
DEFAULT_RUNTIME_PATH = os.path.join(TESTDATA_DIR, 'runtime.widl')
WIDL_GEN_PATH = os.path.join(WIDL_DIR, 'widl_gen.py')

if TOOLS_DIR not in sys.path:
  sys.path.insert(0, TOOLS_DIR)

# Reason: sys.path must include TOOLS_DIR before importing the package `widl`.
# pylint: disable=wrong-import-position
from widl import widl_gen
from widl import analyzer
from widl import lexer
from widl import parser
from widl.diagnostics import Reporter
from widl.diagnostics import Source
# pylint: enable=wrong-import-position


def runtime_text(extra_exports='', max_cb=5):
  """Returns a minimal valid `runtime.widl` text for inline unit tests."""
  return ('interface runtime {\n'
          'const uint32_t ABI_VERSION_MAJOR = 1;\n'
          'const uint32_t ABI_VERSION_MINOR = 0;\n'
          f'const uint32_t MAX_CALLBACK_PARAMS = {max_cb};\n'
          'typedef ARRAY(uint8_t) Bytes;\n'
          'struct Size { uint32_t width; uint32_t height; };\n'
          'MODULE_IMPORT bool take(uint32_t dst, uint32_t size,\n'
          '                        uint32_t capacity);\n'
          'MODULE_EXPORT uint32_t run_i(uint32_t id);\n'
          'MODULE_EXPORT void run_vi(uint32_t id, uint32_t a0);\n'
          f'{extra_exports}'
          '}\n')


# A small interface with the constructs that most interfaces have: an import
# with a string, an array, `T*`, `ARRAY(T)*`, an enum and a callback; imports
# and exports with each kind of result; an export with a payload.
BASIC_IDL = (
    '#include "runtime.widl"\n'
    'interface demo {\n'
    'const float WHOLE = 4;\n'
    'enum State { IDLE = 0, PLAYING = 1 };\n'
    'struct Info { int64_t position; uint32_t flags; };\n'
    'typedef bool ReadyCallback();\n'
    'MODULE_IMPORT bool load(string url, Bytes data, Info* out,\n'
    '                        ARRAY(uint32_t)* buffer, State s,\n'
    '                        ReadyCallback cb);\n'
    'MODULE_IMPORT State get_state();\n'
    'MODULE_IMPORT void stop();\n'
    'MODULE_EXPORT State on_event(string name, State s, ARRAY(Info) infos);\n'
    'MODULE_EXPORT bool on_tick(uint32_t n);\n'
    '}\n')

# A small interface with every use of `OPTIONAL(T)`: a field, and a parameter
# of an import, of an export and of a callback type, each with a plain struct,
# an indirect struct and a fixed-size array.
OPTIONAL_IDL = ('#include "runtime.widl"\n'
                'interface demo {\n'
                'enum Status { USABLE = 0 };\n'
                'struct Config { Status status; int64_t latency; };\n'
                'struct KeyInfo { Bytes key_id; Status status; };\n'
                'typedef ARRAY(float, 12) Matrix;\n'
                'struct Track { string label; OPTIONAL(KeyInfo) key; '
                'OPTIONAL(Config) config; OPTIONAL(Matrix) matrix; };\n'
                'typedef void TrackCallback(uint32_t player, Track track, '
                'OPTIONAL(Config) config, OPTIONAL(Track) other);\n'
                'MODULE_IMPORT bool set_track(OPTIONAL(Track) track, '
                'OPTIONAL(Config) config, OPTIONAL(ARRAY(Status, 2)) pair, '
                'TrackCallback callback);\n'
                'MODULE_EXPORT void on_track(OPTIONAL(Track) track, '
                'OPTIONAL(Matrix) matrix);\n'
                '}\n')


def lex_text(text, name='test.widl'):
  """Runs `widl.lexer.Lexer` on `text` and returns `(tokens, lexer_obj)`."""
  src = Source(name, text)
  lex = lexer.Lexer(src)
  return lex.tokens(), lex


def parse_text(text, name='test.widl'):
  """Runs `widl.parser.parse` on `text` and returns `(file_node, reporter)`."""
  src = Source(name, text)
  rep = Reporter()
  tree = parser.parse(src, rep)
  return tree, rep


def analyze_files(files_dict,
                  order=None,
                  support_modules=analyzer.DEFAULT_SUPPORT_MODULES):
  """Writes `files_dict` to a temporary dir and runs `analyzer.analyze`."""
  with tempfile.TemporaryDirectory() as tmp:
    for rel, content in files_dict.items():
      full = os.path.join(tmp, rel)
      os.makedirs(os.path.dirname(full), exist_ok=True)
      if isinstance(content, bytes):
        with open(full, 'wb') as f:
          f.write(content)
      else:
        with open(full, 'w', encoding='utf-8', newline='') as f:
          f.write(content)
    names = order if order is not None else list(files_dict.keys())
    paths = [os.path.join(tmp, name) for name in names]
    rep = Reporter()
    mod = analyzer.analyze(paths, tmp, rep, support_modules)
    return mod, rep


def analyze_idl(demo_idl,
                runtime_idl=None,
                extra_files=None,
                support_modules=analyzer.DEFAULT_SUPPORT_MODULES):
  """Analyzes `runtime.widl` and `demo.widl` (plus optional `extra_files`)."""
  files = {'runtime.widl': runtime_idl or runtime_text()}
  if extra_files:
    files.update(extra_files)
  files['demo.widl'] = demo_idl
  return analyze_files(files, support_modules=support_modules)


def analyze_zoo():
  """Analyzes `testdata/zoo` and returns `(model, reporter)`."""
  paths = [
      os.path.join(ZOO_DIR, 'runtime.widl'),
      os.path.join(ZOO_DIR, 'shapes.widl'),
      os.path.join(ZOO_DIR, 'zoo.widl'),
  ]
  rep = Reporter()
  mod = analyzer.analyze(paths, ZOO_DIR, rep)
  return mod, rep


def analyze_wide():
  """Analyzes `testdata/wide` and returns `(model, reporter)`."""
  paths = [
      os.path.join(WIDE_DIR, 'runtime.widl'),
      os.path.join(WIDE_DIR, 'wide.widl'),
  ]
  rep = Reporter()
  mod = analyzer.analyze(paths, WIDE_DIR, rep)
  return mod, rep


def run_widl_gen_inproc(argv):
  """Calls `widl_gen.main(argv)` in-process and captures stdout and stderr."""
  out_buf = io.StringIO()
  err_buf = io.StringIO()
  with contextlib.redirect_stdout(out_buf), contextlib.redirect_stderr(err_buf):
    try:
      rc = widl_gen.main(list(argv))
    except SystemExit as exc:
      if exc.code is None:
        rc = 0
      elif isinstance(exc.code, int):
        rc = exc.code
      else:
        rc = 1
  return rc, out_buf.getvalue(), err_buf.getvalue()


def collect_tree(root_dir):
  """Returns `{relative_posix_path: bytes}` for every file under `root_dir`."""
  result = {}
  if not os.path.isdir(root_dir):
    return result
  for dirpath, _, filenames in os.walk(root_dir):
    for fn in sorted(filenames):
      full = os.path.join(dirpath, fn)
      rel = os.path.relpath(full, root_dir).replace(os.sep, '/')
      with open(full, 'rb') as f:
        result[rel] = f.read()
  return result
