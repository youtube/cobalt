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
"""Command-line, formatter, all-or-nothing, and determinism tests."""

import itertools
import json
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

# Reason: sys.path must be configured before importing local test helper.
# pylint: disable=wrong-import-position
import testing_util
# pylint: enable=wrong-import-position

_ZOO_FILES = (
    os.path.join(testing_util.ZOO_DIR, 'runtime.widl'),
    os.path.join(testing_util.ZOO_DIR, 'shapes.widl'),
    os.path.join(testing_util.ZOO_DIR, 'zoo.widl'),
)
_WIDE_FILES = (
    os.path.join(testing_util.WIDE_DIR, 'runtime.widl'),
    os.path.join(testing_util.WIDE_DIR, 'wide.widl'),
)


def _run_all_outputs(include_root, files, out_dir):
  """Runs `widl_gen` writing C++, Rust, and description into `out_dir`."""
  argv = [
      '--include-root=' + include_root,
      '--host-out-dir=' + os.path.join(out_dir, 'cpp'),
      '--guest-out-dir=' + os.path.join(out_dir, 'rust'),
      '--description-out=' + os.path.join(out_dir, 'binding_description.json'),
  ] + list(files)
  return testing_util.run_widl_gen_inproc(argv)


class WidlGenCliOptionsAndStatusTest(unittest.TestCase):
  """G3.1 to G3.4, G6.1: CLI options, exit codes 0/1/2, all-or-nothing."""

  def test_exit_statuses_0_1_2_and_subprocess_entrypoint(self):
    # Real subprocess run for exit code 0 on check-only `wide`:
    sub = subprocess.run(
        [
            sys.executable,
            '-B',
            testing_util.WIDL_GEN_PATH,
            '--include-root=' + testing_util.WIDE_DIR,
        ] + list(_WIDE_FILES),
        capture_output=True,
        text=True,
        check=False)
    self.assertEqual(sub.returncode, 0, sub.stderr)
    self.assertEqual(sub.stderr, '')

    # Bad option -> exit status 2:
    rc_bad_opt, _, err_bad_opt = testing_util.run_widl_gen_inproc(
        ['--no-such-option', _WIDE_FILES[0]])
    self.assertEqual(rc_bad_opt, 2)
    self.assertNotEqual(err_bad_opt, '')

    # Missing positional arguments -> exit status 2:
    rc_no_files, _, _ = testing_util.run_widl_gen_inproc([])
    self.assertEqual(rc_no_files, 2)

    # Unreadable input path -> exit status 1 without traceback:
    rc_missing, _, err_missing = testing_util.run_widl_gen_inproc(
        ['/nonexistent_dir/missing.widl'])
    self.assertEqual(rc_missing, 1)
    self.assertNotIn('Traceback', err_missing)

  def test_oserror_when_writing_output_exits_2_without_traceback(self):
    with tempfile.TemporaryDirectory() as tmp:
      rt_path = os.path.join(tmp, 'runtime.widl')
      with open(rt_path, 'w', encoding='utf-8') as f:
        f.write(testing_util.runtime_text())
      # Passing an existing directory as `--description-out` triggers OSError.
      rc, _, stderr = testing_util.run_widl_gen_inproc(
          ['--description-out=' + tmp, rt_path])
      self.assertEqual(rc, 2)
      self.assertNotIn('Traceback', stderr)
      self.assertIn('widl_gen: error:', stderr)

  def test_description_alone_in_the_current_directory_and_guest_alone(self):
    with tempfile.TemporaryDirectory() as tmp:
      # `--description-out` with a file name and no directory.
      sub = subprocess.run(
          [
              sys.executable, '-B', testing_util.WIDL_GEN_PATH,
              '--include-root=' + testing_util.WIDE_DIR,
              '--description-out=d.json'
          ] + list(_WIDE_FILES),
          cwd=tmp,
          capture_output=True,
          text=True,
          check=False)
      self.assertEqual((sub.returncode, sub.stdout, sub.stderr), (0, '', ''))
      self.assertEqual(os.listdir(tmp), ['d.json'])

      # The guest binding alone.
      guest = os.path.join(tmp, 'guest')
      rc, _, err = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR, '--guest-out-dir=' + guest
      ] + list(_WIDE_FILES))
      self.assertEqual((rc, err), (0, ''))
      self.assertEqual(sorted(os.listdir(tmp)), ['d.json', 'guest'])
      self.assertEqual(
          sorted(os.listdir(guest)), [
              'lib.rs', 'runtime.rs', 'runtime_glue.rs', 'runtime_raw.rs',
              'wide.rs', 'wide_glue.rs', 'wide_raw.rs'
          ])

  def test_check_only_and_selective_outputs_and_written_file_sets(self):
    with tempfile.TemporaryDirectory() as tmp:
      # A run that only checks (G3.2) writes nothing: not where it runs, and
      # not next to the IDL files.
      before = testing_util.collect_tree(testing_util.WIDE_DIR)
      sub = subprocess.run(
          [
              sys.executable, '-B', testing_util.WIDL_GEN_PATH,
              '--include-root=' + testing_util.WIDE_DIR
          ] + list(_WIDE_FILES),
          cwd=tmp,
          capture_output=True,
          text=True,
          check=False)
      self.assertEqual((sub.returncode, sub.stdout, sub.stderr), (0, '', ''))
      self.assertEqual(os.listdir(tmp), [])
      self.assertEqual(testing_util.collect_tree(testing_util.WIDE_DIR), before)

      # Host-only output:
      host_only = os.path.join(tmp, 'host_only')
      rc, _, _ = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--host-out-dir=' + host_only,
      ] + list(_WIDE_FILES))
      self.assertEqual(rc, 0)
      self.assertEqual(
          sorted(os.listdir(host_only)), [
              'runtime_host.h',
              'runtime_raw.h',
              'wide_glue.cc',
              'wide_host.h',
              'wide_raw.h',
          ])

      # Full output set for `zoo`:
      zoo_out = os.path.join(tmp, 'zoo_out')
      rc, _, zoo_err = _run_all_outputs(testing_util.ZOO_DIR, _ZOO_FILES,
                                        zoo_out)
      self.assertEqual(rc, 0, zoo_err)
      self.assertIn('[R6.43]', zoo_err)
      self.assertEqual(
          sorted(testing_util.collect_tree(zoo_out).keys()), [
              'binding_description.json',
              'cpp/runtime_host.h',
              'cpp/runtime_raw.h',
              'cpp/shapes_glue.cc',
              'cpp/shapes_host.h',
              'cpp/shapes_raw.h',
              'cpp/zoo_glue.cc',
              'cpp/zoo_host.h',
              'cpp/zoo_raw.h',
              'rust/lib.rs',
              'rust/runtime.rs',
              'rust/runtime_glue.rs',
              'rust/runtime_raw.rs',
              'rust/shapes.rs',
              'rust/shapes_glue.rs',
              'rust/shapes_raw.rs',
              'rust/zoo.rs',
              'rust/zoo_glue.rs',
              'rust/zoo_raw.rs',
          ])

  def test_werror_custom_dirs_and_failed_runs_write_nothing(self):
    with tempfile.TemporaryDirectory() as tmp:
      rt_path = os.path.join(tmp, 'runtime.widl')
      warn_path = os.path.join(tmp, 'wrong_file_name.widl')
      err_path = os.path.join(tmp, 'bad.widl')
      with open(rt_path, 'w', encoding='utf-8') as f:
        f.write(testing_util.runtime_text())
      with open(warn_path, 'w', encoding='utf-8') as f:
        f.write('#include "runtime.widl"\n'
                'interface demo {\n'
                '  struct Ind { string label; };\n'
                '  MODULE_IMPORT void f(Ind x);\n'
                '  MODULE_EXPORT void g(Ind x);\n'
                '}\n')
      with open(err_path, 'w', encoding='utf-8') as f:
        f.write('interface bad { const uint32_t X = -1; }\n')

      # 1. Without --werror, with custom include dirs and support modules:
      ok_out = os.path.join(tmp, 'ok_out')
      rc, _, err = testing_util.run_widl_gen_inproc([
          '--include-root=' + tmp,
          '--gen-include-dir=alt/gen',
          '--core-include-dir=alt/core',
          '--rust-support-modules=sup_b,sup_a',
          '--host-out-dir=' + os.path.join(ok_out, 'cpp'),
          '--guest-out-dir=' + os.path.join(ok_out, 'rust'),
          '--description-out=' + os.path.join(ok_out, 'desc.json'),
          rt_path,
          warn_path,
      ])
      self.assertEqual(rc, 0, err)
      self.assertIn('[R4.12]', err)
      tree = testing_util.collect_tree(ok_out)
      self.assertIn(b'#include "alt/core/wasm_env.h"', tree['cpp/demo_host.h'])
      self.assertIn(b'#include "alt/core/guest.h"', tree['cpp/demo_host.h'])
      self.assertIn(b'#include "alt/core/wasm_env.h"', tree['cpp/demo_raw.h'])
      self.assertIn(b'#include "alt/core/wasm_env.h"', tree['cpp/demo_glue.cc'])
      self.assertIn(b'#include "alt/core/payload.h"', tree['cpp/demo_glue.cc'])
      for name, content in tree.items():
        if name.startswith('cpp/'):
          self.assertNotIn(b'arena.h', content)
      self.assertIn(b'#ifndef ALT_GEN_DEMO_HOST_H_', tree['cpp/demo_host.h'])
      self.assertIn(b'"raw_header": "alt/gen/demo_raw.h"', tree['desc.json'])
      self.assertIn(b'mod sup_a;\n#[allow(dead_code)]\nmod sup_b;',
                    tree['rust/lib.rs'])

      # 2. With --werror: warning exits 1 and leaves output directory empty.
      werr_out = os.path.join(tmp, 'werr_out')
      os.makedirs(werr_out)
      rc, _, err = testing_util.run_widl_gen_inproc([
          '--werror',
          '--include-root=' + tmp,
          '--host-out-dir=' + werr_out,
          '--guest-out-dir=' + werr_out,
          '--description-out=' + os.path.join(werr_out, 'desc.json'),
          rt_path,
          warn_path,
      ])
      self.assertEqual(rc, 1)
      self.assertIn('[R4.12]', err)
      self.assertEqual(os.listdir(werr_out), [])

      # 3. Rule error (exit 1): output directory stays empty.
      err_out = os.path.join(tmp, 'err_out')
      os.makedirs(err_out)
      rc, _, err = testing_util.run_widl_gen_inproc([
          '--include-root=' + tmp,
          '--host-out-dir=' + err_out,
          '--guest-out-dir=' + err_out,
          '--description-out=' + os.path.join(err_out, 'desc.json'),
          rt_path,
          err_path,
      ])
      self.assertEqual(rc, 1)
      self.assertIn('[R6.16]', err)
      self.assertEqual(os.listdir(err_out), [])

      # 4. Missing formatter binary (exit 2): output directory stays empty.
      fmt_out = os.path.join(tmp, 'fmt_out')
      os.makedirs(fmt_out)
      rc, _, _ = testing_util.run_widl_gen_inproc([
          '--include-root=' + tmp,
          '--clang-format=/nonexistent_dir/no_clang_format',
          '--host-out-dir=' + fmt_out,
          rt_path,
          warn_path,
      ])
      self.assertEqual(rc, 2)
      self.assertEqual(os.listdir(fmt_out), [])

  def test_fake_formatter_scripts_and_all_or_nothing_on_formatter_failure(self):
    with tempfile.TemporaryDirectory() as tmp:
      fake_cf = os.path.join(tmp, 'fake_clang_format.py')
      fake_rf = os.path.join(tmp, 'fake_rustfmt.py')
      fail_rf = os.path.join(tmp, 'fail_rustfmt.py')
      rf_cfg = os.path.join(tmp, 'custom_rustfmt.toml')
      with open(rf_cfg, 'w', encoding='utf-8') as f:
        f.write('max_width = 100\n')

      shebang = f'#!{sys.executable}\n'
      with open(fake_cf, 'w', encoding='utf-8') as f:
        f.write(shebang + 'import sys\n'
                'body = sys.stdin.read()\n'
                'sys.stdout.write("// CF:" + " ".join(sys.argv[1:]) + "\\n")\n'
                'sys.stdout.write(body)\n')
      with open(fake_rf, 'w', encoding='utf-8') as f:
        f.write(shebang + 'import sys\n'
                'body = sys.stdin.read()\n'
                'sys.stdout.write("// RF:" + " ".join(sys.argv[1:]) + "\\n")\n'
                'sys.stdout.write(body)\n')
      with open(fail_rf, 'w', encoding='utf-8') as f:
        f.write(shebang + 'import sys\n'
                'sys.stderr.write("synthetic rustfmt syntax error\\n")\n'
                'sys.exit(1)\n')
      for script in (fake_cf, fake_rf, fail_rf):
        os.chmod(script, stat.S_IRWXU)

      ok_out = os.path.join(tmp, 'formatted')
      rc, _, err = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--clang-format=' + fake_cf,
          '--clang-format-style=Google',
          '--rustfmt=' + fake_rf,
          '--rustfmt-config=' + rf_cfg,
          '--host-out-dir=' + os.path.join(ok_out, 'cpp'),
          '--guest-out-dir=' + os.path.join(ok_out, 'rust'),
          '--description-out=' + os.path.join(ok_out, 'desc.json'),
      ] + list(_WIDE_FILES))
      self.assertEqual(rc, 0, err)
      tree = testing_util.collect_tree(ok_out)
      first_cpp = tree['cpp/wide_host.h'].decode('utf-8').splitlines()[0]
      self.assertEqual(first_cpp,
                       '// CF:--style=Google --assume-filename=wide_host.h')
      first_rs = tree['rust/wide.rs'].decode('utf-8').splitlines()[0]
      self.assertEqual(
          first_rs,
          f'// RF:--edition 2021 --emit stdout --config-path {rf_cfg}')

      # When `--clang-format` succeeds and `--rustfmt` fails afterwards, G6.1
      # guarantees that NOTHING (not even the formatted C++ files) is written.
      fail_out = os.path.join(tmp, 'fail_out')
      os.makedirs(fail_out)
      rc_fail, _, err_fail = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--clang-format=' + fake_cf,
          '--rustfmt=' + fail_rf,
          '--host-out-dir=' + os.path.join(fail_out, 'cpp'),
          '--guest-out-dir=' + os.path.join(fail_out, 'rust'),
          '--description-out=' + os.path.join(fail_out, 'desc.json'),
      ] + list(_WIDE_FILES))
      self.assertEqual(rc_fail, 2)
      self.assertIn('synthetic rustfmt syntax error', err_fail)
      self.assertEqual(os.listdir(fail_out), [])

  def test_r4_12_uses_given_filename_not_symlink_target_cli(self):
    with tempfile.TemporaryDirectory() as tmp:
      real_rt = os.path.join(tmp, 'actual_runtime_target.widl')
      real_dm = os.path.join(tmp, 'actual_demo_target.widl')
      with open(real_rt, 'w', encoding='utf-8') as f:
        f.write(testing_util.runtime_text())
      with open(real_dm, 'w', encoding='utf-8') as f:
        f.write('#include "runtime.widl"\n'
                'interface demo { const uint32_t X = 1; }\n')
      link_rt = os.path.join(tmp, 'runtime.widl')
      link_dm = os.path.join(tmp, 'demo.widl')
      os.symlink(real_rt, link_rt)
      os.symlink(real_dm, link_dm)

      rc, _, err = testing_util.run_widl_gen_inproc(
          ['--werror', '--include-root=' + tmp, link_rt, link_dm])
      self.assertEqual((rc, err), (0, ''))

  def test_sources_gni_out_alone_and_with_custom_gen_include_dir(self):
    with tempfile.TemporaryDirectory() as tmp:
      # `--sources-gni-out` without `--host-out-dir` writes only the GNI file.
      gni_path = os.path.join(tmp, 'sub', 'sources.gni')
      rc, out, err = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--sources-gni-out=' + gni_path,
      ] + list(_WIDE_FILES))
      self.assertEqual((rc, out, err), (0, '', ''))
      self.assertEqual(
          list(testing_util.collect_tree(tmp).keys()), ['sub/sources.gni'])
      with open(gni_path, encoding='utf-8') as f:
        text = f.read()
      self.assertIn('cobalt_wasm_gen_host_sources = [\n', text)
      self.assertIn('  "//cobalt/wasm/gen/host/wide_glue.cc",\n', text)
      self.assertIn('  "//cobalt/wasm/gen/host/runtime_raw.h",\n', text)

      # Bare filename in cwd with custom `--gen-include-dir`:
      cwd_dir = os.path.join(tmp, 'cwd')
      os.makedirs(cwd_dir)
      sub = subprocess.run(
          [
              sys.executable,
              '-B',
              testing_util.WIDL_GEN_PATH,
              '--include-root=' + testing_util.WIDE_DIR,
              '--gen-include-dir=alt/my-gen',
              '--sources-gni-out=sources.gni',
          ] + list(_WIDE_FILES),
          cwd=cwd_dir,
          capture_output=True,
          text=True,
          check=False)
      self.assertEqual((sub.returncode, sub.stdout, sub.stderr), (0, '', ''))
      self.assertEqual(os.listdir(cwd_dir), ['sources.gni'])
      with open(os.path.join(cwd_dir, 'sources.gni'), encoding='utf-8') as f:
        custom_text = f.read()
      self.assertIn('alt_my_gen_sources = [\n', custom_text)
      self.assertIn('  "//alt/my-gen/wide_host.h",\n', custom_text)

      # Unwritable `--sources-gni-out` (existing directory) exits 2 cleanly.
      rc_bad, _, err_bad = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--sources-gni-out=' + cwd_dir,
      ] + list(_WIDE_FILES))
      self.assertEqual(rc_bad, 2)
      self.assertIn('widl_gen: error:', err_bad)
      self.assertNotIn('Traceback', err_bad)

  def test_sources_gni_out_is_all_or_nothing(self):
    with tempfile.TemporaryDirectory() as tmp:
      rt_path = os.path.join(tmp, 'runtime.widl')
      bad_path = os.path.join(tmp, 'bad.widl')
      with open(rt_path, 'w', encoding='utf-8') as f:
        f.write(testing_util.runtime_text())
      with open(bad_path, 'w', encoding='utf-8') as f:
        f.write('interface bad { const uint32_t X = -1; }\n')

      # Rule error (exit 1) does not write `--sources-gni-out`.
      gni_err = os.path.join(tmp, 'err_sources.gni')
      rc1, _, err1 = testing_util.run_widl_gen_inproc([
          '--include-root=' + tmp,
          '--sources-gni-out=' + gni_err,
          rt_path,
          bad_path,
      ])
      self.assertEqual(rc1, 1)
      self.assertIn('[R6.16]', err1)
      self.assertFalse(os.path.exists(gni_err))

      # Formatter failure after `sources_gni()` was built in memory writes
      # neither the C++/Rust files nor `sources.gni`, and leaves any existing
      # `sources.gni` untouched.
      fail_rf = os.path.join(tmp, 'fail_rustfmt.py')
      with open(fail_rf, 'w', encoding='utf-8') as f:
        f.write(f'#!{sys.executable}\n'
                'import sys\n'
                'sys.stderr.write("synthetic rustfmt failure\\n")\n'
                'sys.exit(1)\n')
      os.chmod(fail_rf, stat.S_IRWXU)

      out_dir = os.path.join(tmp, 'out')
      os.makedirs(out_dir)
      sentinel = os.path.join(out_dir, 'sources.gni')
      with open(sentinel, 'w', encoding='utf-8') as f:
        f.write('# sentinel\n')

      rc2, _, err2 = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--host-out-dir=' + os.path.join(out_dir, 'cpp'),
          '--guest-out-dir=' + os.path.join(out_dir, 'rust'),
          '--sources-gni-out=' + sentinel,
          '--rustfmt=' + fail_rf,
      ] + list(_WIDE_FILES))
      self.assertEqual(rc2, 2)
      self.assertIn('synthetic rustfmt failure', err2)
      self.assertEqual(
          testing_util.collect_tree(out_dir), {'sources.gni': b'# sentinel\n'})

  def test_include_dir_options_refuse_what_is_no_path_from_the_root(self):
    """`--gen-include-dir` goes into #include lines, include guards and
    `sources.gni`, as a path and as a part of a name (G7.6)."""
    with tempfile.TemporaryDirectory() as tmp:
      runtime = os.path.join(tmp, 'runtime.widl')
      with open(runtime, 'w', encoding='utf-8') as f:
        f.write(testing_util.runtime_text())
      for option in ('--gen-include-dir', '--core-include-dir'):
        for bad in ('', '/', '/abs/gen', '../gen', 'a/../b', 'a//b', '123/gen',
                    '_gen', 'a"b', 'a b', 'a$b', 'a\\b', './gen'):
          with self.subTest(option=option, bad=bad):
            gni = os.path.join(tmp, 'bad', 'sources.gni')
            rc, _, err = testing_util.run_widl_gen_inproc([
                '--include-root=' + tmp, f'{option}={bad}',
                '--sources-gni-out=' + gni, runtime
            ])
            self.assertEqual(rc, 2)
            self.assertIn('is not a path from the root of the source tree', err)
            self.assertFalse(os.path.exists(gni))
      gni = os.path.join(tmp, 'ok', 'sources.gni')
      rc, _, err = testing_util.run_widl_gen_inproc([
          '--include-root=' + tmp, '--gen-include-dir=alt/my-gen.v2/',
          '--sources-gni-out=' + gni, runtime
      ])
      self.assertEqual(rc, 0, err)
      with open(gni, encoding='utf-8') as f:
        text = f.read()
      self.assertIn('\nalt_my_gen_v2_sources = [\n', text)
      self.assertIn('  "//alt/my-gen.v2/runtime_host.h",\n', text)

  def test_rust_support_dir_option_trailing_slash_and_invalid_values(self):
    with tempfile.TemporaryDirectory() as tmp:
      out_plain = os.path.join(tmp, 'plain')
      rc0, _, err0 = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--guest-out-dir=' + out_plain,
      ] + list(_WIDE_FILES))
      self.assertEqual((rc0, err0), (0, ''))
      with open(os.path.join(out_plain, 'lib.rs'), encoding='utf-8') as f:
        self.assertNotIn('#[path', f.read())

      out_parent = os.path.join(tmp, 'parent')
      rc1, _, err1 = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--guest-out-dir=' + out_parent,
          '--rust-support-dir=..',
      ] + list(_WIDE_FILES))
      self.assertEqual((rc1, err1), (0, ''))
      with open(os.path.join(out_parent, 'lib.rs'), encoding='utf-8') as f:
        lib_parent = f.read()
      self.assertIn('#[allow(dead_code)]\n#[path = "../wire.rs"]\nmod wire;',
                    lib_parent)

      # Trailing `/` characters are dropped.
      out_slash = os.path.join(tmp, 'slash')
      rc2, _, err2 = testing_util.run_widl_gen_inproc([
          '--include-root=' + testing_util.WIDE_DIR,
          '--guest-out-dir=' + out_slash,
          '--rust-support-dir=../support///',
      ] + list(_WIDE_FILES))
      self.assertEqual((rc2, err2), (0, ''))
      with open(os.path.join(out_slash, 'lib.rs'), encoding='utf-8') as f:
        lib_slash = f.read()
      self.assertIn(
          '#[allow(dead_code)]\n#[path = "../support/callbacks.rs"]\n'
          'mod callbacks;', lib_slash)
      self.assertNotIn('support//', lib_slash)

      # Invalid paths are refused by argparse with exit status 2.
      for index, bad_dir in enumerate(
          ('', '/', '///', '/abs', '/abs/support/', 'a"b', 'a\\b', 'a\nb')):
        with self.subTest(bad_dir=bad_dir):
          bad_out = os.path.join(tmp, f'bad_out_{index}')
          rc_bad, out_bad, err_bad = testing_util.run_widl_gen_inproc([
              '--include-root=' + testing_util.WIDE_DIR,
              '--guest-out-dir=' + bad_out,
              '--rust-support-dir=' + bad_dir,
          ] + list(_WIDE_FILES))
          self.assertEqual((rc_bad, out_bad), (2, ''))
          self.assertIn('--rust-support-dir', err_bad)
          self.assertFalse(os.path.exists(bad_out))


