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
"""Unit tests for auto_label_kokoro.py."""

import contextlib
import io
import json
import os
import pathlib
import runpy
import subprocess
import tempfile
import unittest
from unittest import mock

import auto_label_kokoro

_ENV = {'REPO': 'youtube/cobalt', 'RUN_ID': '987', 'HEAD_SHA': 'deadbeef'}
_FILES = {'pr_number': b'42\n', 'affects_tvos': b'true\n'}


def _pr(sha='deadbeef', state='open', draft=False, assoc='MEMBER'):
  return {
      'head': {
          'sha': sha
      },
      'state': state,
      'draft': draft,
      'user': {
          'login': 'dev'
      },
      'author_association': assoc,
  }


class AutoLabelKokoroTest(unittest.TestCase):

  def _run(self,
           *,
           files=None,
           pr=None,
           perm='none',
           fail_on=None,
           entrypoint=False):
    calls = []
    files = _FILES if files is None else files
    pr = _pr() if pr is None else pr

    def fake_gh(argv, **kwargs):
      calls.append((argv, kwargs))
      if fail_on and fail_on in argv:
        raise subprocess.CalledProcessError(1, argv)
      if argv[1] == 'run':
        dest = pathlib.Path(argv[argv.index('--dir') + 1])
        dest.mkdir(parents=True, exist_ok=True)
        for name, data in files.items():
          (dest / name).write_bytes(data)
      elif argv[1] == 'api':
        return json.dumps(pr) if '/pulls/' in argv[2] else f'{perm}\n'
      return ''

    with tempfile.TemporaryDirectory() as tmp, mock.patch.object(
        subprocess, 'check_output',
        side_effect=fake_gh), (contextlib.redirect_stdout(
            io.StringIO())) as buf:
      env = {**_ENV, 'RUNNER_TEMP': tmp}
      if entrypoint:
        script = str(pathlib.Path(__file__).with_name('auto_label_kokoro.py'))
        with mock.patch.dict(os.environ, env, clear=True):
          with self.assertRaises(SystemExit) as exc:
            runpy.run_path(script, run_name='__main__')
        return exc.exception.code, buf.getvalue(), calls
      return auto_label_kokoro.main(env), buf.getvalue(), calls

  def test_download_and_pr_number_validation(self):
    code, out, calls = self._run(fail_on='download')
    self.assertEqual(
        (code, out, len(calls)),
        (1, '::error::No result: tvOS Impact run 987 was cancelled.\n', 1),
    )
    for files in (
        {},
        {
            'pr_number': b''
        },
        {
            'pr_number': b'12a'
        },
        {
            'pr_number': '４２'.encode()
        },
    ):
      code, out, calls = self._run(files=files)
      self.assertEqual((code, out, len(calls)),
                       (1, '::error::Invalid PR number.\n', 1))
    # Truncation at 32 bytes, whitespace stripping, and invalid UTF-8 replace.
    code, out, calls = self._run(files={
        'pr_number': b' 4\t2' + b' ' * 27 + b'59',
        'affects_tvos': b''
    })
    self.assertEqual(code, 0)
    self.assertEqual(calls[1][0][2], 'repos/youtube/cobalt/pulls/425')
    self.assertIn("didn't finish. Labeling anyway.", out)
    code, out, _ = self._run(files={
        'pr_number': b'42',
        'affects_tvos': b'\xfftrue '
    })
    self.assertEqual(code, 0)
    self.assertIn("didn't finish. Labeling anyway.", out)

  def test_pr_and_committer_gates(self):
    code, out, calls = self._run(pr=_pr(sha='other'))
    self.assertEqual((code, out, len(calls)),
                     (0, "PR #42 head isn't deadbeef.\n", 2))
    for pr in (_pr(state='closed'), _pr(draft=True), _pr(draft=None)):
      code, out, calls = self._run(pr=pr)
      self.assertEqual((code, out, len(calls)),
                       (0, 'PR #42 is closed or a draft.\n', 2))

    code, out, calls = self._run(
        pr=_pr(assoc='NONE'),
        fail_on='repos/youtube/cobalt/collaborators/dev/permission')
    self.assertEqual(
        (code, out, len(calls)),
        (0, 'dev: association NONE, permission none\nNot a committer.\n', 3),
    )
    for assoc, perm in (('OWNER', 'none'), ('COLLABORATOR', 'none'),
                        ('NONE', 'admin'), ('NONE', 'write')):
      code, out, calls = self._run(pr=_pr(assoc=assoc), perm=perm)
      self.assertEqual(
          (code, out, len(calls)),
          (0, f'dev: association {assoc}, permission {perm}\n', 4),
      )

  def test_affects_tvos_errors_and_entrypoint(self):
    code, out, calls = self._run(files={
        'pr_number': b'42',
        'affects_tvos': b'false'
    })
    self.assertEqual(
        (code, out, len(calls)),
        (0, 'dev: association MEMBER, permission none\n'
         "PR #42 doesn't affect tvOS.\n", 3),
    )
    code, out, calls = self._run(files={'pr_number': b'42'}, entrypoint=True)
    self.assertEqual(
        (code, out),
        (0, 'dev: association MEMBER, permission none\n'
         "tvOS Impact analysis didn't finish. Labeling anyway.\n"),
    )
    self.assertEqual(
        [argv for argv, _ in calls],
        [
            [
                'gh', 'run', 'download', '987', '--repo', 'youtube/cobalt',
                '--name', 'tvos-impact', '--dir', calls[0][0][-1]
            ],
            ['gh', 'api', 'repos/youtube/cobalt/pulls/42'],
            [
                'gh', 'api',
                'repos/youtube/cobalt/collaborators/dev/permission', '--jq',
                '.permission'
            ],
            [
                'gh', 'pr', 'edit', '42', '--repo', 'youtube/cobalt',
                '--add-label', 'kokoro:run'
            ],
        ],
    )
    self.assertTrue(all(kw == {'encoding': 'utf-8'} for _, kw in calls))
    with self.assertRaises(subprocess.CalledProcessError):
      self._run(fail_on='repos/youtube/cobalt/pulls/42')
    with self.assertRaises(subprocess.CalledProcessError):
      self._run(fail_on='edit')


if __name__ == '__main__':
  unittest.main()
