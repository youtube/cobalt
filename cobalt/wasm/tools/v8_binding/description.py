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
"""Reads and checks a binding description (chapter 3 of the engine binding
document; chapter 11 of the generators document).

The binding description is all that an engine generator reads of the IDL.
This file checks it, and gives its imports and its exports to the code that
writes an engine binding. Nothing here is about V8: a generator for another
engine that writes C++ can read the description with it.
"""

# Messages are formatted with `%`, as in the other files of the generators.
# pylint: disable=consider-using-f-string

import json
import re

# The version of the binding description that this generator understands.
VERSION = 1

# The Wasm types of a parameter or of a result.
WASM_TYPES = ('i32', 'i64', 'f32', 'f64')

# A lower-case name, as the IDL has it (R5.1): words of lower-case letters
# and digits, joined by single underscores.
_IDENTIFIER = re.compile(r'[a-z][a-z0-9]*(_[a-z0-9]+)*\Z')
# The path of a header under an include directory, as the IDL generator
# writes it for the directories that it accepts: not absolute, and with no
# part that starts with a '.', so with no part '.' or '..'. A part can have a
# '.' inside, as in 'alt/v1.0/player_raw.h'.
_PATH = re.compile(
    r'[A-Za-z0-9_-][A-Za-z0-9_.-]*(/[A-Za-z0-9_-][A-Za-z0-9_.-]*)*\.h\Z')
# Names that the generated C++ can't use as the description has them: the
# keywords of C++, and what the generated functions use themselves.
_NOT_A_NAME = frozenset("""
alignas alignof and and_eq asm auto bitand bitor bool break case catch char
char8_t char16_t char32_t class compl concept const consteval constexpr
constinit const_cast continue co_await co_return co_yield decltype default
delete do double dynamic_cast else enum explicit export extern false float for
friend goto if inline int long mutable namespace new noexcept not not_eq
nullptr operator or or_eq private protected public register reinterpret_cast
requires return short signed sizeof static static_assert static_cast struct
switch template this thread_local throw true try typedef typeid typename union
unsigned using virtual void volatile wchar_t while xor xor_eq
env uint32_t uint64_t size_t errno stdin stdout stderr linux unix
""".split())


class DescriptionError(Exception):
  pass


def _check(condition, where, message):
  if not condition:
    raise DescriptionError('%s: %s' % (where, message))


def _members(value, where, members):
  """Checks that `value` is an object with exactly `members`: a name, and
    the type of its value."""
  _check(isinstance(value, dict), where, 'expected an object')
  for name in value:
    _check(name in members, where, "the member '%s' is not known" % name)
  for name, kind in members.items():
    _check(name in value, where, "the member '%s' is missing" % name)
    _check(
        isinstance(value[name], kind) and not isinstance(value[name], bool),
        '%s.%s' % (where, name), 'expected %s' % {
            str: 'a string',
            list: 'a list',
            int: 'a number'
        }[kind])


def _name(text, where):
  """A name that the generated code has in a string only."""
  _check(
      isinstance(text, str) and _IDENTIFIER.match(text), where,
      'expected a name of lower-case letters and digits, in words '
      'joined by single underscores')


def _identifier(text, where):
  """A name that the generated code has as a C++ name."""
  _name(text, where)
  _check(text not in _NOT_A_NAME, where,
         "the name '%s' can't be used in the generated C++" % text)


def read_description(path):
  """Reads and checks a binding description (E3.1). Returns its imports and
    its exports, each as a list in the order of the description. A function
    also gets the `namespace` and the `raw_header` of its interface."""
  try:
    with open(path, encoding='utf-8') as f:
      data = json.load(f)
  except OSError as e:
    raise DescriptionError("can't read the file: %s" % e.strerror) from e
  except ValueError as e:
    raise DescriptionError('not JSON: %s' % e) from e
  _check(
      isinstance(data, dict) and 'version' in data, 'version',
      "the member 'version' is missing")
  _check(
      data['version'] == VERSION, 'version',
      'this generator understands version %d of the binding '
      'description, not %r' % (VERSION, data['version']))
  _members(data, 'description', {'version': int, 'interfaces': list})
  imports = []
  exports = []
  names = set()
  raw_functions = set()
  interface_names = set()
  for i, interface in enumerate(data['interfaces']):
    where = 'interfaces[%d]' % i
    _members(
        interface, where, {
            'name': str,
            'namespace': str,
            'raw_header': str,
            'imports': list,
            'exports': list
        })
    _name(interface['name'], where + '.name')
    _name(interface['namespace'], where + '.namespace')
    _check(
        interface['namespace'] == 'cobalt_' + interface['name'],
        where + '.namespace',
        "expected 'cobalt_%s': the namespace of an interface is "
        "'cobalt_' and its name (R12.1)" % interface['name'])
    _check(interface['name'] not in interface_names, where + '.name',
           "the interface '%s' has two objects" % interface['name'])
    interface_names.add(interface['name'])
    _check(
        _PATH.match(interface['raw_header']), where + '.raw_header',
        'expected the path of a header, such as '
        "'cobalt/wasm/gen/host/player_raw.h'")
    for kind, out in (('imports', imports), ('exports', exports)):
      for j, function in enumerate(interface[kind]):
        here = '%s.%s[%d]' % (where, kind, j)
        _members(
            function, here, {
                'name': str,
                'raw_function': str,
                'params': list,
                'results': list,
                'raw_params': list
            })
        # The Wasm name of an export is the name of an enumerator
        # (V8Export); that of an import is in a string only.
        (_identifier if kind == 'exports' else _name)(function['name'],
                                                      here + '.name')
        _identifier(function['raw_function'], here + '.raw_function')
        # A raw function has the generated name of its import or export
        # (R16.27), which starts with the namespace (R5.5). So it is no
        # keyword and no macro of C++.
        _check(
            function['raw_function'].startswith(interface['namespace'] + '_'),
            here + '.raw_function',
            "expected a name that starts with '%s_'" % interface['namespace'])
        for member in ('params', 'results'):
          for wasm in function[member]:
            _check(
                isinstance(wasm, str) and wasm in WASM_TYPES,
                '%s.%s' % (here, member),
                "expected the Wasm types 'i32', 'i64', 'f32' and "
                "'f64', found %r" % (wasm,))
        _check(
            len(function['results']) <= 1, here + '.results',
            'a function has at most one result')
        _check(
            len(function['raw_params']) == len(function['params']),
            here + '.raw_params',
            "expected one name for each entry of 'params'")
        # The names that this generator adds end in an underscore,
        # which no name of the description does (E3.3): so none of
        # them clashes with a parameter.
        for name in function['raw_params']:
          _identifier(name, here + '.raw_params')
        _check(
            len(set(function['raw_params'])) == len(function['raw_params']),
            here + '.raw_params', 'two parameters have the same name')
        key = (kind, interface['namespace'] if kind == 'imports' else '',
               function['name'])
        _check(key not in names, here + '.name',
               "the Wasm name '%s' is used twice" % function['name'])
        names.add(key)
        _check(function['raw_function'] not in raw_functions,
               here + '.raw_function',
               "the raw function '%s' is used twice" % function['raw_function'])
        raw_functions.add(function['raw_function'])
        out.append(
            dict(
                function,
                namespace=interface['namespace'],
                raw_header=interface['raw_header']))
  return imports, exports
