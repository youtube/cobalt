#!/usr/bin/env python3
# Copyright 2025 The Cobalt Authors. All Rights Reserved.
#
# Tests for archive_test_artifacts.py.
"""Tests for the archive_test_artifacts script."""

import os
import shutil
import tempfile
import unittest
from unittest import mock

import archive_test_artifacts


class TestArchiveTestArtifacts(unittest.TestCase):
  """Unit tests for archive collection logic."""

  def setUp(self):
    self.test_dir = tempfile.mkdtemp()
    self.old_cwd = os.getcwd()
    os.chdir(self.test_dir)
    # Match the likely real-world scenario where out is inside src
    self.source_dir = os.path.join(self.test_dir, 'src')
    self.out_dir = os.path.join(self.source_dir, 'out')
    self.dest_dir = os.path.join(self.test_dir, 'dest')
    os.makedirs(self.source_dir)
    os.makedirs(self.out_dir)
    os.makedirs(self.dest_dir)

  def tearDown(self):
    os.chdir(self.old_cwd)
    shutil.rmtree(self.test_dir)

  @mock.patch('tempfile.NamedTemporaryFile')
  @mock.patch('subprocess.check_call')
  def test_make_tar(self, mock_call, mock_temp):
    archive_path = os.path.join(self.dest_dir, 'test.tar.gz')
    file_lists = [
        (['file2', 'file1'], self.source_dir),
        (['file3'], self.out_dir),
    ]

    # Mock the temporary file objects
    mock_file1 = mock.MagicMock()
    mock_file1.name = '/tmp/fake_list1'
    mock_file2 = mock.MagicMock()
    mock_file2.name = '/tmp/fake_list2'
    mock_temp.side_effect = [mock_file1, mock_file2]

    # Mock getsize to avoid error when checking created file
    with mock.patch('os.path.getsize', return_value=1024):
      # pylint: disable=protected-access
      archive_test_artifacts._make_tar(archive_path, 'gz', 1, file_lists)

    self.assertTrue(mock_call.called)
    tar_cmd = mock_call.call_args[0][0]
    self.assertIn('--owner=0', tar_cmd)
    self.assertIn('--group=0', tar_cmd)
    self.assertIn('--numeric-owner', tar_cmd)

    # Verify file list content (sorted and newline-separated)
    mock_file1.write.assert_called_with('file1\nfile2')
    mock_file2.write.assert_called_with('file3')

  # Directories in the file lists are listed before tar runs, so fuse-overlayfs
  # settles their metadata first. Regular files and missing paths are skipped.
  @mock.patch('os.path.getsize', return_value=1024)
  @mock.patch('subprocess.check_call')
  def test_make_tar_lists_directories_first(self, mock_call,
                                            unused_mock_getsize):
    os.makedirs(os.path.join(self.source_dir, 'net', 'data', 'ssl'))
    with open(
        os.path.join(self.source_dir, 'file.txt'), 'w', encoding='utf-8') as f:
      f.write('data')
    archive_path = os.path.join(self.dest_dir, 'test.tar.gz')

    listed = []
    real_listdir = os.listdir

    def record_listdir(path):
      listed.append(path)
      return real_listdir(path)

    def check_order(unused_cmd):
      # The directory must already be listed when tar starts.
      self.assertEqual(listed, [os.path.join(self.source_dir, 'net/data/ssl/')])

    mock_call.side_effect = check_order
    with mock.patch('os.listdir', side_effect=record_listdir):
      # pylint: disable=protected-access
      archive_test_artifacts._make_tar(
          archive_path, 'gz', 1,
          [(['net/data/ssl/', 'file.txt', 'missing/'], self.source_dir)])
    self.assertTrue(mock_call.called)

  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_linux_style(self, mock_make_tar):
    # Setup mock runtime_deps
    target_name = 'my_test'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('base_unittests\n')
      f.write('../../cobalt/test/data/file.txt\n')
      f.write('obj/some_file.o\n')  # Should be excluded

    archive_test_artifacts.create_archive(
        targets=['cobalt/test:my_test'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=False,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=False)

    self.assertTrue(mock_make_tar.called)
    file_list = mock_make_tar.call_args[0][3][0][0]

    # os.path.relpath(os.path.join(out_dir, 'base_unittests'))
    # Since out_dir is absolute and we are in test_dir:
    # it will be 'src/out/base_unittests'
    self.assertIn(
        os.path.relpath(os.path.join(self.out_dir, 'base_unittests')),
        file_list)
    # Rebase all files to be relative to their respective root (source or
    # out dir) to be able to flatten them below. Chromium test runners
    # have access to the source directory in '../..' which ours (ODTs
    # especially) do not.
    # rel_path = os.path.relpath(os.path.join(tar_root, line.strip()))
    self.assertIn('cobalt/test/data/file.txt', file_list)

  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_android_style(self, mock_make_tar):
    # Android style: flatten_deps=True, archive_per_target=True
    target_name = 'my_test'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('base_unittests\n')
      f.write('../../cobalt/test/data/file.txt\n')

    archive_test_artifacts.create_archive(
        targets=['cobalt/test:my_test'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=True,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=True)

    self.assertTrue(mock_make_tar.called)
    file_lists = mock_make_tar.call_args[0][3]

    out_deps = file_lists[0][0]
    src_deps = file_lists[1][0]

    # base_unittests goes to out_deps because it doesn't start with ../../
    self.assertIn('base_unittests', out_deps)
    # ../../cobalt/test/data/file.txt starts with ../../
    self.assertIn('cobalt/test/data/file.txt', src_deps)

  @mock.patch('os.path.getsize', return_value=1024)
  @mock.patch('subprocess.check_call')
  def test_create_archive_browsertests_redirection(self, mock_call,
                                                   unused_mock_getsize):
    # Setup mock runtime_deps for another target to ensure
    # it still runs if mixed
    target_name = 'my_test'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('base_unittests\n')

    archive_test_artifacts.create_archive(
        targets=[
            'cobalt/test:my_test',
            'cobalt/testing/browser_tests:cobalt_browsertests'
        ],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=False,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=False)

    # Verify specialized script was called
    # The first call should be to collect_test_artifacts.py
    # The second call (from _make_tar) should be to tar
    self.assertEqual(mock_call.call_count, 2)

    collect_cmd = mock_call.call_args_list[0][0][0]
    self.assertIn('collect_test_artifacts.py', collect_cmd[1])
    self.assertIn(self.out_dir, collect_cmd)
    self.assertIn('cobalt_browsertests_deps.tar.gz', collect_cmd)
    self.assertIn('--compression', collect_cmd)
    self.assertIn('gz', collect_cmd)

    tar_cmd = mock_call.call_args_list[1][0][0]
    self.assertIn('tar', tar_cmd)

  @mock.patch('os.path.getsize', return_value=1024)
  @mock.patch('subprocess.check_call')
  def test_create_archive_browsertests_loader_android(self, mock_call,
                                                      unused_mock_getsize):
    target_path = 'cobalt/testing/browser_tests'
    target_name = 'cobalt_browsertests_loader'
    deps_dir = os.path.join(self.out_dir, 'starboard', 'gen.runtime',
                            target_path)
    os.makedirs(deps_dir, exist_ok=True)
    deps_file = os.path.join(deps_dir,
                             f'{target_name}__test_runner_script.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('cobalt_browsertests_loader_apk/cobalt_browsertests_loader.apk\n')
      f.write('./libcobalt_browsertests.so\n')
      f.write('cobalt_shell.pak.info\n')
      f.write('starboard/obj/cobalt/aosp/cobalt_apk_java.javac.jar\n')
      f.write('../../cobalt/test/data/file.txt\n')

    archive_test_artifacts.create_archive(
        targets=[f'{target_path}:{target_name}'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=True,
        use_android_deps_path=True,
        compression='gz',
        compression_level=1,
        flatten_deps=True)

    self.assertEqual(mock_call.call_count, 2)
    collect_cmd = mock_call.call_args_list[0][0][0]
    self.assertIn('collect_test_artifacts.py', collect_cmd[1])
    self.assertIn('android_test_host_deps.tar.gz', collect_cmd)
    self.assertIn('--toolchain-only', collect_cmd)
    self.assertEqual(mock_call.call_args_list[0][1].get('cwd'), self.source_dir)

    tar_cmd = mock_call.call_args_list[1][0][0]
    self.assertIn('tar', tar_cmd)
    self.assertIn(
        os.path.join(self.dest_dir, 'cobalt_browsertests_loader_deps.tar.gz'),
        tar_cmd)

  @mock.patch('os.path.getsize', return_value=1024)
  @mock.patch('subprocess.check_call')
  def test_create_archive_android_emits_slim_host_deps_once_and_reuses_it(
      self, mock_call, unused_mock_getsize):
    for pkg, name in (('base', 'base_unittests'),
                      ('cobalt/testing/browser_tests', 'cobalt_browsertests')):
      p = os.path.join(self.out_dir, 'gen.runtime', pkg,
                       f'{name}__test_runner_script.runtime_deps')
      os.makedirs(os.path.dirname(p), exist_ok=True)
      with open(p, 'w', encoding='utf-8') as f:
        f.write(f'{name}_apk/{name}-debug.apk\n../../cobalt/test/data/f.txt\n')

    def run(targets):
      archive_test_artifacts.create_archive(
          targets=targets,
          source_dir=self.source_dir,
          out_dir=self.out_dir,
          destination_dir=self.dest_dir,
          archive_per_target=True,
          use_android_deps_path=True,
          compression='gz',
          compression_level=1,
          flatten_deps=True)

    run([
        'base:base_unittests',
        'cobalt/testing/browser_tests:cobalt_browsertests'
    ])
    self.assertEqual(mock_call.call_count, 3)
    self.assertIn('android_test_host_deps.tar.gz',
                  mock_call.call_args_list[0][0][0])
    self.assertIn('--toolchain-only', mock_call.call_args_list[0][0][0])
    self.assertEqual([c[0][0][0] for c in mock_call.call_args_list[1:]],
                     ['tar', 'tar'])

    with open(
        os.path.join(self.dest_dir, 'android_test_host_deps.tar.gz'),
        'w',
        encoding='utf-8') as f:
      f.write('cached')
    mock_call.reset_mock()
    run(['cobalt/testing/browser_tests:cobalt_browsertests'])
    self.assertEqual([c[0][0][0] for c in mock_call.call_args_list], ['tar'])

  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_relative_paths(self, mock_make_tar):
    # Regression test for relative paths.
    # We are already in self.test_dir (temp). Use relative paths to src and out.
    rel_source = 'src'
    rel_out = 'src/out'
    target_name = 'rel_test'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('binary\n')
      f.write('../../data.txt\n')

    archive_test_artifacts.create_archive(
        targets=[f'path:{target_name}'],
        source_dir=rel_source,
        out_dir=rel_out,
        destination_dir='dest',
        archive_per_target=True,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=True)

    self.assertTrue(mock_make_tar.called)
    file_lists = mock_make_tar.call_args[0][3]

    # Verify that the base_dirs passed to _make_tar are now absolute
    # (or at least resolved correctly relative to current cwd)
    out_base_dir = file_lists[0][1]
    src_base_dir = file_lists[1][1]

    # In our script, we now call os.path.abspath(base_dir) inside _make_tar.
    # To test that the logic in create_archive correctly passes the relative
    # paths which then get converted, we'll check that create_archive
    # didn't crash and passed the expected relative roots.
    self.assertEqual(out_base_dir, rel_out)
    self.assertEqual(src_base_dir, rel_source)

  def test_find_strip_tool(self):
    # Test discovery of llvm-strip under source_dir
    fake_llvm_strip = os.path.join(self.source_dir, 'third_party', 'llvm-build',
                                   'Release+Asserts', 'bin', 'llvm-strip')
    os.makedirs(os.path.dirname(fake_llvm_strip), exist_ok=True)
    with open(fake_llvm_strip, 'w', encoding='utf-8') as f:
      f.write('fake-strip')
    # pylint: disable=protected-access
    found = archive_test_artifacts._find_strip_tool(self.source_dir)
    self.assertEqual(found, fake_llvm_strip)

  @mock.patch(
      'archive_test_artifacts._find_strip_tool',
      return_value='/fake/llvm-strip')
  @mock.patch('subprocess.run')
  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_with_strip(self, mock_make_tar, mock_run,
                                     mock_strip_tool):
    del mock_strip_tool
    target_name = 'stripped_target'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('libsample.so\n')

    # Create dummy .so file
    sample_so = os.path.join(self.out_dir, 'libsample.so')
    with open(sample_so, 'w', encoding='utf-8') as f:
      f.write('dummy elf binary content')

    archive_test_artifacts.create_archive(
        targets=[f'starboard:{target_name}'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=True,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=True,
        strip_binaries=True)

    # Verify llvm-strip was invoked with --strip-unneeded
    self.assertTrue(mock_run.called)
    strip_cmd = mock_run.call_args[0][0]
    self.assertEqual(strip_cmd[0], '/fake/llvm-strip')
    self.assertEqual(strip_cmd[1], '--strip-unneeded')
    self.assertEqual(strip_cmd[2], '-o')
    self.assertEqual(strip_cmd[4], sample_so)
    self.assertTrue(mock_make_tar.called)

  @mock.patch(
      'archive_test_artifacts._find_strip_tool',
      return_value='/fake/llvm-strip')
  @mock.patch('subprocess.run')
  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_without_strip(self, mock_make_tar, mock_run,
                                        mock_strip_tool):
    del mock_strip_tool
    target_name = 'unstripped_target'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('libsample.so\n')

    sample_so = os.path.join(self.out_dir, 'libsample.so')
    with open(sample_so, 'w', encoding='utf-8') as f:
      f.write('dummy elf binary content')

    archive_test_artifacts.create_archive(
        targets=[f'starboard:{target_name}'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=True,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=True,
        strip_binaries=False)

    # Verify strip was NOT invoked
    self.assertFalse(mock_run.called)
    self.assertTrue(mock_make_tar.called)

  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_skips_duplicate_evergreen_app_so(self, mock_make_tar):
    target_name = 'update_client_unittests_loader'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('./libupdate_client_unittests.so\n')
      f.write('./libloader_app.so\n')
      f.write('app/update_client_unittests/lib/libupdate_client_unittests.so\n')
      f.write(
          'app/update_client_unittests/lib/libupdate_client_unittests.lz4\n')
      f.write(
          'app/update_client_unittests/lib/libupdate_client_unittests.zst\n')
      f.write('app/update_client_unittests/content/icudtl.dat\n')
      f.write('app/noop_sandbox/lib/libnoop_sandbox.so\n')

    archive_test_artifacts.create_archive(
        targets=[f'components/update_client:{target_name}'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=True,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=True)

    self.assertTrue(mock_make_tar.called)
    out_deps = mock_make_tar.call_args[0][3][0][0]
    self.assertIn('libupdate_client_unittests.so', out_deps)
    self.assertIn('libloader_app.so', out_deps)
    self.assertIn('app/update_client_unittests/content/icudtl.dat', out_deps)
    self.assertIn('app/noop_sandbox/lib/libnoop_sandbox.so', out_deps)
    self.assertNotIn(
        'app/update_client_unittests/lib/libupdate_client_unittests.so',
        out_deps)
    self.assertNotIn(
        'app/update_client_unittests/lib/libupdate_client_unittests.lz4',
        out_deps)
    self.assertNotIn(
        'app/update_client_unittests/lib/libupdate_client_unittests.zst',
        out_deps)

  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_keeps_compressed_testdata(self, mock_make_tar):
    target_name = 'starboard_unittests'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('starboard/libsanitizer_shared_hooks.so\n')
      f.write('starboard/starboard_unittests\n')
      f.write('starboard/test/starboard/elf_loader/testdata/compressed.lz4\n')
      f.write('starboard/test/starboard/elf_loader/testdata/compressed.zst\n')
      f.write('starboard/test/starboard/elf_loader/testdata/uncompressed\n')

    archive_test_artifacts.create_archive(
        targets=[f'starboard:{target_name}'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=True,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=True)

    self.assertTrue(mock_make_tar.called)
    out_deps = mock_make_tar.call_args[0][3][0][0]
    self.assertIn('starboard/libsanitizer_shared_hooks.so', out_deps)
    self.assertIn('starboard/starboard_unittests', out_deps)
    self.assertIn('starboard/test/starboard/elf_loader/testdata/compressed.lz4',
                  out_deps)
    self.assertIn('starboard/test/starboard/elf_loader/testdata/compressed.zst',
                  out_deps)
    self.assertIn('starboard/test/starboard/elf_loader/testdata/uncompressed',
                  out_deps)

  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_keeps_cobalt_loader_app_so(self, mock_make_tar):
    target_name = 'cobalt_loader'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('./libcobalt.so\n')
      f.write('app/cobalt/lib/libcobalt.so\n')
      f.write('app/cobalt/lib/libcobalt.lz4\n')
      f.write('app/cobalt/lib/libcobalt.zst\n')

    archive_test_artifacts.create_archive(
        targets=[f'//cobalt:{target_name}'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=False,
        use_android_deps_path=False,
        compression='zstd',
        compression_level=1,
        flatten_deps=False)

    self.assertTrue(mock_make_tar.called)
    file_list = mock_make_tar.call_args[0][3][0][0]
    self.assertIn(
        os.path.relpath(os.path.join(self.out_dir, 'libcobalt.so')), file_list)
    self.assertIn(
        os.path.relpath(
            os.path.join(self.out_dir, 'app/cobalt/lib/libcobalt.so')),
        file_list)
    self.assertNotIn(
        os.path.relpath(
            os.path.join(self.out_dir, 'app/cobalt/lib/libcobalt.lz4')),
        file_list)

  @mock.patch('archive_test_artifacts._make_tar')
  def test_create_archive_keeps_app_so_without_root_so(self, mock_make_tar):
    target_name = 'sandbox_only_loader'
    deps_file = os.path.join(self.out_dir, f'{target_name}.runtime_deps')
    with open(deps_file, 'w', encoding='utf-8') as f:
      f.write('app/custom/lib/libcustom.so\n')

    archive_test_artifacts.create_archive(
        targets=[f'cobalt/updater:{target_name}'],
        source_dir=self.source_dir,
        out_dir=self.out_dir,
        destination_dir=self.dest_dir,
        archive_per_target=True,
        use_android_deps_path=False,
        compression='gz',
        compression_level=1,
        flatten_deps=True)

    self.assertTrue(mock_make_tar.called)
    out_deps = mock_make_tar.call_args[0][3][0][0]
    self.assertIn('app/custom/lib/libcustom.so', out_deps)


if __name__ == '__main__':
  unittest.main()
