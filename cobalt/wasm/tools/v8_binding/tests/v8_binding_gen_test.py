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
"""Tests for v8_binding/v8_binding_gen.py: the command line of the engine
generator for V8 (G10.1 and G10.2 of cobalt_wasm_idl_generators.md)."""

import json
import collections
import contextlib
import io
import os
import stat
import subprocess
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
from v8_binding import v8_binding_gen
# pylint: enable=wrong-import-position

_V8_GEN_PATH = os.path.join(util.V8_BINDING_DIR, 'v8_binding_gen.py')
# To run these tests on another copy of the generator, as a subprocess.
_V8_GEN_OVERRIDE = os.environ.get('V8_BINDING_GEN')

_CliResult = collections.namedtuple('CliResult', 'returncode stdout stderr')


def _invoke_subprocess(args, script=None, cwd=None):
  """Runs v8_binding_gen.py as a program."""
  script = script or _V8_GEN_OVERRIDE or _V8_GEN_PATH
  cmd = [sys.executable, '-B', script] + list(args)
  return subprocess.run(
      cmd, cwd=cwd, capture_output=True, text=True, check=False)


def _invoke_cli(args):
  """Runs the generator with raw CLI arguments: `main()`, in this process."""
  if _V8_GEN_OVERRIDE:
    return _invoke_subprocess(args)
  out_buf = io.StringIO()
  err_buf = io.StringIO()
  with contextlib.redirect_stdout(out_buf), contextlib.redirect_stderr(err_buf):
    try:
      rc = v8_binding_gen.main(list(args))
    except SystemExit as exc:  # argparse leaves that way.
      rc = exc.code if isinstance(exc.code, int) else int(bool(exc.code))
  return _CliResult(rc, out_buf.getvalue(), err_buf.getvalue())


def _run_from_path(desc_path, out_dir, extra_args=()):
  """Runs v8_binding_gen.py on an existing description path and reads output."""
  res = _invoke_cli([f'--description={desc_path}', f'--out-dir={out_dir}'] +
                    list(extra_args))
  files = {}
  if os.path.isdir(out_dir):
    for name in sorted(os.listdir(out_dir)):
      full = os.path.join(out_dir, name)
      if os.path.isfile(full):
        with open(full, 'rb') as raw_file:
          files[name] = raw_file.read().decode('utf-8')
  return res.returncode, res.stdout, res.stderr, files


def _run_gen(desc_content, extra_args=()):
  """Writes desc_content to a temporary file, runs the generator, cleans up."""
  with tempfile.TemporaryDirectory() as tmp:
    desc_path = util.write_description(tmp, desc_content)
    out_dir = os.path.join(tmp, 'v8_out')
    rc, out, err, files = _run_from_path(desc_path, out_dir, extra_args)
    out_created = os.path.exists(out_dir)
    return rc, out, err, files, desc_path, out_created


