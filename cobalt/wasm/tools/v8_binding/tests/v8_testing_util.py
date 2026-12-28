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
"""What the tests of the engine generator for V8 share: the test data, how a
description is read, and helpers that take generated C++ apart."""

import json
import os
import re
import sys
import tempfile

sys.dont_write_bytecode = True

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
V8_BINDING_DIR = os.path.dirname(TESTS_DIR)
TOOLS_DIR = os.path.dirname(V8_BINDING_DIR)
TESTDATA_DIR = os.path.join(V8_BINDING_DIR, 'testdata')
EXAMPLES_JSON = os.path.join(TESTDATA_DIR, 'examples_description.json')
MATRIX_JSON = os.path.join(TESTDATA_DIR, 'matrix_description.json')

if TOOLS_DIR not in sys.path:
  sys.path.insert(0, TOOLS_DIR)

# Reason: sys.path must include TOOLS_DIR before importing the generator.
# pylint: disable=wrong-import-position
from v8_binding import description
# pylint: enable=wrong-import-position

EXPECTED_FILES = frozenset({
    'v8_binding_table.h',
    'v8_import_binding.cc',
    'v8_export_binding.cc',
})


def base_description():
  """Returns a two-interface valid description so indices [0] and [1] exist."""
  return {
      'version':
          1,
      'interfaces': [
          {
              'name':
                  'first',
              'namespace':
                  'cobalt_first',
              'raw_header':
                  'cobalt/wasm/gen/host/first_raw.h',
              'imports': [{
                  'name': 'ping',
                  'raw_function': 'cobalt_first_ping',
                  'params': [],
                  'results': [],
                  'raw_params': [],
              }],
              'exports': [{
                  'name': 'cobalt_first_on_ping',
                  'raw_function': 'cobalt_first_on_ping',
                  'params': [],
                  'results': [],
                  'raw_params': [],
              }],
          },
          {
              'name':
                  'second',
              'namespace':
                  'cobalt_second',
              'raw_header':
                  'cobalt/wasm/gen/host/second_raw.h',
              'imports': [{
                  'name': 'create',
                  'raw_function': 'cobalt_second_create',
                  'params': ['i32', 'i64'],
                  'results': ['i32'],
                  'raw_params': ['token', 'span_len'],
              }],
              'exports': [{
                  'name': 'cobalt_second_on_suspend',
                  'raw_function': 'cobalt_second_on_suspend',
                  'params': ['i32', 'f64'],
                  'results': ['f32'],
                  'raw_params': ['will_resume', 'delay'],
              }],
          },
      ],
  }


def nearby_names_description():
  """A description whose names are near to names that C++ or the generated
  code has taken, and that has to be accepted. Returns the description, the
  names that are in strings only, and the names of the raw parameters."""
  string_only_names = (
      'env',
      'uint32_t',
      'uint64_t',
      'size_t',
      'errno',
      'stdin',
      'stdout',
      'stderr',
      'linux',
      'unix',
      'delete',
      'class',
      'return',
      'export',
  )
  interfaces = []
  for idx, name in enumerate(string_only_names):
    interfaces.append({
        'name': name,
        'namespace': f'cobalt_{name}',
        'raw_header': f'gen/iface_{idx}_raw.h',
        'imports': [{
            'name': name,
            'raw_function': f'cobalt_{name}_fn_{idx}',
            'params': ['i32'],
            'results': [],
            'raw_params': ['x'],
        }],
        'exports': [],
    })

  # Names that the generated C++ uses only with a trailing underscore (E3.3)
  # or before `::` MUST be accepted as raw parameters and as the Wasm name of
  # an export.
  nearby_identifiers = [
      'info',
      'options',
      'receiver',
      'context',
      'call',
      'args',
      'result',
      'isolate',
      'v8',
      'raw',
      'fast',
      'slow',
      'cobalt',
      'wasm',
      'a',
      'a0_b1',
  ]
  interfaces.append({
      'name':
          'nearby',
      'namespace':
          'cobalt_nearby',
      'raw_header':
          'gen/nearby_raw.h',
      'imports': [{
          'name': 'imp_nearby',
          'raw_function': 'cobalt_nearby_info',
          'params': ['i32'] * len(nearby_identifiers),
          'results': ['i32'],
          'raw_params': nearby_identifiers,
      }],
      'exports': [{
          'name': 'options',
          'raw_function': 'cobalt_nearby_call',
          'params': ['i32'] * len(nearby_identifiers),
          'results': ['i64'],
          'raw_params': nearby_identifiers,
      }],
  })
  return ({
      'version': 1,
      'interfaces': interfaces
  }, string_only_names, nearby_identifiers)


# ---- Reading a description ----


def write_description(directory, desc_content):
  path = os.path.join(directory, 'binding_description.json')
  if isinstance(desc_content, bytes):
    with open(path, 'wb') as bin_file:
      bin_file.write(desc_content)
  elif isinstance(desc_content, str):
    with open(path, 'w', encoding='utf-8') as txt_file:
      txt_file.write(desc_content)
  else:
    with open(path, 'w', encoding='utf-8') as json_file:
      json.dump(desc_content, json_file)
  return path


def read(desc_content):
  """`description.read_description()` on `desc_content`: text, bytes, or data
  that is written as JSON. Returns the imports and the exports."""
  with tempfile.TemporaryDirectory() as tmp:
    return description.read_description(write_description(tmp, desc_content))


# ---- Generated C++, taken apart ----


def extract_block(text, start_marker, end_marker):
  """Returns the substring strictly between start_marker and end_marker."""
  start = text.index(start_marker) + len(start_marker)
  end = text.index(end_marker, start)
  return text[start:end]


def split_functions(section_text):
  """Splits a namespace block into (name, full_function_text) pairs in order."""
  header_re = re.compile(
      r'(?:^//[^\n]*\n)?'
      r'^(?:void|uint32_t|uint64_t|float|double)\s+([a-z0-9_]+)\([^)]*\)\s*\{',
      flags=re.MULTILINE,
  )
  functions = []
  pos = 0
  while True:
    match = header_re.search(section_text, pos)
    if not match:
      break
    depth = 1
    idx = match.end()
    while idx < len(section_text) and depth > 0:
      ch = section_text[idx]
      if ch == '{':
        depth += 1
      elif ch == '}':
        depth -= 1
      idx += 1
    functions.append((match.group(1), section_text[match.start():idx]))
    pos = idx
  return functions
