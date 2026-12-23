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
"""Tests for bump_version_on_release."""

import base64
import contextlib
import io
import json
import os
import runpy
import subprocess
import unittest
from unittest import mock

import bump_version_on_release as mod

_HEADER = ('#define COBALT_MAJOR_VERSION "27"\n'
           '#define COBALT_VERSION "27.lts.10"\n')
_REPO = 'youtube/cobalt'
_SERVER = 'https://github.com'
_PR_URL = 'https://github.com/youtube/cobalt/pull/42\n'
_NOT_FOUND = 'gh: Not Found (HTTP 404)\n'
_EXISTS = 'gh: Reference already exists (HTTP 422)\n'


def _contents_json(content, sha='abc123'):
  encoded = base64.b64encode(content.encode('utf-8')).decode('ascii')
  return json.dumps({'sha': sha, 'content': encoded + '\n'})


class _FakeGh:
  """Records gh invocations and returns scripted (rc, stdout, stderr) tuples."""

  def __init__(self, routes):
    self.routes = routes
    self.calls = []
    self.stderrs = []

  def __call__(self, argv, *, stdout=None, stderr=None, text=None, check=True):
    assert stdout == subprocess.PIPE
    assert text is True
    self.calls.append(argv)
    self.stderrs.append(stderr)
    for pred, (rc, out, err) in self.routes:
      if pred(argv):
        if check and rc != 0:
          raise subprocess.CalledProcessError(rc, argv, output=out, stderr=err)
        return subprocess.CompletedProcess(argv, rc, out, err)
    raise AssertionError(f'Unexpected gh call: {argv}')


def _route_contains(token, rc=0, out='', err=''):
  return (lambda argv: any(token in arg for arg in argv), (rc, out, err))


def _happy_routes(content=_HEADER,
                  branch='27.lts',
                  post_rc=0,
                  post_err='',
                  probe_err=_NOT_FOUND):
  encoded_branch = branch.replace('+', '%2B')
  return [
      _route_contains(f'ref={encoded_branch}', out=_contents_json(content)),
      _route_contains('?ref=', rc=1, err=probe_err),
      _route_contains('list', out='[]\n'),
      _route_contains('git/ref/heads/', out='deadbeef\n'),
      (lambda argv: 'POST' in argv, (post_rc, '', post_err)),
      (lambda argv: 'PATCH' in argv, (0, '', '')),
      (lambda argv: 'PUT' in argv, (0, '', '')),
      (lambda argv: 'create' in argv, (0, _PR_URL, '')),
  ]