class V8BindingGenTest(unittest.TestCase):
  """Options, exit status, formatter, all or nothing, and one run end to end."""

  def test_runs_as_a_program(self):
    with tempfile.TemporaryDirectory() as tmp:
      out_dir = os.path.join(tmp, 'out')
      res = _invoke_subprocess(
          [f'--description={util.MATRIX_JSON}', f'--out-dir={out_dir}'])
      self.assertEqual((res.returncode, res.stdout, res.stderr), (0, '', ''))
      self.assertEqual(set(os.listdir(out_dir)), util.EXPECTED_FILES)
      res = _invoke_subprocess(
          [f'--description={tmp}/none.json', f'--out-dir={out_dir}'])
      self.assertEqual(res.returncode, 1)
      self.assertTrue(res.stderr.startswith('v8_binding_gen: error: '))
      self.assertNotIn('Traceback', res.stderr)

  def test_refused_description_exits_1_names_the_place_and_writes_nothing(self):
    desc = util.base_description()
    desc['interfaces'][1]['imports'][0]['params'] = ['i32', 'v128']
    rc, out, err, files, desc_path, out_created = _run_gen(desc)
    self.assertEqual((rc, out), (1, ''))
    self.assertEqual(
        err, f'v8_binding_gen: error: {desc_path}: '
        'interfaces[1].imports[0].params: expected the Wasm types '
        "'i32', 'i64', 'f32' and 'f64', found 'v128'\n")
    self.assertFalse(out_created)
    self.assertEqual(files, {})

  def test_missing_description_exits_1_and_writes_nothing(self):
    with tempfile.TemporaryDirectory() as tmp:
      missing = os.path.join(tmp, 'does_not_exist.json')
      out_dir = os.path.join(tmp, 'out')
      rc, out, err, _ = _run_from_path(missing, out_dir)
      self.assertEqual((rc, out), (1, ''))
      self.assertTrue(err.startswith('v8_binding_gen: error: '), err)
      self.assertIn(missing, err)
      self.assertIn("can't read the file", err)
      self.assertFalse(os.path.exists(out_dir))

  def test_cli_required_and_unknown_options(self):
    with tempfile.TemporaryDirectory() as tmp:
      out_dir = os.path.join(tmp, 'out')
      res_no_desc = _invoke_cli([f'--out-dir={out_dir}'])
      self.assertEqual(res_no_desc.returncode, 2)
      self.assertEqual(res_no_desc.stdout, '')
      self.assertIn('--description', res_no_desc.stderr)
      self.assertFalse(os.path.exists(out_dir))

      res_no_out = _invoke_cli([f'--description={util.EXAMPLES_JSON}'])
      self.assertEqual(res_no_out.returncode, 2)
      self.assertEqual(res_no_out.stdout, '')
      self.assertIn('--out-dir', res_no_out.stderr)

      res_bad_opt = _invoke_cli([
          f'--description={util.EXAMPLES_JSON}',
          f'--out-dir={out_dir}',
          '--no-such-option=1',
      ])
      self.assertEqual(res_bad_opt.returncode, 2)
      self.assertEqual(res_bad_opt.stdout, '')
      self.assertIn('--no-such-option', res_bad_opt.stderr)
      self.assertFalse(os.path.exists(out_dir))

  def test_include_dir_options_and_defaults(self):
    with tempfile.TemporaryDirectory() as tmp:
      default_out = os.path.join(tmp, 'default_out')
      rc, out, err, files = _run_from_path(util.EXAMPLES_JSON, default_out)
      self.assertEqual(rc, 0, err)
      self.assertEqual(out, '')
      self.assertEqual(err, '')
      self.assertIn(
          '#ifndef COBALT_WASM_GEN_V8_V8_BINDING_TABLE_H_\n'
          '#define COBALT_WASM_GEN_V8_V8_BINDING_TABLE_H_',
          files['v8_binding_table.h'],
      )
      self.assertIn(
          '#endif  // COBALT_WASM_GEN_V8_V8_BINDING_TABLE_H_',
          files['v8_binding_table.h'],
      )
      for cc_name in ('v8_import_binding.cc', 'v8_export_binding.cc'):
        self.assertIn('#include "cobalt/wasm/gen/v8/v8_binding_table.h"',
                      files[cc_name])
        self.assertIn('#include "cobalt/wasm/v8/v8_wasm_values.h"',
                      files[cc_name])
        self.assertIn('#include "cobalt/wasm/host/core/wasm_env.h"',
                      files[cc_name])
      # Only the export binding uses the env class of the engine layer.
      self.assertIn('#include "cobalt/wasm/v8/v8_wasm_env.h"',
                    files['v8_export_binding.cc'])
      self.assertNotIn('v8_wasm_env.h', files['v8_import_binding.cc'])

      custom_out = os.path.join(tmp, 'custom_out')
      rc2, out2, err2, custom = _run_from_path(
          util.EXAMPLES_JSON,
          custom_out,
          extra_args=[
              '--gen-include-dir=alt/gen-v8',
              '--engine-include-dir=alt/engine_v8',
              '--core-include-dir=alt/core_support',
          ],
      )
      self.assertEqual(rc2, 0, err2)
      self.assertEqual(out2, '')
      self.assertEqual(err2, '')
      self.assertIn(
          '#ifndef ALT_GEN_V8_V8_BINDING_TABLE_H_\n'
          '#define ALT_GEN_V8_V8_BINDING_TABLE_H_',
          custom['v8_binding_table.h'],
      )
      self.assertIn(
          '#endif  // ALT_GEN_V8_V8_BINDING_TABLE_H_',
          custom['v8_binding_table.h'],
      )
      for cc_name in ('v8_import_binding.cc', 'v8_export_binding.cc'):
        self.assertIn('#include "alt/gen-v8/v8_binding_table.h"',
                      custom[cc_name])
        self.assertIn('#include "alt/engine_v8/v8_wasm_values.h"',
                      custom[cc_name])
        self.assertIn('#include "alt/core_support/wasm_env.h"', custom[cc_name])
        self.assertNotIn('cobalt/wasm/host/core/wasm_env.h', custom[cc_name])
        self.assertNotIn('cobalt/wasm/gen/v8/v8_binding_table.h',
                         custom[cc_name])
        self.assertNotIn('cobalt/wasm/v8/', custom[cc_name])
      self.assertIn('#include "alt/engine_v8/v8_wasm_env.h"',
                    custom['v8_export_binding.cc'])
      self.assertNotIn('v8_wasm_env.h', custom['v8_import_binding.cc'])

  def test_clang_format_and_style_options(self):
    with tempfile.TemporaryDirectory() as tmp:
      log_path = os.path.join(tmp, 'fmt_calls.jsonl')
      fmt_script = os.path.join(tmp, 'fake_clang_format.py')
      with open(fmt_script, 'w', encoding='utf-8') as script_file:
        script_file.write(
            f'#!{sys.executable}\n'
            'import json, sys\n'
            'data = sys.stdin.read()\n'
            f'with open({log_path!r}, "a", encoding="utf-8") as f:\n'
            '  f.write(json.dumps(sys.argv[1:]) + "\\n")\n'
            'tag = " ".join(sys.argv[1:])\n'
            'sys.stdout.write(f"// formatted: {tag}\\n" + data)\n')
      os.chmod(fmt_script, stat.S_IRWXU)

      out1 = os.path.join(tmp, 'out_default_style')
      rc1, _, err1, files1 = _run_from_path(
          util.EXAMPLES_JSON, out1, extra_args=[f'--clang-format={fmt_script}'])
      self.assertEqual(rc1, 0, err1)
      self.assertEqual(set(files1.keys()), util.EXPECTED_FILES)
      with open(log_path, encoding='utf-8') as log_file:
        calls1 = [json.loads(line) for line in log_file]
      self.assertEqual(len(calls1), 3)
      seen_files1 = set()
      for call_args in calls1:
        self.assertIn('--style=Chromium', call_args)
        assume = [a for a in call_args if a.startswith('--assume-filename=')]
        self.assertEqual(len(assume), 1)
        fname = assume[0].split('=', 1)[1]
        seen_files1.add(fname)
        self.assertTrue(files1[fname].startswith(
            f'// formatted: --style=Chromium --assume-filename={fname}\n'))
      self.assertEqual(seen_files1, util.EXPECTED_FILES)

      os.remove(log_path)
      out2 = os.path.join(tmp, 'out_custom_style')
      rc2, _, err2, files2 = _run_from_path(
          util.EXAMPLES_JSON,
          out2,
          extra_args=[
              f'--clang-format={fmt_script}',
              '--clang-format-style=file:.clang-format',
          ],
      )
      self.assertEqual(rc2, 0, err2)
      with open(log_path, encoding='utf-8') as log_file:
        calls2 = [json.loads(line) for line in log_file]
      self.assertEqual(len(calls2), 3)
      for call_args in calls2:
        self.assertIn('--style=file:.clang-format', call_args)
      for fname in util.EXPECTED_FILES:
        self.assertIn('--style=file:.clang-format', files2[fname])

  def test_failing_or_missing_formatter_exits_2_and_writes_nothing(self):
    rc, out, err, files, _, out_created = _run_gen(
        util.base_description(),
        extra_args=['--clang-format=/nonexistent_dir/no_clang_format'],
    )
    self.assertEqual(rc, 2, err)
    self.assertEqual(out, '')
    self.assertTrue(err.startswith('v8_binding_gen:'), err)
    self.assertNotIn('Traceback', err)
    self.assertFalse(out_created)
    self.assertEqual(files, {})

    with tempfile.TemporaryDirectory() as tmp:
      # Fails on the last file (`v8_export_binding.cc`) after formatting the
      # earlier files so in-memory all-or-nothing (G6.1) is exercised.
      fail_script = os.path.join(tmp, 'fail_clang_format.py')
      with open(fail_script, 'w', encoding='utf-8') as script_file:
        script_file.write(
            f'#!{sys.executable}\n'
            'import sys\n'
            'text = sys.stdin.read()\n'
            'if any("v8_export_binding.cc" in a for a in sys.argv):\n'
            '  sys.stderr.write("synthetic formatter failure\\n")\n'
            '  sys.exit(1)\n'
            'sys.stdout.write(text)\n')
      os.chmod(fail_script, stat.S_IRWXU)

      fresh_out = os.path.join(tmp, 'fresh_out')
      rc2, out2, err2, _ = _run_from_path(
          util.EXAMPLES_JSON,
          fresh_out,
          extra_args=[f'--clang-format={fail_script}'])
      self.assertEqual(rc2, 2)
      self.assertEqual(out2, '')
      self.assertTrue(err2.startswith('v8_binding_gen:'), err2)
      self.assertIn('synthetic formatter failure', err2)
      self.assertFalse(os.path.exists(fresh_out))

      existing_out = os.path.join(tmp, 'existing_out')
      os.makedirs(existing_out)
      sentinel = os.path.join(existing_out, 'v8_binding_table.h')
      with open(sentinel, 'w', encoding='utf-8') as sentinel_file:
        sentinel_file.write('// untouched sentinel\n')
      rc3, out3, err3, files3 = _run_from_path(
          util.EXAMPLES_JSON,
          existing_out,
          extra_args=[f'--clang-format={fail_script}'],
      )
      self.assertEqual(rc3, 2)
      self.assertEqual(out3, '')
      self.assertTrue(err3.startswith('v8_binding_gen:'), err3)
      self.assertEqual(files3,
                       {'v8_binding_table.h': '// untouched sentinel\n'})

  def test_unwritable_out_dir_exits_2(self):
    with tempfile.TemporaryDirectory() as tmp:
      blocker = os.path.join(tmp, 'regular_file')
      with open(blocker, 'w', encoding='utf-8') as blocker_file:
        blocker_file.write('not a directory')
      bad_out = os.path.join(blocker, 'v8_out')
      rc, out, err, _ = _run_from_path(util.EXAMPLES_JSON, bad_out)
      self.assertEqual(rc, 2)
      self.assertEqual(out, '')
      self.assertTrue(err.startswith('v8_binding_gen:'), err)
      self.assertNotIn('Traceback', err)

      dir_collision_out = os.path.join(tmp, 'collision_out')
      os.makedirs(os.path.join(dir_collision_out, 'v8_binding_table.h'))
      rc2, out2, err2, _ = _run_from_path(util.EXAMPLES_JSON, dir_collision_out)
      self.assertEqual(rc2, 2)
      self.assertEqual(out2, '')
      self.assertTrue(err2.startswith('v8_binding_gen:'), err2)
      self.assertNotIn('Traceback', err2)

      if hasattr(os, 'geteuid') and os.geteuid() != 0:
        ro_parent = os.path.join(tmp, 'ro_parent')
        os.makedirs(ro_parent)
        os.chmod(ro_parent, stat.S_IRUSR | stat.S_IXUSR)
        try:
          rc3, out3, err3, _ = _run_from_path(util.EXAMPLES_JSON,
                                              os.path.join(ro_parent, 'sub'))
          self.assertEqual(rc3, 2)
          self.assertEqual(out3, '')
          self.assertTrue(err3.startswith('v8_binding_gen:'), err3)
        finally:
          os.chmod(ro_parent, stat.S_IRWXU)

  def test_refusal_leaves_existing_out_dir_untouched(self):
    with tempfile.TemporaryDirectory() as tmp:
      desc_path = os.path.join(tmp, 'bad_description.json')
      with open(desc_path, 'w', encoding='utf-8') as desc_file:
        json.dump({'version': 2, 'interfaces': []}, desc_file)
      out_dir = os.path.join(tmp, 'existing_out')
      os.makedirs(out_dir)
      table_path = os.path.join(out_dir, 'v8_binding_table.h')
      with open(table_path, 'w', encoding='utf-8') as table_file:
        table_file.write('// pre-existing header\n')

      rc, out, err, files = _run_from_path(desc_path, out_dir)
      self.assertEqual(rc, 1)
      self.assertEqual(out, '')
      self.assertTrue(err.startswith('v8_binding_gen:'), err)
      self.assertEqual(files,
                       {'v8_binding_table.h': '// pre-existing header\n'})

  def test_deterministic_output_and_exact_three_files(self):
    with tempfile.TemporaryDirectory() as tmp:
      out1 = os.path.join(tmp, 'run1')
      out2 = os.path.join(tmp, 'run2')
      rc1, out_s1, err1, _ = _run_from_path(util.MATRIX_JSON, out1)
      rc2, out_s2, err2, _ = _run_from_path(util.MATRIX_JSON, out2)
      self.assertEqual(rc1, 0, err1)
      self.assertEqual(rc2, 0, err2)
      self.assertEqual(out_s1, '')
      self.assertEqual(out_s2, '')
      self.assertEqual(err1, '')
      self.assertEqual(err2, '')
      self.assertEqual(set(os.listdir(out1)), util.EXPECTED_FILES)
      self.assertEqual(set(os.listdir(out2)), util.EXPECTED_FILES)
      for name in util.EXPECTED_FILES:
        with open(os.path.join(out1, name), 'rb') as f1:
          bytes1 = f1.read()
        with open(os.path.join(out2, name), 'rb') as f2:
          bytes2 = f2.read()
        self.assertEqual(bytes1, bytes2, f'Non-deterministic output in {name}')
        # The files on the disk have `\n` line ends on every system (G6.3).
        self.assertNotIn(b'\r', bytes1)
        self.assertTrue(bytes1.endswith(b'\n'))

  def test_examples_description_end_to_end(self):
    with open(util.EXAMPLES_JSON, encoding='utf-8') as desc_file:
      desc = json.load(desc_file)
    expected_imports = [
        fn['raw_function']
        for iface in desc['interfaces']
        for fn in iface['imports']
    ]
    expected_exports = [
        fn['name'] for iface in desc['interfaces'] for fn in iface['exports']
    ]
    expected_export_raw_functions = [
        fn['raw_function']
        for iface in desc['interfaces']
        for fn in iface['exports']
    ]

    with tempfile.TemporaryDirectory() as tmp:
      rc, _, err, files = _run_from_path(util.EXAMPLES_JSON,
                                         os.path.join(tmp, 'out'))
      self.assertEqual(rc, 0, err)

    table = files['v8_binding_table.h']
    enum_body = util.extract_block(table, 'enum class V8Export : size_t {\n',
                                   '};')
    enumerators = [
        line.rstrip(',') for line in enum_body.splitlines() if line.strip()
    ]
    self.assertEqual(enumerators, expected_exports)

    imp_cc = files['v8_import_binding.cc']
    fast_funcs = util.split_functions(
        util.extract_block(imp_cc, 'namespace fast {\n',
                           '}  // namespace fast'))
    slow_funcs = util.split_functions(
        util.extract_block(imp_cc, 'namespace slow {\n',
                           '}  // namespace slow'))
    self.assertEqual([n for n, _ in fast_funcs], expected_imports)
    self.assertEqual([n for n, _ in slow_funcs], expected_imports)
    # Parameter `info` coexists with `info_` in `cobalt_player_get_info`.
    self.assertIn(
        '!ArgFromV8(context_, info_[1], &info)',
        dict(slow_funcs)['cobalt_player_get_info'],
    )

    exp_cc = files['v8_export_binding.cc']
    exp_funcs = util.split_functions(
        util.extract_block(
            exp_cc,
            'namespace cobalt::wasm::raw {\n',
            '}  // namespace cobalt::wasm::raw',
        ))
    self.assertEqual([n for n, _ in exp_funcs], expected_export_raw_functions)

  def test_sources_gni_out_default_nested_dir_and_omitted_without_option(self):
    expected_default_gni = (
        '# Copyright 2026 The Cobalt Authors. All Rights Reserved.\n'
        '#\n'
        '# Licensed under the Apache License, Version 2.0 (the "License");\n'
        '# you may not use this file except in compliance with the License.\n'
        '# You may obtain a copy of the License at\n'
        '#\n'
        '#     http://www.apache.org/licenses/LICENSE-2.0\n'
        '#\n'
        '# Unless required by applicable law or agreed to in writing, '
        'software\n'
        '# distributed under the License is distributed on an "AS IS" BASIS,\n'
        '# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or '
        'implied.\n'
        '# See the License for the specific language governing permissions '
        'and\n'
        '# limitations under the License.\n'
        '\n'
        '# Generated by the engine generator for V8. The files of the engine\n'
        '# binding for V8, for a BUILD.gn file. Do not edit.\n'
        '#\n'
        '# To change this file, change the IDL files and run\n'
        '# cobalt/wasm/tools/regen.py.\n'
        '\n'
        'cobalt_wasm_gen_v8_sources = [\n'
        '  "//cobalt/wasm/gen/v8/v8_binding_table.h",\n'
        '  "//cobalt/wasm/gen/v8/v8_export_binding.cc",\n'
        '  "//cobalt/wasm/gen/v8/v8_import_binding.cc",\n'
        ']\n')

    with tempfile.TemporaryDirectory() as tmp:
      # Without `--sources-gni-out`, only the three C++ files are written.
      no_gni_out = os.path.join(tmp, 'no_gni')
      rc0, out0, err0, files0 = _run_from_path(util.EXAMPLES_JSON, no_gni_out)
      self.assertEqual((rc0, out0, err0), (0, '', ''))
      self.assertEqual(set(files0.keys()), util.EXPECTED_FILES)
      self.assertEqual(os.listdir(tmp), ['no_gni'])

      # With `--sources-gni-out` in a nested directory that does not exist yet.
      out_dir = os.path.join(tmp, 'with_gni')
      gni_path = os.path.join(tmp, 'nested', 'dir', 'sources.gni')
      rc1, out1, err1, files1 = _run_from_path(
          util.EXAMPLES_JSON,
          out_dir,
          extra_args=[f'--sources-gni-out={gni_path}'],
      )
      self.assertEqual((rc1, out1, err1), (0, '', ''))
      self.assertEqual(set(files1.keys()), util.EXPECTED_FILES)
      with open(gni_path, 'rb') as gni_file:
        gni_bytes = gni_file.read()
      self.assertNotIn(b'\r', gni_bytes)
      self.assertEqual(gni_bytes.decode('utf-8'), expected_default_gni)

      # Bare filename in cwd.
      cwd_dir = os.path.join(tmp, 'cwd')
      os.makedirs(cwd_dir)
      cwd_out_dir = os.path.join(cwd_dir, 'out')
      sub = _invoke_subprocess(
          [
              f'--description={util.EXAMPLES_JSON}',
              f'--out-dir={cwd_out_dir}',
              '--sources-gni-out=sources.gni',
          ],
          cwd=cwd_dir,
      )
      self.assertEqual((sub.returncode, sub.stdout, sub.stderr), (0, '', ''))
      self.assertEqual(sorted(os.listdir(cwd_dir)), ['out', 'sources.gni'])
      with open(os.path.join(cwd_dir, 'sources.gni'), encoding='utf-8') as f:
        self.assertEqual(f.read(), expected_default_gni)

      # `--clang-format` formats the three C++ files, not `sources.gni`.
      fmt_script = os.path.join(tmp, 'fake_fmt.py')
      with open(fmt_script, 'w', encoding='utf-8') as script_file:
        script_file.write(f'#!{sys.executable}\n'
                          'import sys\n'
                          'sys.stdout.write("// formatted\\n" + '
                          'sys.stdin.read())\n')
      os.chmod(fmt_script, stat.S_IRWXU)
      fmt_gni = os.path.join(tmp, 'fmt_gni', 'sources.gni')
      rc2, out2, err2, files2 = _run_from_path(
          util.EXAMPLES_JSON,
          os.path.join(tmp, 'fmt_out'),
          extra_args=[
              f'--clang-format={fmt_script}',
              f'--sources-gni-out={fmt_gni}',
          ],
      )
      self.assertEqual((rc2, out2, err2), (0, '', ''))
      for name in util.EXPECTED_FILES:
        self.assertTrue(files2[name].startswith('// formatted\n'))
      with open(fmt_gni, encoding='utf-8') as gni_file:
        self.assertEqual(gni_file.read(), expected_default_gni)

  def test_sources_gni_out_all_or_nothing_and_unwritable_file(self):
    with tempfile.TemporaryDirectory() as tmp:
      # Refused description writes neither out_dir nor sources.gni, and leaves
      # an existing sources.gni untouched.
      bad_desc = util.write_description(tmp, {'version': 2, 'interfaces': []})
      bad_out = os.path.join(tmp, 'refused_out')
      fresh_gni = os.path.join(tmp, 'refused_dir', 'sources.gni')
      rc1, out1, err1, _ = _run_from_path(
          bad_desc, bad_out, extra_args=[f'--sources-gni-out={fresh_gni}'])
      self.assertEqual((rc1, out1), (1, ''))
      self.assertTrue(err1.startswith('v8_binding_gen: error:'), err1)
      self.assertFalse(os.path.exists(bad_out))
      self.assertFalse(os.path.exists(fresh_gni))

      sentinel_gni = os.path.join(tmp, 'sentinel_sources.gni')
      with open(sentinel_gni, 'w', encoding='utf-8') as f:
        f.write('# sentinel\n')
      res1b = _invoke_cli([
          f'--description={bad_desc}',
          f'--out-dir={bad_out}',
          f'--sources-gni-out={sentinel_gni}',
      ])
      self.assertEqual(res1b.returncode, 1)
      with open(sentinel_gni, encoding='utf-8') as f:
        self.assertEqual(f.read(), '# sentinel\n')

      # Failing stand-in formatter writes neither out_dir nor sources.gni, and
      # leaves an existing sources.gni untouched.
      fail_script = os.path.join(tmp, 'fail_clang_format.py')
      with open(fail_script, 'w', encoding='utf-8') as script_file:
        script_file.write(
            f'#!{sys.executable}\n'
            'import sys\n'
            'text = sys.stdin.read()\n'
            'if any("v8_export_binding.cc" in a for a in sys.argv):\n'
            '  sys.stderr.write("synthetic formatter failure\\n")\n'
            '  sys.exit(1)\n'
            'sys.stdout.write(text)\n')
      os.chmod(fail_script, stat.S_IRWXU)

      fmt_out = os.path.join(tmp, 'fmt_fail_out')
      fmt_gni = os.path.join(tmp, 'fmt_fail_gni', 'sources.gni')
      rc2, out2, err2, _ = _run_from_path(
          util.EXAMPLES_JSON,
          fmt_out,
          extra_args=[
              f'--clang-format={fail_script}',
              f'--sources-gni-out={fmt_gni}',
          ],
      )
      self.assertEqual((rc2, out2), (2, ''))
      self.assertTrue(err2.startswith('v8_binding_gen:'), err2)
      self.assertIn('synthetic formatter failure', err2)
      self.assertFalse(os.path.exists(fmt_out))
      self.assertFalse(os.path.exists(fmt_gni))

      res2b = _invoke_cli([
          f'--description={util.EXAMPLES_JSON}',
          f'--out-dir={fmt_out}',
          f'--clang-format={fail_script}',
          f'--sources-gni-out={sentinel_gni}',
      ])
      self.assertEqual(res2b.returncode, 2)
      with open(sentinel_gni, encoding='utf-8') as f:
        self.assertEqual(f.read(), '# sentinel\n')

      # Unwritable `--sources-gni-out` (existing directory or file-as-parent)
      # exits 2 cleanly without a traceback.
      existing_dir = os.path.join(tmp, 'existing_dir')
      os.makedirs(existing_dir)
      rc3, out3, err3, _ = _run_from_path(
          util.EXAMPLES_JSON,
          os.path.join(tmp, 'unwritable_dir_out'),
          extra_args=[f'--sources-gni-out={existing_dir}'],
      )
      self.assertEqual((rc3, out3), (2, ''))
      self.assertTrue(err3.startswith('v8_binding_gen: error:'), err3)
      self.assertNotIn('Traceback', err3)

      blocker = os.path.join(tmp, 'regular_file')
      with open(blocker, 'w', encoding='utf-8') as f:
        f.write('not a directory')
      blocked_gni = os.path.join(blocker, 'sources.gni')
      rc4, out4, err4, _ = _run_from_path(
          util.EXAMPLES_JSON,
          os.path.join(tmp, 'unwritable_parent_out'),
          extra_args=[f'--sources-gni-out={blocked_gni}'],
      )
      self.assertEqual((rc4, out4), (2, ''))
      self.assertTrue(err4.startswith('v8_binding_gen: error:'), err4)
      self.assertNotIn('Traceback', err4)

  def test_include_dir_options_refuse_bad_values_and_strip_trailing_slash(self):
    with tempfile.TemporaryDirectory() as tmp:
      bad_values = (
          '',
          '/',
          '/abs/gen',
          '.',
          '..',
          '../gen',
          'a/./b',
          'a/../b',
          'a//b',
          '123/gen',
          '_gen',
          'a"b',
          'a b',
          'a$b',
          'a\\b',
          './gen',
          'a/b\n',
      )
      for option in ('--gen-include-dir', '--engine-include-dir',
                     '--core-include-dir'):
        for bad in bad_values:
          with self.subTest(option=option, bad=bad):
            bad_out = os.path.join(tmp, 'bad_out')
            bad_gni = os.path.join(tmp, 'bad_gni', 'sources.gni')
            res = _invoke_cli([
                f'--description={util.EXAMPLES_JSON}',
                f'--out-dir={bad_out}',
                f'--sources-gni-out={bad_gni}',
                f'{option}={bad}',
            ])
            self.assertEqual((res.returncode, res.stdout), (2, ''))
            self.assertIn('is not a path from the root of the source tree',
                          res.stderr)
            self.assertFalse(os.path.exists(bad_out))
            self.assertFalse(os.path.exists(bad_gni))

      # Trailing `/` characters are dropped; custom values go into `#include`
      # lines, the header guard, and the GN list name and entries.
      ok_out = os.path.join(tmp, 'ok_out')
      ok_gni = os.path.join(tmp, 'ok_gni', 'sources.gni')
      rc, out, err, files = _run_from_path(
          util.EXAMPLES_JSON,
          ok_out,
          extra_args=[
              '--gen-include-dir=alt/my-gen.v2/',
              '--engine-include-dir=alt/engine_v8///',
              '--core-include-dir=alt/core.v1/',
              f'--sources-gni-out={ok_gni}',
          ],
      )
      self.assertEqual((rc, out, err), (0, '', ''))
      self.assertIn(
          '#ifndef ALT_MY_GEN_V2_V8_BINDING_TABLE_H_\n'
          '#define ALT_MY_GEN_V2_V8_BINDING_TABLE_H_',
          files['v8_binding_table.h'],
      )
      self.assertIn(
          '#endif  // ALT_MY_GEN_V2_V8_BINDING_TABLE_H_',
          files['v8_binding_table.h'],
      )
      for cc_name in ('v8_import_binding.cc', 'v8_export_binding.cc'):
        self.assertIn('#include "alt/my-gen.v2/v8_binding_table.h"',
                      files[cc_name])
        self.assertIn('#include "alt/engine_v8/v8_wasm_values.h"',
                      files[cc_name])
        self.assertIn('#include "alt/core.v1/wasm_env.h"', files[cc_name])
        self.assertNotIn('alt/my-gen.v2//', files[cc_name])
        self.assertNotIn('alt/engine_v8//', files[cc_name])
        self.assertNotIn('alt/core.v1//', files[cc_name])
      self.assertIn('#include "alt/engine_v8/v8_wasm_env.h"',
                    files['v8_export_binding.cc'])
      with open(ok_gni, encoding='utf-8') as f:
        gni_text = f.read()
      self.assertIn('\nalt_my_gen_v2_sources = [\n', gni_text)
      self.assertIn('  "//alt/my-gen.v2/v8_binding_table.h",\n', gni_text)
      self.assertIn('  "//alt/my-gen.v2/v8_export_binding.cc",\n', gni_text)
      self.assertIn('  "//alt/my-gen.v2/v8_import_binding.cc",\n', gni_text)
      self.assertNotIn('cobalt_wasm_gen_v8_sources', gni_text)

      # A description whose raw_header has dotted directory segments (such as
      # those accepted by --gen-include-dir) is accepted end to end.
      desc = util.base_description()
      desc['interfaces'][1]['raw_header'] = 'alt/v1.0/second_raw.h'
      rc, out, err, files, _, _ = _run_gen(desc)
      self.assertEqual((rc, out, err), (0, '', ''))
      for cc_name in ('v8_import_binding.cc', 'v8_export_binding.cc'):
        self.assertIn('#include "alt/v1.0/second_raw.h"', files[cc_name])
      for ok_dir in ('cobalt/wasm/gen/v8', 'alt/gen-v8', 'alt/my-gen.v2',
                     'alt/engine_v8', 'alt/core.v1', 'alt/core_support'):
        with self.subTest(ok_dir=ok_dir):
          desc['interfaces'][1]['raw_header'] = f'{ok_dir}/x_raw.h'
          util.read(desc)


if __name__ == '__main__':
  unittest.main()
