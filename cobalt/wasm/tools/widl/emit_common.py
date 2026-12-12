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
"""Helpers that the emitters share: comments, literals, and the formatters."""

# The text that this file builds is C++, Rust or JSON, with braces of its own,
# so it is formatted with `%`, not with f-strings.
# pylint: disable=consider-using-f-string

import struct
import subprocess
import textwrap

from widl import model as m

# The copyright header of Cobalt. Every generated C++ and Rust file starts
# with it, and so does `sources.gni` (G6.5). The year is a part of this text,
# so the output of a run does not depend on its date (G6.2).
LICENSE = (
    'Copyright 2026 The Cobalt Authors. All Rights Reserved.',
    '',
    'Licensed under the Apache License, Version 2.0 (the "License");',
    'you may not use this file except in compliance with the License.',
    'You may obtain a copy of the License at',
    '',
    '    http://www.apache.org/licenses/LICENSE-2.0',
    '',
    'Unless required by applicable law or agreed to in writing, software',
    'distributed under the License is distributed on an "AS IS" BASIS,',
    'WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.',
    'See the License for the specific language governing permissions and',
    'limitations under the License.',
)
# The script that makes the generated files again. The first comment of every
# generated file names it (G6.5).
REGEN_SCRIPT = 'cobalt/wasm/tools/regen.py'


def license_lines(prefix='//'):
  """The copyright header as comment lines, and the blank line after it."""
  return [(prefix + ' ' + line).rstrip() for line in LICENSE] + ['']


def regen_lines(prefix='// ', all_files=False):
  """The last paragraph of the first comment of a generated file: how the
    file is changed. `all_files` is for a file that is generated from all
    the IDL files, not from one."""
  return [prefix.rstrip()] + paragraph(
      'To change this file, change the IDL file%s and run %s.' %
      ('s' if all_files else '', REGEN_SCRIPT), prefix)


def comment_lines(lines, prefix='// '):
  """Comment lines of an IDL file, as comment lines of generated code."""
  return [(prefix + line).rstrip() for line in lines]


def paragraph(text, prefix='// ', width=78):
  """A sentence or two as comment lines, filled to `width` columns. A
    reference such as "Part III" is not broken."""
  text = text.replace('Part ', 'Part\xa0')
  return [(prefix + line).replace('\xa0', ' ') for line in textwrap.wrap(
      text, width - len(prefix), break_long_words=False, break_on_hyphens=False)
         ]


def echo(text, indent=0, width=80):
  """The comment that repeats an IDL declaration above the generated code
    for it. `text` is the declaration on one line. If it is too long, it is
    broken between parameters, which are lined up after the '('. If a
    parameter does not fit there, the parameters start on the next line,
    four columns in.

    No line is longer than `width`, unless one word is: a formatter breaks a
    comment line that is too long in its own way, and rustfmt then leaves
    spaces at the end of a line."""
  first = ' ' * indent + '// '
  if len(first) + len(text) <= width or '(' not in text:
    return [first + text]
  head, rest = text.split('(', 1)
  head += '('
  parts = []
  depth = 0
  start = 0
  for index, char in enumerate(rest):
    if char == '(':
      depth += 1
    elif char == ')':
      depth -= 1
    elif char == ',' and depth == 0:
      parts.append(rest[start:index + 1])
      start = index + 2
  parts.append(rest[start:])
  lines = []
  under = first + ' ' * len(head)
  if all(len(under) + len(part) <= width for part in parts):
    line = first + head + parts.pop(0)
  else:
    lines.append(first + head)
    under = first + ' ' * 4
    if any(len(under) + len(part) > width for part in parts):
      # A parameter is longer than a line: the words are filled, wherever
      # a parameter ends.
      parts = ' '.join(parts).split(' ')
    line = under + parts.pop(0)
  for part in parts:
    if len(line) + 1 + len(part) > width:
      lines.append(line)
      line = under + part
    else:
      line += ' ' + part
  lines.append(line)
  return lines


def float_literal(value, type_name):
  """The shortest decimal text that gives `value` back, as a `double` or as
    a `float`. It always has a '.' or an exponent."""
  if type_name == 'double':
    text = repr(float(value))
  else:
    for digits in range(1, 10):
      text = '%.*g' % (digits, value)
      try:
        if struct.unpack('<f', struct.pack('<f', float(text)))[0] == value:
          break
      except OverflowError:
        # Rounded up past the largest `float`: more digits.
        continue
  if '.' not in text and 'e' not in text and 'n' not in text:
    text += '.0'
  return text


def cpp_literal(decl):
  """The value of a constant, as C++ text."""
  value = decl.value
  if decl.type_name == 'string':
    return '"%s"' % value
  if decl.type_name in m.FLOAT_TYPES:
    text = float_literal(value, decl.type_name)
    return text + ('f' if decl.type_name == 'float' else '')
  if value == -2**63:
    # The literal 9223372036854775808 does not fit a signed type.
    return '(-9223372036854775807 - 1)'
  return '%d%s' % (value, 'u' if value > 2**63 - 1 else '')


def rust_literal(decl):
  """The value of a constant, as Rust text."""
  value = decl.value
  if decl.type_name == 'string':
    return '"%s"' % value
  if decl.type_name in m.FLOAT_TYPES:
    return float_literal(value, decl.type_name)
  return '%d' % value


class FormatError(Exception):
  pass


class Formatters:
  """Runs clang-format and rustfmt on generated text. A formatter that is
    not given leaves the text as the emitter wrote it."""

  def __init__(self,
               clang_format=None,
               clang_format_style=None,
               rustfmt=None,
               rustfmt_config=None):
    self.clang_format = clang_format
    self.clang_format_style = clang_format_style or 'Chromium'
    self.rustfmt = rustfmt
    self.rustfmt_config = rustfmt_config

  @staticmethod
  def _run(command, text):
    try:
      result = subprocess.run(
          command,
          input=text.encode('utf-8'),
          stdout=subprocess.PIPE,
          stderr=subprocess.PIPE,
          check=False)
    except OSError as e:
      raise FormatError("can't run '%s': %s" % (command[0], e.strerror)) from e
    if result.returncode != 0:
      raise FormatError(
          "'%s' failed: %s" %
          (command[0], result.stderr.decode('utf-8', 'replace').strip()))
    return result.stdout.decode('utf-8')

  def cpp(self, text, name):
    if not self.clang_format:
      return text
    return self._run([
        self.clang_format, '--style=' + self.clang_format_style,
        '--assume-filename=' + name
    ], text)

  def rust(self, text):
    if not self.rustfmt:
      return text
    command = [self.rustfmt, '--edition', '2021', '--emit', 'stdout']
    if self.rustfmt_config:
      command += ['--config-path', self.rustfmt_config]
    return self._run(command, text)
