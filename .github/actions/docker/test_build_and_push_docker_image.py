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
"""Unit tests for build_and_push_docker_image."""

import contextlib
import io
import os
import runpy
import unittest
from unittest import mock

import build_and_push_docker_image

_IMAGE = 'ghcr.io/youtube/cobalt/linux'
_SHA_REF, _FLOATING_REF = f'{_IMAGE}:deadbeef', f'{_IMAGE}:main'
_ENV = {
    'DOCKER_SERVICE': 'linux',
    'DOCKER_COMPOSE_IMAGE': _IMAGE,
    'DOCKER_CONTENT_SHA': 'deadbeef',
    'DOCKER_FLOATING_TAG': 'main',
}
_OK, _FAIL = mock.Mock(returncode=0), mock.Mock(returncode=1)


class BuildAndPushDockerImageTest(unittest.TestCase):

  def setUp(self):
    self.stdout, self.stderr = io.StringIO(), io.StringIO()
    stack = contextlib.ExitStack()
    self.addCleanup(stack.close)
    stack.enter_context(mock.patch.dict(os.environ, _ENV, clear=True))
    stack.enter_context(contextlib.redirect_stdout(self.stdout))
    stack.enter_context(contextlib.redirect_stderr(self.stderr))
    self.run_mock = stack.enter_context(
        mock.patch('subprocess.run', return_value=_OK))
    self.sleep = stack.enter_context(mock.patch('time.sleep'))
    self.rand = stack.enter_context(
        mock.patch('random.randrange', return_value=3))

  def _cmds(self):
    self.assertTrue(
        all(c.kwargs == {'check': False} for c in self.run_mock.call_args_list))
    return [call.args[0] for call in self.run_mock.call_args_list]

  def test_happy_path_and_missing_floating_tag(self):
    self.assertEqual(build_and_push_docker_image.main(), 0)
    self.assertEqual(self._cmds(), [
        ['docker', 'compose', 'build', 'linux'],
        ['docker', 'tag', _IMAGE, _SHA_REF],
        ['docker', 'push', _SHA_REF],
        ['docker', 'tag', _IMAGE, _FLOATING_REF],
        ['docker', 'push', _FLOATING_REF],
    ])
    self.sleep.assert_not_called()
    self.assertIn(f'+ docker push {_SHA_REF}\n', self.stderr.getvalue())
    self.assertNotIn('+ docker', self.stdout.getvalue())
    self.assertNotIn('::', self.stderr.getvalue())
    self.run_mock.reset_mock()
    del os.environ['DOCKER_FLOATING_TAG']
    self.assertEqual(build_and_push_docker_image.main(), 0)
    self.assertEqual(len(self._cmds()), 3)

  def test_fatal_failures_exit_early(self):
    for fail_at in (0, 1):
      with self.subTest(fail_at=fail_at):
        self.run_mock.reset_mock()
        self.run_mock.side_effect = [_OK] * fail_at + [_FAIL]
        with self.assertRaises(SystemExit) as ctx:
          runpy.run_path(
              build_and_push_docker_image.__file__, run_name='__main__')
        self.assertEqual((ctx.exception.code, len(self._cmds())),
                         (1, fail_at + 1))

  def test_push_retries_and_exhaustion(self):
    self.run_mock.side_effect = [_OK] * 2 + [_FAIL] * 2 + [_OK] * 3
    self.assertEqual(build_and_push_docker_image.main(), 0)
    self.assertEqual(self.sleep.call_args_list, [mock.call(5), mock.call(7)])
    self.rand.assert_called_with(5)
    self.assertEqual(self._cmds()[-1], ['docker', 'push', _FLOATING_REF])
    self.run_mock.reset_mock()
    self.sleep.reset_mock()
    self.run_mock.side_effect = [_OK] * 2 + [_FAIL] * 5
    self.assertEqual(build_and_push_docker_image.main(), 1)
    self.assertEqual(self._cmds().count(['docker', 'push', _SHA_REF]), 5)
    self.assertEqual(self.sleep.call_args_list,
                     [mock.call(n) for n in (5, 7, 9, 11)])
    self.assertIn(f'::error::Failed to push {_SHA_REF} after 5 attempts.\n',
                  self.stdout.getvalue())
    self.assertNotIn('::', self.stderr.getvalue())

  def test_floating_failures_warn_without_retry(self):
    warn = (f'::warning::Failed to push convenience tag {_FLOATING_REF}; '
            'ignoring.\n')
    for expected_count, fail_at in enumerate((3, 4), 1):
      with self.subTest(fail_at=fail_at):
        self.run_mock.reset_mock()
        self.run_mock.side_effect = [_OK] * fail_at + [_FAIL]
        self.assertEqual(build_and_push_docker_image.main(), 0)
        self.sleep.assert_not_called()
        self.assertEqual(len(self._cmds()), fail_at + 1)
        self.assertEqual(self.stdout.getvalue().count(warn), expected_count)


if __name__ == '__main__':
  unittest.main()
