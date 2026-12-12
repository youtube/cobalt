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
"""Writes the binding description (chapter 3 of the engine binding document):
every import and export, with its Wasm name, its Wasm type and its raw
function. It is all that an engine generator reads."""

# The text that this file builds is C++, Rust or JSON, with braces of its own,
# so it is formatted with `%`, not with f-strings.
# pylint: disable=consider-using-f-string

import json

from widl import model as m

# The version of the format of the binding description.
VERSION = 1


def description(model, gen_dir):
  """The binding description, as the data that the JSON text holds."""

  def function(decl):
    name = m.function_name(decl)
    return {
        # The Wasm name: of an import in its namespace, of an export in
        # full.
        'name': decl.name if decl.is_import else name,
        'raw_function': name,
        'params': [wasm for wasm, _ in decl.wasm_params],
        'results': decl.wasm_results,
        'raw_params': [raw for _, raw in decl.wasm_params],
    }

  interfaces = []
  for interface in model.interfaces:
    if not (interface.imports or interface.exports):
      continue
    interfaces.append({
        'name': interface.name,
        'namespace': 'cobalt_' + interface.name,
        'raw_header': '%s/%s_raw.h' % (gen_dir, interface.name),
        'imports': [function(decl) for decl in interface.imports],
        'exports': [function(decl) for decl in interface.exports],
    })
  return {'version': VERSION, 'interfaces': interfaces}


def text(model, gen_dir):
  """The binding description as JSON text, with one function on each line,
    so that the file is easy to read and to compare."""
  data = description(model, gen_dir)

  def functions(key, items, last):
    if not items:
      body = '      "%s": []' % key
    else:
      body = '      "%s": [\n%s\n      ]' % (key, ',\n'.join(
          '        ' + json.dumps(item) for item in items))
    return body + ('' if last else ',')

  blocks = []
  for interface in data['interfaces']:
    lines = ['    {']
    for key in ('name', 'namespace', 'raw_header'):
      lines.append('      "%s": %s,' % (key, json.dumps(interface[key])))
    lines.append(functions('imports', interface['imports'], False))
    lines.append(functions('exports', interface['exports'], True))
    lines.append('    }')
    blocks.append('\n'.join(lines))
  out = '{\n  "version": %d,\n  "interfaces": [\n%s\n  ]\n}\n' % (
      data['version'], ',\n'.join(blocks))
  assert json.loads(out) == data
  return out