class DeterminismTests(unittest.TestCase):
  """G6.2 and G4.5: repeated runs, CLI file permutations, and CRLF inputs."""

  def test_all_permutations_linear_include_chains_zoo_and_wide(self):
    # In `wide` (wide -> runtime) and `zoo` (zoo -> shapes -> runtime), the
    # include graph fixes a unique topological order, so every permutation of
    # CLI inputs yields byte-for-byte identical outputs across all files.
    for include_root, files in (
        (testing_util.WIDE_DIR, _WIDE_FILES),
        (testing_util.ZOO_DIR, _ZOO_FILES),
    ):
      baseline = None
      for perm in itertools.permutations(files):
        with tempfile.TemporaryDirectory() as tmp:
          rc, _, err = _run_all_outputs(include_root, perm, tmp)
          self.assertEqual(rc, 0, err)
          tree = testing_util.collect_tree(tmp)
        if baseline is None:
          baseline = tree
        else:
          self.assertEqual(tree, baseline)

  def test_permutations_with_independent_interface(self):
    # `extra` includes `runtime` and is independent of `shapes`/`zoo`.
    # Per-interface C++/Rust files and `lib.rs` remain byte-for-byte identical,
    # while `binding_description.json` orders `interfaces` by G4.5 postorder.
    with tempfile.TemporaryDirectory() as src_dir:
      for fpath in _ZOO_FILES:
        with open(fpath, 'rb') as src_f:
          data = src_f.read()
        with open(os.path.join(src_dir, os.path.basename(fpath)), 'wb') as out:
          out.write(data)
      f_rt = os.path.join(src_dir, 'runtime.widl')
      f_sh = os.path.join(src_dir, 'shapes.widl')
      f_zo = os.path.join(src_dir, 'zoo.widl')
      f_ex = os.path.join(src_dir, 'extra.widl')
      with open(f_ex, 'w', encoding='utf-8') as f:
        f.write('#include "runtime.widl"\n'
                'interface extra {\n'
                'MODULE_IMPORT uint32_t ping(uint32_t v);\n'
                'MODULE_EXPORT void pong(double v);\n'
                '}\n')

      orders = [
          [f_rt, f_sh, f_zo, f_ex],
          [f_ex, f_zo, f_sh, f_rt],
          [f_zo, f_ex, f_rt, f_sh],
      ]
      trees = []
      for order in orders:
        with tempfile.TemporaryDirectory() as tmp:
          rc, _, err = _run_all_outputs(src_dir, order, tmp)
          self.assertEqual(rc, 0, err)
          trees.append(testing_util.collect_tree(tmp))

    base = trees[0]
    for tree in trees[1:]:
      self.assertEqual(set(tree.keys()), set(base.keys()))
      for rel in base:
        if rel == 'binding_description.json':
          continue
        self.assertEqual(tree[rel], base[rel], f'{rel} changed across orders')

    desc0 = json.loads(trees[0]['binding_description.json'])
    desc1 = json.loads(trees[1]['binding_description.json'])
    self.assertEqual([i['name'] for i in desc0['interfaces']],
                     ['runtime', 'zoo', 'extra'])
    self.assertEqual([i['name'] for i in desc1['interfaces']],
                     ['runtime', 'extra', 'zoo'])
    self.assertEqual({i['name']: i for i in desc0['interfaces']},
                     {i['name']: i for i in desc1['interfaces']})

  def test_two_runs_and_helper_order_for_independent_included_interfaces(self):
    with open(testing_util.DEFAULT_RUNTIME_PATH, encoding='utf-8') as f:
      rt_text = f.read()
    files_text = {
        'runtime.widl':
            rt_text,
        'a.widl': ('#include "runtime.widl"\n'
                   'interface a {\n'
                   'struct S1 { string x; };\n'
                   'typedef bool Cb1();\n'
                   '}\n'),
        'b.widl': ('#include "runtime.widl"\n'
                   'interface b {\n'
                   'struct S2 { string y; };\n'
                   'typedef bool Cb2();\n'
                   '}\n'),
        'z.widl':
            ('#include "a.widl"\n'
             '#include "b.widl"\n'
             'interface z {\n'
             'MODULE_IMPORT void f(a::S1 x, b::S2 y, a::Cb1 c1, b::Cb2 c2);\n'
             'MODULE_EXPORT void g(a::S1 x, b::S2 y);\n'
             '}\n'),
    }
    with tempfile.TemporaryDirectory() as src_dir:
      for name, content in files_text.items():
        with open(os.path.join(src_dir, name), 'w', encoding='utf-8') as f:
          f.write(content)
      order_ab = [
          os.path.join(src_dir, x)
          for x in ('runtime.widl', 'a.widl', 'b.widl', 'z.widl')
      ]
      order_ba = [
          os.path.join(src_dir, x)
          for x in ('runtime.widl', 'b.widl', 'a.widl', 'z.widl')
      ]
      with tempfile.TemporaryDirectory() as out1, \
           tempfile.TemporaryDirectory() as out1_rep, \
           tempfile.TemporaryDirectory() as out2:
        r1, _, e1 = _run_all_outputs(src_dir, order_ab, out1)
        r1r, _, e1r = _run_all_outputs(src_dir, order_ab, out1_rep)
        r2, _, e2 = _run_all_outputs(src_dir, order_ba, out2)
        self.assertEqual(r1, 0, e1)
        self.assertEqual(r1r, 0, e1r)
        self.assertEqual(r2, 0, e2)
        t1 = testing_util.collect_tree(out1)
        t1_rep = testing_util.collect_tree(out1_rep)
        t2 = testing_util.collect_tree(out2)

    # Two runs with the same CLI order produce identical bytes everywhere.
    self.assertEqual(t1, t1_rep)

    # Swapping `a.widl` and `b.widl` leaves all other files identical and only
    # reorders the helper functions inside `cpp/z_glue.cc`.
    self.assertEqual(set(t1.keys()), set(t2.keys()))
    for rel, content in t1.items():
      if rel in ('binding_description.json', 'cpp/z_glue.cc'):
        continue
      self.assertEqual(content, t2[rel], f'Unexpected difference in {rel}')

    glue1 = t1['cpp/z_glue.cc'].decode('utf-8')
    glue2 = t2['cpp/z_glue.cc'].decode('utf-8')
    self.assertNotEqual(glue1, glue2)
    for sig in (
        'bool RunCobaltACb1(const WasmEnvPtr& env_, uint32_t id_)',
        'bool RunCobaltBCb2(const WasmEnvPtr& env_, uint32_t id_)',
        'size_t DataSize(const CobaltAS1& value)',
        'size_t DataSize(const CobaltBS2& value)',
        'void WriteStruct(PayloadWriter& writer, uint32_t address, '
        'const CobaltAS1& value)',
        'void WriteStruct(PayloadWriter& writer, uint32_t address, '
        'const CobaltBS2& value)',
    ):
      self.assertIn(sig, glue1)
      self.assertIn(sig, glue2)
    self.assertLess(glue1.index('CobaltAS1'), glue1.index('CobaltBS2'))
    self.assertLess(glue2.index('CobaltBS2'), glue2.index('CobaltAS1'))
    self.assertEqual(sorted(glue1.splitlines()), sorted(glue2.splitlines()))

  def test_crlf_line_endings_produce_identical_outputs(self):
    with tempfile.TemporaryDirectory() as lf_src, \
         tempfile.TemporaryDirectory() as crlf_src, \
         tempfile.TemporaryDirectory() as lf_out, \
         tempfile.TemporaryDirectory() as crlf_out:
      lf_files = []
      crlf_files = []
      for fpath in _ZOO_FILES:
        base = os.path.basename(fpath)
        with open(fpath, 'rb') as f:
          raw_lf = f.read().replace(b'\r\n', b'\n')
        raw_crlf = raw_lf.replace(b'\n', b'\r\n')
        lf_dest = os.path.join(lf_src, base)
        crlf_dest = os.path.join(crlf_src, base)
        with open(lf_dest, 'wb') as f:
          f.write(raw_lf)
        with open(crlf_dest, 'wb') as f:
          f.write(raw_crlf)
        lf_files.append(lf_dest)
        crlf_files.append(crlf_dest)

      r_lf, _, e_lf = _run_all_outputs(lf_src, lf_files, lf_out)
      r_cr, _, e_cr = _run_all_outputs(crlf_src, crlf_files, crlf_out)
      self.assertEqual(r_lf, 0, e_lf)
      self.assertEqual(r_cr, 0, e_cr)
      self.assertEqual(
          testing_util.collect_tree(lf_out),
          testing_util.collect_tree(crlf_out))


if __name__ == '__main__':
  unittest.main()
