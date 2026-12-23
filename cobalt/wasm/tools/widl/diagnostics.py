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
"""Diagnostics of the IDL generator: positions, errors and warnings.

A message has the form that compilers use, so that an editor can jump to the
place, and it cites the rule of cobalt_wasm_idl_spec.md that the IDL file
breaks:

    player.widl:12:3: error: [R6.31] a field can't have a callback type
       12 |   error_callback on_error;
          |   ^~~~~~~~~~~~~~
"""

# Messages are formatted with `%`, as in the other files of the generators.
# pylint: disable=consider-using-f-string

import sys


class Source:
  """One IDL file: the name that messages show, and its text."""

  def __init__(self, name, text):
    self.name = name
    # A line ends with a line feed, or with a carriage return and a line
    # feed.
    self.lines = [
        line[:-1] if line.endswith('\r') else line for line in text.split('\n')
    ]


class Pos:
  """A place in a source: a line, a column (both from 1), and a length."""

  def __init__(self, source, line, col, length=1):
    self.source = source
    self.line = line
    self.col = col
    self.length = max(1, length)


class Diagnostic:
  """One error or warning, with the place that it is about."""

  def __init__(self, severity, pos, rule, message):
    self.severity = severity  # 'error' or 'warning'
    self.pos = pos  # None for a message about the whole run
    self.rule = rule  # such as 'R6.31', or None
    self.message = message

  def format(self):
    rule = '[%s] ' % self.rule if self.rule else ''
    if self.pos is None:
      return 'widl_gen: %s: %s%s' % (self.severity, rule, self.message)
    pos = self.pos
    out = [
        '%s:%d:%d: %s: %s%s' %
        (pos.source.name, pos.line, pos.col, self.severity, rule, self.message)
    ]
    if 1 <= pos.line <= len(pos.source.lines):
      text = pos.source.lines[pos.line - 1].replace('\t', ' ')
      out.append('%5d | %s' % (pos.line, text))
      out.append('      | %s^%s' % (' ' * (pos.col - 1), '~' *
                                    (pos.length - 1)))
    return '\n'.join(out)


class SyntaxFailure(Exception):
  """A syntax error. The run stops at the first one."""

  def __init__(self, pos, rule, message):
    super().__init__(message)
    self.diagnostic = Diagnostic('error', pos, rule, message)


class DeclFailure(Exception):
  """A rule that a declaration breaks. The declaration is given up, and the
    check goes on with the next one. `pos` is None if the error is already
    reported: the declaration uses one that was given up."""

  def __init__(self, pos=None, rule=None, message=None):
    super().__init__(message)
    self.pos = pos
    self.rule = rule
    self.message = message


class Reporter:
  """Collects the errors and the warnings of a run."""

  def __init__(self):
    self.diagnostics = []

  def error(self, pos, rule, message):
    self.diagnostics.append(Diagnostic('error', pos, rule, message))

  def warning(self, pos, rule, message):
    self.diagnostics.append(Diagnostic('warning', pos, rule, message))

  def fail(self, failure):
    """Records a DeclFailure, unless it is already reported."""
    if failure.message is not None:
      self.error(failure.pos, failure.rule, failure.message)

  @property
  def error_count(self):
    return sum(1 for d in self.diagnostics if d.severity == 'error')

  def print(self, stream=None):
    stream = stream or sys.stderr
    for diagnostic in self.diagnostics:
      print(diagnostic.format(), file=stream)
