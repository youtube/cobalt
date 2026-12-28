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
"""Tests for v8_binding/description.py: what a binding description has to be
(chapter 11 of the generators document)."""

import copy
import json
import os
import stat
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

_TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
_TOOLS_DIR = os.path.dirname(os.path.dirname(_TESTS_DIR))
for _p in (_TOOLS_DIR, _TESTS_DIR):
  if _p not in sys.path:
    sys.path.insert(0, _p)

# Reason: sys.path must be set before importing the helper and the generator.
# pylint: disable=wrong-import-position
import v8_testing_util as util
from v8_binding import description
# pylint: enable=wrong-import-position


class DescriptionTest(unittest.TestCase):
  """Each thing that `read_description()` refuses, and what is near to it and is
  accepted."""

  def _assert_rejected(self, desc_content, place, reason_substr=''):
    """`read_description()` refuses `desc_content`, and names `place`."""
    with self.assertRaises(description.DescriptionError) as ctx:
      util.read(desc_content)
    message = str(ctx.exception)
    self.assertIn(place, message)
    if reason_substr:
      self.assertIn(reason_substr, message)

  def test_rejects_not_json(self):
    for bad_payload in (
        '{not valid json',
        '',
        '{"version": 1, "interfaces": []} trailing',
        b'\xff\xfe{"version": 1}',
    ):
      with self.subTest(bad_payload=bad_payload):
        self._assert_rejected(bad_payload, 'not JSON')

  def test_rejects_unreadable_description_file(self):
    with tempfile.TemporaryDirectory() as tmp:
      missing = os.path.join(tmp, 'does_not_exist.json')
      dir_as_desc = os.path.join(tmp, 'a_directory')
      os.makedirs(dir_as_desc)
      paths = [missing, dir_as_desc]
      unreadable = os.path.join(tmp, 'unreadable.json')
      if hasattr(os, 'geteuid') and os.geteuid() != 0:
        with open(unreadable, 'w', encoding='utf-8') as f:
          json.dump({'version': 1, 'interfaces': []}, f)
        os.chmod(unreadable, 0)
        paths.append(unreadable)
      try:
        for path in paths:
          with self.subTest(path=os.path.basename(path)):
            with self.assertRaises(description.DescriptionError) as ctx:
              description.read_description(path)
            self.assertIn("can't read the file", str(ctx.exception))
      finally:
        if os.path.exists(unreadable):
          os.chmod(unreadable, stat.S_IRUSR | stat.S_IWUSR)

  def test_rejects_missing_or_unsupported_version(self):
    for missing_ver in ({'interfaces': []}, {}, [], '"text"', 1, None):
      with self.subTest(missing_ver=missing_ver):
        self._assert_rejected(missing_ver, 'version:', "'version' is missing")

    for wrong_ver in (0, 2, -1, '1', False, None, [], {}):
      with self.subTest(wrong_ver=wrong_ver):
        self._assert_rejected(
            {
                'version': wrong_ver,
                'interfaces': []
            },
            'version:',
            'this generator understands version 1',
        )

    for non_int_equal_one in (True, 1.0):
      with self.subTest(non_int_equal_one=non_int_equal_one):
        self._assert_rejected(
            {
                'version': non_int_equal_one,
                'interfaces': []
            },
            'description.version:',
            'expected a number',
        )

  def test_rejects_unknown_members_at_each_level(self):
    top = util.base_description()
    top['extra_top'] = 1
    self._assert_rejected(top, 'description:',
                          "the member 'extra_top' is not known")

    iface = util.base_description()
    iface['interfaces'][1]['extra_iface'] = 'x'
    self._assert_rejected(iface, 'interfaces[1]:',
                          "the member 'extra_iface' is not known")

    imp = util.base_description()
    imp['interfaces'][1]['imports'][0]['extra_imp'] = []
    self._assert_rejected(
        imp,
        'interfaces[1].imports[0]:',
        "the member 'extra_imp' is not known",
    )

    exp = util.base_description()
    exp['interfaces'][1]['exports'][0]['extra_exp'] = []
    self._assert_rejected(
        exp,
        'interfaces[1].exports[0]:',
        "the member 'extra_exp' is not known",
    )

  def test_rejects_missing_members_at_each_level(self):
    self._assert_rejected({'version': 1}, 'description:',
                          "the member 'interfaces' is missing")

    for key in ('name', 'namespace', 'raw_header', 'imports', 'exports'):
      with self.subTest(missing_interface_member=key):
        desc = util.base_description()
        del desc['interfaces'][1][key]
        self._assert_rejected(desc, 'interfaces[1]:',
                              f"the member '{key}' is missing")

    for kind in ('imports', 'exports'):
      for key in ('name', 'raw_function', 'params', 'results', 'raw_params'):
        with self.subTest(kind=kind, missing_function_member=key):
          desc = util.base_description()
          del desc['interfaces'][1][kind][0][key]
          self._assert_rejected(
              desc,
              f'interfaces[1].{kind}[0]:',
              f"the member '{key}' is missing",
          )

  def test_rejects_wrong_json_types(self):
    for bad_ifaces in ('not_a_list', {}, 123, True):
      with self.subTest(bad_ifaces=bad_ifaces):
        self._assert_rejected(
            {
                'version': 1,
                'interfaces': bad_ifaces
            },
            'description.interfaces:',
            'expected a list',
        )

    for bad_iface in ('not_an_obj', [], 5, None):
      with self.subTest(bad_iface=bad_iface):
        desc = util.base_description()
        desc['interfaces'][1] = bad_iface
        self._assert_rejected(desc, 'interfaces[1]:', 'expected an object')

    for str_key in ('name', 'namespace', 'raw_header'):
      for bad_val in (42, [], {}, True, None):
        with self.subTest(iface_key=str_key, bad_val=bad_val):
          desc = util.base_description()
          desc['interfaces'][1][str_key] = bad_val
          self._assert_rejected(desc, f'interfaces[1].{str_key}:',
                                'expected a string')

    for list_key in ('imports', 'exports'):
      for bad_val in ('bad', {}, 9, False):
        with self.subTest(iface_key=list_key, bad_val=bad_val):
          desc = util.base_description()
          desc['interfaces'][1][list_key] = bad_val
          self._assert_rejected(desc, f'interfaces[1].{list_key}:',
                                'expected a list')

    for kind in ('imports', 'exports'):
      desc_obj = util.base_description()
      desc_obj['interfaces'][1][kind][0] = 'not_an_object'
      self._assert_rejected(desc_obj, f'interfaces[1].{kind}[0]:',
                            'expected an object')

      for str_key in ('name', 'raw_function'):
        desc = util.base_description()
        desc['interfaces'][1][kind][0][str_key] = 99
        self._assert_rejected(
            desc,
            f'interfaces[1].{kind}[0].{str_key}:',
            'expected a string',
        )

      for list_key in ('params', 'results', 'raw_params'):
        desc = util.base_description()
        desc['interfaces'][1][kind][0][list_key] = 'not_a_list'
        self._assert_rejected(
            desc,
            f'interfaces[1].{kind}[0].{list_key}:',
            'expected a list',
        )

    for bad_param_name in (123, True, None, {}, ['x']):
      with self.subTest(bad_param_name=bad_param_name):
        desc = util.base_description()
        desc['interfaces'][1]['imports'][0]['raw_params'] = [
            bad_param_name,
            'span_len',
        ]
        self._assert_rejected(
            desc,
            'interfaces[1].imports[0].raw_params:',
            'lower-case letters',
        )

  def test_rejects_non_lowercase_names(self):
    all_bad_names = (
        '',
        'Player',
        'badUpper',
        '_leading',
        'trailing_',
        'two__underscores',
        '1digit',
        'dash-name',
        'space name',
        'newline\n',
    )
    for bad in all_bad_names:
      with self.subTest(target='imports.raw_params', bad=bad):
        desc = util.base_description()
        desc['interfaces'][1]['imports'][0]['raw_params'] = [bad, 'ok_param']
        self._assert_rejected(
            desc,
            'interfaces[1].imports[0].raw_params:',
            'lower-case letters',
        )

    for bad in ('', 'Player', '_leading', 'trailing_', 'two__underscores'):
      with self.subTest(target='interface.name', bad=bad):
        desc = util.base_description()
        desc['interfaces'][1]['name'] = bad
        desc['interfaces'][1]['namespace'] = f'cobalt_{bad}'
        self._assert_rejected(desc, 'interfaces[1].name:', 'lower-case letters')

      for kind in ('imports', 'exports'):
        with self.subTest(target=f'{kind}.name', bad=bad):
          desc = util.base_description()
          desc['interfaces'][1][kind][0]['name'] = bad
          self._assert_rejected(
              desc,
              f'interfaces[1].{kind}[0].name:',
              'lower-case letters',
          )

        with self.subTest(target=f'{kind}.raw_function', bad=bad):
          desc = util.base_description()
          desc['interfaces'][1][kind][0]['raw_function'] = bad
          self._assert_rejected(
              desc,
              f'interfaces[1].{kind}[0].raw_function:',
              'lower-case letters',
          )

      with self.subTest(target='exports.raw_params', bad=bad):
        desc = util.base_description()
        desc['interfaces'][1]['exports'][0]['raw_params'] = [bad, 'ok_param']
        self._assert_rejected(
            desc,
            'interfaces[1].exports[0].raw_params:',
            'lower-case letters',
        )

  def test_rejects_cpp_keywords_and_taken_names_in_cpp_identifiers(self):
    core_forbidden = (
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
        'return',
        'class',
        'delete',
    )
    extra_keywords = (
        'int',
        'float',
        'double',
        'void',
        'bool',
        'namespace',
        'export',
        'co_await',
        'and',
        'xor_eq',
    )
    for name in core_forbidden + extra_keywords:
      with self.subTest(target='imports.raw_params', name=name):
        desc = util.base_description()
        desc['interfaces'][1]['imports'][0]['raw_params'] = [name, 'ok_param']
        self._assert_rejected(
            desc,
            'interfaces[1].imports[0].raw_params:',
            f"the name '{name}' can't be used in the generated C++",
        )

    for name in core_forbidden:
      with self.subTest(target='exports.name', name=name):
        desc = util.base_description()
        desc['interfaces'][1]['exports'][0]['name'] = name
        self._assert_rejected(
            desc,
            'interfaces[1].exports[0].name:',
            f"the name '{name}' can't be used in the generated C++",
        )

      for kind in ('imports', 'exports'):
        with self.subTest(target=f'{kind}.raw_function', name=name):
          desc = util.base_description()
          desc['interfaces'][1][kind][0]['raw_function'] = name
          self._assert_rejected(
              desc,
              f'interfaces[1].{kind}[0].raw_function:',
              f"the name '{name}' can't be used in the generated C++",
          )

      with self.subTest(target='exports.raw_params', name=name):
        desc = util.base_description()
        desc['interfaces'][1]['exports'][0]['raw_params'] = [name, 'ok_param']
        self._assert_rejected(
            desc,
            'interfaces[1].exports[0].raw_params:',
            f"the name '{name}' can't be used in the generated C++",
        )

  def test_accepts_nearby_names_and_keywords_where_not_cpp_identifiers(self):
    # The name of an interface and the Wasm name of an import are in strings
    # and comments only, so C++ keywords and the names of R5.15 are accepted
    # there. Names that the generated C++ uses only with an underscore at the
    # end (E3.3), or before `::`, are accepted as raw parameters and as the
    # Wasm name of an export. Every name is given back as it is (E3.2).
    desc, string_only_names, nearby_identifiers = (
        util.nearby_names_description())
    imports, exports = util.read(desc)
    self.assertEqual([f['name'] for f in imports[:-1]], list(string_only_names))
    self.assertEqual([f['namespace'] for f in imports[:-1]],
                     [f'cobalt_{name}' for name in string_only_names])
    self.assertEqual(imports[-1]['raw_function'], 'cobalt_nearby_info')
    self.assertEqual(imports[-1]['raw_params'], nearby_identifiers)
    self.assertEqual((exports[0]['name'], exports[0]['raw_function']),
                     ('options', 'cobalt_nearby_call'))
    self.assertEqual(exports[0]['raw_params'], nearby_identifiers)

  def test_rejects_bad_namespace(self):
    for non_r51_ns in ('', 'Cobalt_second', 'cobalt__second', 'cobalt_second_'):
      with self.subTest(non_r51_ns=non_r51_ns):
        desc = util.base_description()
        desc['interfaces'][1]['namespace'] = non_r51_ns
        self._assert_rejected(desc, 'interfaces[1].namespace:',
                              'lower-case letters')

    for wrong_ns in ('second', 'cobalt_first', 'other_second',
                     'cobalt_second2'):
      with self.subTest(wrong_ns=wrong_ns):
        desc = util.base_description()
        desc['interfaces'][1]['namespace'] = wrong_ns
        self._assert_rejected(desc, 'interfaces[1].namespace:',
                              "expected 'cobalt_second'")

  def test_rejects_bad_raw_header_and_accepts_valid_headers(self):
    bad_headers = (
        '',
        '/cobalt/wasm/gen/host/second_raw.h',
        '../second_raw.h',
        'cobalt/../second_raw.h',
        'cobalt/..second_raw.h',
        './second_raw.h',
        'cobalt/./second_raw.h',
        'cobalt/.hidden/second_raw.h',
        '.second_raw.h',
        'cobalt//second_raw.h',
        'cobalt/wasm/gen/host/second_raw.hpp',
        'cobalt/wasm/gen/host/second_raw.cc',
        'cobalt/wasm/gen/host/second_raw',
        'bad header.h',
        'second_raw.h\n',
        '.h',
        'h',
        'a/.h',
        'cobalt\\second_raw.h',
        'cobalt/"second_raw.h',
        'cobalt/$second_raw.h',
    )
    for bad_hdr in bad_headers:
      with self.subTest(bad_header=bad_hdr):
        desc = util.base_description()
        desc['interfaces'][1]['raw_header'] = bad_hdr
        self._assert_rejected(
            desc,
            'interfaces[1].raw_header:',
            'expected the path of a header',
        )

    for valid_hdr in (
        'second_raw.h',
        'Cobalt/Wasm-1/Second_Raw0.h',
        'alt/v1.0/second_raw.h',
        'a.b/c.d/second_raw.h',
        'v1.0.h',
        'second.raw.h',
    ):
      with self.subTest(valid_header=valid_hdr):
        desc = util.base_description()
        desc['interfaces'][1]['raw_header'] = valid_hdr
        util.read(desc)

  def test_rejects_invalid_wasm_types(self):
    bad_types = (
        'v128',
        'i8',
        'i16',
        'u32',
        'u64',
        'void',
        'bool',
        'I32',
        '',
        32,
        True,
        None,
        {},
        ['i32'],
    )
    for kind in ('imports', 'exports'):
      for bad_type in bad_types:
        with self.subTest(kind=kind, slot='params', bad_type=bad_type):
          desc = util.base_description()
          desc['interfaces'][1][kind][0]['params'] = ['i32', bad_type]
          self._assert_rejected(
              desc,
              f'interfaces[1].{kind}[0].params:',
              'expected the Wasm types',
          )

        with self.subTest(kind=kind, slot='results', bad_type=bad_type):
          desc = util.base_description()
          desc['interfaces'][1][kind][0]['results'] = [bad_type]
          self._assert_rejected(
              desc,
              f'interfaces[1].{kind}[0].results:',
              'expected the Wasm types',
          )

  def test_rejects_more_than_one_result(self):
    for kind in ('imports', 'exports'):
      for multi in (['i32', 'i32'], ['f32', 'f64']):
        with self.subTest(kind=kind, results=multi):
          desc = util.base_description()
          desc['interfaces'][1][kind][0]['results'] = multi
          self._assert_rejected(
              desc,
              f'interfaces[1].{kind}[0].results:',
              'a function has at most one result',
          )

  def test_rejects_mismatched_raw_params_count(self):
    for kind in ('imports', 'exports'):
      desc_short = util.base_description()
      desc_short['interfaces'][1][kind][0]['raw_params'] = ['only_one']
      self._assert_rejected(
          desc_short,
          f'interfaces[1].{kind}[0].raw_params:',
          "expected one name for each entry of 'params'",
      )

      desc_long = util.base_description()
      desc_long['interfaces'][1][kind][0]['raw_params'] = ['a', 'b', 'c']
      self._assert_rejected(
          desc_long,
          f'interfaces[1].{kind}[0].raw_params:',
          "expected one name for each entry of 'params'",
      )

      desc_zero = util.base_description()
      desc_zero['interfaces'][0][kind][0]['raw_params'] = ['unexpected']
      self._assert_rejected(
          desc_zero,
          f'interfaces[0].{kind}[0].raw_params:',
          "expected one name for each entry of 'params'",
      )

  def test_rejects_duplicate_parameter_names(self):
    for kind in ('imports', 'exports'):
      desc = util.base_description()
      desc['interfaces'][1][kind][0]['params'] = ['i32', 'i64', 'f32']
      desc['interfaces'][1][kind][0]['raw_params'] = ['dup', 'other', 'dup']
      self._assert_rejected(
          desc,
          f'interfaces[1].{kind}[0].raw_params:',
          'two parameters have the same name',
      )

  def test_rejects_duplicate_wasm_and_raw_function_names(self):
    # Duplicate import Wasm name in ONE namespace.
    dup_imp = util.base_description()
    second_imp = copy.deepcopy(dup_imp['interfaces'][1]['imports'][0])
    second_imp['raw_function'] = 'cobalt_second_create_2'
    dup_imp['interfaces'][1]['imports'].append(second_imp)
    self._assert_rejected(
        dup_imp,
        'interfaces[1].imports[1].name:',
        "the Wasm name 'create' is used twice",
    )

    # Same import Wasm name in TWO DIFFERENT namespaces is accepted.
    same_imp_diff_ns = util.base_description()
    same_imp_diff_ns['interfaces'][1]['imports'][0]['name'] = 'ping'
    util.read(same_imp_diff_ns)

    # Same Wasm name for an import and an export (with distinct raw_function)
    # is accepted.
    imp_and_exp_same_wasm = util.base_description()
    imp_and_exp_same_wasm['interfaces'][1]['exports'][0]['name'] = 'create'
    util.read(imp_and_exp_same_wasm)

    # Duplicate export Wasm name in the same interface.
    dup_exp_same = util.base_description()
    second_exp = copy.deepcopy(dup_exp_same['interfaces'][1]['exports'][0])
    second_exp['raw_function'] = 'cobalt_second_on_suspend_2'
    dup_exp_same['interfaces'][1]['exports'].append(second_exp)
    self._assert_rejected(
        dup_exp_same,
        'interfaces[1].exports[1].name:',
        "the Wasm name 'cobalt_second_on_suspend' is used twice",
    )

    # Duplicate export Wasm name across two different interfaces.
    dup_exp_cross = util.base_description()
    dup_exp_cross['interfaces'][1]['exports'][0]['name'] = (
        'cobalt_first_on_ping')
    self._assert_rejected(
        dup_exp_cross,
        'interfaces[1].exports[0].name:',
        "the Wasm name 'cobalt_first_on_ping' is used twice",
    )

    # Duplicate raw_function: two imports, two exports, and import vs export.
    dup_raw_imps = util.base_description()
    third_imp = copy.deepcopy(dup_raw_imps['interfaces'][1]['imports'][0])
    third_imp['name'] = 'create_again'
    dup_raw_imps['interfaces'][1]['imports'].append(third_imp)
    self._assert_rejected(
        dup_raw_imps,
        'interfaces[1].imports[1].raw_function:',
        "the raw function 'cobalt_second_create' is used twice",
    )

    dup_raw_exps = util.base_description()
    third_exp = copy.deepcopy(dup_raw_exps['interfaces'][1]['exports'][0])
    third_exp['name'] = 'cobalt_second_on_suspend_again'
    dup_raw_exps['interfaces'][1]['exports'].append(third_exp)
    self._assert_rejected(
        dup_raw_exps,
        'interfaces[1].exports[1].raw_function:',
        "the raw function 'cobalt_second_on_suspend' is used twice",
    )

    dup_raw_imp_exp = util.base_description()
    dup_raw_imp_exp['interfaces'][1]['exports'][0]['raw_function'] = (
        'cobalt_second_create')
    self._assert_rejected(
        dup_raw_imp_exp,
        'interfaces[1].exports[0].raw_function:',
        "the raw function 'cobalt_second_create' is used twice",
    )

    # Across two interfaces: the namespace of one is the start of the other's,
    # so both can have a raw function of the same name.
    dup_raw_cross = util.base_description()
    first = dup_raw_cross['interfaces'][0]
    first['name'] = 'second_on'
    first['namespace'] = 'cobalt_second_on'
    first['imports'][0]['raw_function'] = 'cobalt_second_on_suspend'
    first['exports'][0]['raw_function'] = 'cobalt_second_on_ping'
    self._assert_rejected(
        dup_raw_cross,
        'interfaces[1].exports[0].raw_function:',
        "the raw function 'cobalt_second_on_suspend' is used twice",
    )

  def test_rejects_raw_function_outside_its_namespace(self):
    # A raw function has the generated name of its function, which starts
    # with the namespace of its interface. Anything else is refused: the name
    # of another interface, a keyword-free name of C++ such as the macro
    # `offsetof`, and the namespace alone.
    for kind in ('imports', 'exports'):
      for raw_function in ('cobalt_first_ping', 'offsetof', 'ping',
                           'cobalt_second', 'cobalt_secondary_ping'):
        with self.subTest(kind=kind, raw_function=raw_function):
          desc = util.base_description()
          desc['interfaces'][1][kind][0]['raw_function'] = raw_function
          self._assert_rejected(
              desc,
              f'interfaces[1].{kind}[0].raw_function:',
              "expected a name that starts with 'cobalt_second_'",
          )

    # The rest of the name is free: the generator builds no name from parts
    # (E3.2), so it need not be the Wasm name.
    free = util.base_description()
    free['interfaces'][1]['imports'][0]['raw_function'] = 'cobalt_second_x9'
    util.read(free)

  def test_rejects_two_objects_for_one_interface(self):
    desc = util.base_description()
    again = copy.deepcopy(desc['interfaces'][0])
    again['imports'][0]['name'] = 'pong'
    again['imports'][0]['raw_function'] = 'cobalt_first_pong'
    again['exports'] = []
    desc['interfaces'].append(again)
    self._assert_rejected(
        desc,
        'interfaces[2].name:',
        "the interface 'first' has two objects",
    )


if __name__ == '__main__':
  unittest.main()