class BumpVersionOnReleaseTest(unittest.TestCase):

  def _run_bump(self, routes, tag='27.lts.10', override=''):
    fake = _FakeGh(routes)
    buf = io.StringIO()
    with mock.patch.object(
        mod.subprocess, 'run',
        side_effect=fake), contextlib.redirect_stdout(buf):
      mod.bump(tag, override, _REPO, _SERVER)
    return fake, buf.getvalue()

  def test_resolve_versions(self):
    for bad in ('25.lts.40_pre_check', 'v27.1', '27.LTS.1', '27.lts.1\n',
                '.lts.1', '27XltsY1'):
      with self.subTest(tag=bad):
        self.assertIsNone(mod.resolve_versions(bad, ''))
    self.assertEqual(
        mod.resolve_versions('27.lts.10', ''), ('27.lts', 10, '27.lts.11'))
    self.assertEqual(
        mod.resolve_versions('27.lts.10', '27.lts.20'),
        ('27.lts', 10, '27.lts.20'))
    for bad_override in ('28.lts.20', '27.main.20', '27.lts.x',
                         '27.lts.20_extra', 'v27.lts.20'):
      with self.subTest(override=bad_override):
        with self.assertRaisesRegex(
            mod.BumpError,
            f"next_version '{bad_override}' must look like 27.lts.<minor>."):
          mod.resolve_versions('27.lts.10', bad_override)

  def test_find_and_set_version(self):
    self.assertEqual(mod.find_version(_HEADER), '27.lts.10')
    for text in ('#define COBALT_MAJOR_VERSION "27"\n',
                 '#define COBALT_VERSION ""\n',
                 '// #define COBALT_VERSION "27.lts.9"\n',
                 '#define COBALT_VERSION "27.lts.9" // comment\n'):
      with self.subTest(text=text):
        self.assertIsNone(mod.find_version(text))
    content = ('// #define COBALT_VERSION "27.lts.9"\n' + _HEADER +
               '#define COBALT_VERSION "27.lts.10"\n\n')
    self.assertEqual(
        mod.set_version(content, '27.lts.11'),
        '// #define COBALT_VERSION "27.lts.9"\n'
        '#define COBALT_MAJOR_VERSION "27"\n'
        '#define COBALT_VERSION "27.lts.11"\n'
        '#define COBALT_VERSION "27.lts.11"\n\n')

  def test_bump_early_exits(self):
    cases = [
        ('non_release_tag', '25.lts.40_pre_check', '', [], None,
         '::notice::Tag \'25.lts.40_pre_check\' is not a '
         '<major>.<purpose>.<minor> release tag; skipping.'),
        ('annotation_escaped', 'bad\n::set-env::x%1\r', '', [], None,
         '::notice::Tag \'bad%0A::set-env::x%251%0D\' is not a '
         '<major>.<purpose>.<minor> release tag; skipping.'),
        ('missing_branch', '27.lts.10', '',
         [_route_contains('?ref=', rc=1, err=_NOT_FOUND)
         ], mod.BumpError, "No release branch found for tag '27.lts.10'."),
        ('probe_auth_error', '27.lts.10', '',
         [_route_contains('?ref=', rc=1, err='gh: Bad credentials (HTTP 401)')
         ], mod.BumpError, 'Failed to query cobalt/version.h on 27.lts: '
         'gh: Bad credentials \\(HTTP 401\\)'),
        ('unparseable_header', '27.lts.10', '',
         [_route_contains('?ref=27.lts', out=_contents_json('nope\n'))
         ], mod.BumpError, 'Failed to parse COBALT_VERSION'),
        ('non_numeric_minor', '27.lts.10', '', [
            _route_contains(
                '?ref=27.lts',
                out=_contents_json('#define COBALT_VERSION "27.lts.rc1"\n'))
        ], mod.BumpError, "Failed to parse minor version from '27.lts.rc1'"),
        ('unicode_digit_minor', '27.lts.10', '', [
            _route_contains(
                '?ref=27.lts',
                out=_contents_json('#define COBALT_VERSION "27.lts.\u00b2"\n'))
        ], mod.BumpError, "Failed to parse minor version from '27.lts.\u00b2'"),
        ('already_past', '27.lts.10', '', [
            _route_contains(
                '?ref=27.lts',
                out=_contents_json('#define COBALT_VERSION "27.lts.11"\n'))
        ], None, '::notice::27.lts is already at 27.lts.11 (> 27.lts.10); '
         'nothing to do.'),
        ('already_at_next_override', '27.lts.10', '27.lts.20', [
            _route_contains(
                '?ref=27.lts',
                out=_contents_json('#define COBALT_VERSION "27.lts.20"\n'))
        ], None, '::notice::27.lts is already at 27.lts.20; nothing to do.'),
        ('open_pr_exists', '27.lts.10', '', [
            _route_contains('?ref=27.lts', out=_contents_json(_HEADER)),
            _route_contains('list', out='[{"number": 99}]\n'),
        ], None, '::notice::A PR for bump-version-27.lts.11 is already open; '
         'nothing to do.'),
    ]
    for name, tag, override, routes, exc, text in cases:
      with self.subTest(case=name):
        fake = _FakeGh(routes)
        buf = io.StringIO()
        with mock.patch.object(
            mod.subprocess, 'run',
            side_effect=fake), contextlib.redirect_stdout(buf):
          if exc:
            with self.assertRaisesRegex(exc, text):
              mod.bump(tag, override, _REPO, _SERVER)
          else:
            mod.bump(tag, override, _REPO, _SERVER)
            self.assertIn(text, buf.getvalue())
        for argv in fake.calls:
          self.assertFalse(
              any(t in argv for t in ('POST', 'PATCH', 'PUT', 'create')))

  def test_bump_happy_path(self):
    behind = ('#define COBALT_MAJOR_VERSION "27"\n'
              '#define COBALT_VERSION "27.lts.9"\n')
    fake, out = self._run_bump(_happy_routes(content=behind))
    calls = fake.calls
    self.assertEqual(out, 'Current version on 27.lts: 27.lts.9\n' + _PR_URL)
    self.assertEqual(fake.stderrs,
                     [subprocess.PIPE, None, None, subprocess.PIPE, None, None])
    self.assertEqual(calls[0], [
        'gh', 'api', 'repos/youtube/cobalt/contents/cobalt/version.h'
        '?ref=27.lts'
    ])
    self.assertEqual(calls[1], [
        'gh', 'pr', 'list', '--repo', _REPO, '--head', 'bump-version-27.lts.11',
        '--state', 'open', '--json', 'number'
    ])
    self.assertEqual(calls[2], [
        'gh', 'api', 'repos/youtube/cobalt/git/ref/heads/27.lts', '--jq',
        '.object.sha'
    ])
    self.assertEqual(calls[3], [
        'gh', 'api', '-X', 'POST', 'repos/youtube/cobalt/git/refs', '-f',
        'ref=refs/heads/bump-version-27.lts.11', '-f', 'sha=deadbeef'
    ])
    expected_b64 = base64.b64encode(
        mod.set_version(behind, '27.lts.11').encode('utf-8')).decode('ascii')
    self.assertNotIn('\n', expected_b64)
    self.assertEqual(calls[4], [
        'gh', 'api', '-X', 'PUT',
        'repos/youtube/cobalt/contents/cobalt/version.h', '-f',
        'message=Update version.h for 27.lts.11\n\n'
        'Automated bump after release 27.lts.10 was published.\n\n'
        'Bug: 538269087', '-f', f'content={expected_b64}', '-f', 'sha=abc123',
        '-f', 'branch=bump-version-27.lts.11', '-f',
        'author[name]=cobalt-github-releaser-bot', '-f',
        'author[email]=cobalt-github-releaser-bot@google.com', '-f',
        'committer[name]=cobalt-github-releaser-bot', '-f',
        'committer[email]=cobalt-github-releaser-bot@google.com'
    ])
    self.assertEqual(calls[5], [
        'gh', 'pr', 'create', '--repo', _REPO, '--base', '27.lts', '--head',
        'bump-version-27.lts.11', '--title', 'Update version.h for 27.lts.11',
        '--reviewer', 'andrewsavage1,oxve,briantting', '--body',
        'Updates cobalt/version.h to 27.lts.11.\n\n'
        'Automated bump after release '
        '[27.lts.10](https://github.com/youtube/cobalt/releases/tag/27.lts.10)'
        ' was published.\n\nBug: 538269087'
    ])

  def test_bump_dot_one_plus_and_patch_fallback_with_override(self):
    bad_minor = '#define COBALT_VERSION "25.lts.rc1"\n'
    fake, _ = self._run_bump(
        _happy_routes(
            content=bad_minor, branch='25.lts.1+', post_rc=1, post_err=_EXISTS),
        tag='25.lts.40',
        override='25.lts.45')
    calls = fake.calls
    self.assertIn('?ref=25.lts.1%2B', calls[1][2])
    self.assertIn('repos/youtube/cobalt/git/ref/heads/25.lts.1+', calls[3][2])
    self.assertEqual(calls[5], [
        'gh', 'api', '-X', 'PATCH',
        'repos/youtube/cobalt/git/refs/heads/bump-version-25.lts.45', '-f',
        'sha=deadbeef', '-F', 'force=true'
    ])
    self.assertEqual(calls[7][calls[7].index('--base') + 1], '25.lts.1+')

  def test_bump_post_non_conflict_error_fails_loudly(self):
    for err in ('gh: Forbidden (HTTP 403)', 'gh: Invalid ref (HTTP 422)'):
      with self.subTest(err=err):
        routes = _happy_routes(post_rc=1, post_err=err)
        with self.assertRaisesRegex(
            mod.BumpError, 'Failed to create ref '
            'bump-version-27.lts.11'):
          self._run_bump(routes)

  def test_bump_pr_list_failure_fails_closed(self):
    routes = [
        _route_contains('?ref=27.lts', out=_contents_json(_HEADER)),
        _route_contains('list', rc=1),
    ]
    fake = _FakeGh(routes)
    with mock.patch.object(
        mod.subprocess, 'run',
        side_effect=fake), contextlib.redirect_stdout(io.StringIO()):
      with self.assertRaises(subprocess.CalledProcessError):
        mod.bump('27.lts.10', '', _REPO, _SERVER)
    self.assertEqual(len(fake.calls), 2)

  def test_main_and_entrypoint(self):
    base_env = {
        'TAG': '25.lts.40_pre_check',
        'NEXT_VERSION_OVERRIDE': '',
        'GITHUB_REPOSITORY': _REPO,
        'GITHUB_SERVER_URL': _SERVER,
    }
    with mock.patch.dict(
        os.environ, base_env,
        clear=True), mock.patch.object(mod, 'bump') as mock_bump:
      self.assertEqual(mod.main(), 0)
    mock_bump.assert_called_once_with('25.lts.40_pre_check', '', _REPO, _SERVER)

    err_env = dict(base_env, TAG='27.lts.10', NEXT_VERSION_OVERRIDE='bad')
    buf = io.StringIO()
    with mock.patch.dict(
        os.environ, err_env, clear=True), mock.patch.object(
            mod,
            'bump',
            side_effect=mod.BumpError(
                "next_version 'bad' must look like "
                '27.lts.<minor>.')) as mock_bump, contextlib.redirect_stdout(
                    buf):
      self.assertEqual(mod.main(), 1)
    mock_bump.assert_called_once_with('27.lts.10', 'bad', _REPO, _SERVER)
    self.assertEqual(
        buf.getvalue(),
        "::error::next_version 'bad' must look like 27.lts.<minor>.\n")

    buf = io.StringIO()
    with mock.patch.dict(
        os.environ, base_env, clear=True), contextlib.redirect_stdout(buf):
      with self.assertRaises(SystemExit) as ctx:
        runpy.run_path(mod.__file__, run_name='__main__')
    self.assertEqual(ctx.exception.code, 0)
    self.assertIn('::notice::', buf.getvalue())


if __name__ == '__main__':
  unittest.main()
