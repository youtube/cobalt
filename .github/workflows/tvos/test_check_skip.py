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
"""Unit tests for check_skip.py."""

import contextlib
import io
import os
import runpy
import subprocess
import tempfile
import unittest
from unittest import mock

import check_skip

_REPO = 'youtube/cobalt'
_PR = '42'
_SHA = 'abc123'
_SUFFIX = '@ abc123 (synchronize))'


def _runs(*items):
  return {'workflow_runs': list(items)}


def _item(display_title, status, run_id=None, conclusion=None):
  entry = {'display_title': display_title, 'status': status}
  if run_id is not None:
    entry['id'] = run_id
  if conclusion is not None:
    entry['conclusion'] = conclusion
  return entry


def _env(output_path, is_draft='false'):
  return {
      'REPO': _REPO,
      'PR_NUMBER': _PR,
      'COMMIT_SHA': _SHA,
      'RUN_NAME_SUFFIX': _SUFFIX,
      'IS_DRAFT': is_draft,
      'GITHUB_OUTPUT': output_path,
  }


class CheckSkipTest(unittest.TestCase):

  def _mock_sleep(self):
    patcher = mock.patch.object(check_skip.time, 'sleep')
    self.addCleanup(patcher.stop)
    return patcher.start()

  def _run_main(self, *, is_draft='false', entrypoint=False):
    with tempfile.NamedTemporaryFile('r+', encoding='utf-8') as out:
      with mock.patch.dict(
          os.environ, _env(out.name, is_draft=is_draft),
          clear=True), contextlib.redirect_stdout(io.StringIO()) as buf:
        if entrypoint:
          with self.assertRaises(SystemExit) as exc:
            runpy.run_path(check_skip.__file__, run_name='__main__')
          code = exc.exception.code
        else:
          code = check_skip.main()
      out.seek(0)
      return code, buf.getvalue(), out.read()

  def test_gh_api(self):
    ok = subprocess.CompletedProcess(['gh'], 0, stdout='{"ok": true}')
    with mock.patch.object(
        check_skip.subprocess, 'run', return_value=ok) as run_mock:
      self.assertEqual(check_skip.gh_api('repos/x/y'), {'ok': True})
    run_mock.assert_called_once_with(
        ['gh', 'api', 'repos/x/y'],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        encoding='utf-8',
        check=True,
        timeout=30,
    )
    effects = [
        subprocess.CompletedProcess(['gh'], 0, stdout='[]'),
        subprocess.CompletedProcess(['gh'], 0, stdout='not-json'),
        subprocess.CalledProcessError(1, ['gh'], stderr='HTTP 403\n'),
        subprocess.CalledProcessError(1, ['gh']),
        subprocess.TimeoutExpired(['gh'], 30),
    ]
    with mock.patch.object(
        check_skip.subprocess,
        'run',
        side_effect=effects,
    ), contextlib.redirect_stderr(io.StringIO()) as err_buf:
      for _ in effects:
        self.assertIsNone(check_skip.gh_api('p'))
    self.assertIn('HTTP 403', err_buf.getvalue())
    self.assertIn('::warning::gh api p failed:', err_buf.getvalue())

  def test_list_runs(self):
    expected = [{'id': 1}]
    with mock.patch.object(
        check_skip, 'gh_api', return_value=_runs(*expected)) as api_mock:
      self.assertEqual(
          check_skip.list_runs(_REPO, 'tvos_impact.yaml', 'event=pull_request'),
          expected,
      )
    api_mock.assert_called_once_with(
        f'repos/{_REPO}/actions/workflows/tvos_impact.yaml/runs'
        '?event=pull_request&per_page=100')
    for bad in (None, {}, {'workflow_runs': None}, {'workflow_runs': 1}):
      with mock.patch.object(check_skip, 'gh_api', return_value=bad):
        self.assertEqual(check_skip.list_runs(_REPO, 'w.yaml', 'q=1'), [])

  def test_wait_for_label_run(self):
    sleep_mock = self._mock_sleep()
    impact_title = f'tvOS Impact ({_SUFFIX}'
    label_title = 'Auto Label Kokoro (tvOS Impact run 99)'
    done_label = _item(label_title, 'completed', conclusion='success')
    impact_pages = [
        _runs(
            _item('other', 'completed', run_id=1),
            _item(None, 'completed', run_id=99),
            _item(impact_title, 'in_progress', run_id=99),
        ),
        _runs(_item(impact_title, 'completed', run_id=99)),
    ]
    label_pages = [
        _runs(
            _item('Auto Label Kokoro (tvOS Impact run 1)', 'completed'),
            _item(label_title, 'in_progress'),
        ),
        _runs(done_label),
    ]
    calls = []

    def fake_api(path):
      calls.append(path)
      pages = impact_pages if 'tvos_impact.yaml' in path else label_pages
      return pages.pop(0)

    with mock.patch.object(check_skip, 'gh_api', side_effect=fake_api):
      self.assertEqual(
          check_skip.wait_for_label_run(_REPO, _SHA, _SUFFIX), done_label)
    self.assertEqual(
        [
            call_path.split('/workflows/')[1].split('/runs?')[0]
            for call_path in calls
        ],
        [
            'tvos_impact.yaml',
            'tvos_impact.yaml',
            'auto_label_kokoro.yaml',
            'auto_label_kokoro.yaml',
        ],
    )
    self.assertEqual(
        calls[0],
        f'repos/{_REPO}/actions/workflows/tvos_impact.yaml/runs'
        f'?event=pull_request&head_sha={_SHA}&per_page=100',
    )
    self.assertEqual(
        calls[2],
        f'repos/{_REPO}/actions/workflows/auto_label_kokoro.yaml/runs'
        '?event=workflow_run&per_page=100',
    )
    self.assertEqual(sleep_mock.call_args_list, [mock.call(10), mock.call(10)])

    sleep_mock.reset_mock()
    with mock.patch.object(check_skip, 'gh_api', return_value=None) as api_mock:
      self.assertEqual(check_skip.wait_for_label_run(_REPO, _SHA, _SUFFIX), {})
    self.assertEqual((api_mock.call_count, sleep_mock.call_count), (180, 179))

  def test_skip_reason(self):
    pr_path = f'repos/{_REPO}/pulls/{_PR}'
    status_path = f'repos/{_REPO}/commits/{_SHA}/status?per_page=100'
    for label_name in ('kokoro:run', 'kokoro:force-run'):
      pr_body = {'labels': [{'name': 'other'}, {'name': label_name}]}
      with mock.patch.object(
          check_skip, 'wait_for_label_run', return_value={}), mock.patch.object(
              check_skip, 'gh_api', return_value=pr_body) as api_mock:
        self.assertIsNone(
            check_skip.skip_reason(_REPO, _PR, _SHA, _SUFFIX, is_draft=False))
      api_mock.assert_called_once_with(pr_path)

    status_body = {'statuses': [{'context': 'other'}, {'context': 'kokoro'}]}
    with mock.patch.object(
        check_skip, 'wait_for_label_run', return_value={}), mock.patch.object(
            check_skip, 'gh_api', side_effect=[{
                'labels': None
            }, status_body]) as api_mock:
      self.assertIsNone(
          check_skip.skip_reason(_REPO, _PR, _SHA, _SUFFIX, is_draft=False))
    self.assertEqual(
        [mock_call.args[0] for mock_call in api_mock.call_args_list],
        [pr_path, status_path])

    with mock.patch.object(
        check_skip,
        'wait_for_label_run',
        return_value={'conclusion': 'success'}), mock.patch.object(
            check_skip, 'gh_api', side_effect=[{}, {}]):
      self.assertEqual(
          check_skip.skip_reason(_REPO, _PR, _SHA, _SUFFIX, is_draft=False),
          'Kokoro build not requested.',
      )

    for api_responses, expected_msg in (
        ([None], r'^Failed to fetch PR #42\.$'),
        ([{}, None], r'^Failed to fetch commit statuses for abc123\.$'),
    ):
      with mock.patch.object(
          check_skip,
          'wait_for_label_run',
          return_value={'conclusion': 'success'}), mock.patch.object(
              check_skip, 'gh_api', side_effect=api_responses):
        with self.assertRaisesRegex(RuntimeError, expected_msg):
          check_skip.skip_reason(_REPO, _PR, _SHA, _SUFFIX, is_draft=False)

    outdated = [
        {
            'labels': [],
            'head': {
                'sha': 'newer-sha'
            }
        },
        {
            'statuses': [{
                'context': 'other'
            }]
        },
    ]
    with mock.patch.object(
        check_skip,
        'wait_for_label_run',
        return_value={'conclusion': 'failure'}), mock.patch.object(
            check_skip, 'gh_api', side_effect=outdated) as api_mock:
      self.assertEqual(
          check_skip.skip_reason(_REPO, _PR, _SHA, _SUFFIX, is_draft=False),
          'Outdated commit.',
      )
    self.assertEqual(
        [mock_call.args[0] for mock_call in api_mock.call_args_list],
        [pr_path, status_path],
    )

    fail_cases = [
        ({
            'conclusion': 'cancelled'
        }, {
            'head': {
                'sha': _SHA
            }
        }, 'cancelled'),
        ({}, {
            'head': None
        }, 'timed out'),
        ({
            'conclusion': ''
        }, {}, 'timed out'),
    ]
    for label, pr_body, expected in fail_cases:
      with mock.patch.object(
          check_skip, 'wait_for_label_run',
          return_value=label), mock.patch.object(
              check_skip, 'gh_api', side_effect=[pr_body, {
                  'statuses': None
              }]):
        with self.assertRaisesRegex(
            RuntimeError,
            rf'^Auto Label Kokoro run: {expected}\. '
            r'Add the kokoro:run label to build\.$',
        ):
          check_skip.skip_reason(_REPO, _PR, _SHA, _SUFFIX, is_draft=False)

  def test_main_and_entrypoint(self):
    cases = [
        ('Kokoro build not requested.', 0, 'Kokoro build not requested.\n',
         'skipped=true\n'),
        (None, 0, '', ''),
        (RuntimeError('boom'), 1, '::error::boom\n', ''),
    ]
    for outcome, exp_code, exp_out, exp_file in cases:
      with mock.patch.object(
          check_skip, 'skip_reason', side_effect=[outcome]) as skip_mock:
        self.assertEqual(self._run_main(), (exp_code, exp_out, exp_file))
      skip_mock.assert_called_once_with(_REPO, _PR, _SHA, _SUFFIX, False)

    sleep_mock = self._mock_sleep()
    with mock.patch.object(subprocess, 'run') as run_mock:
      self.assertEqual(
          self._run_main(is_draft='true', entrypoint=True),
          (0, 'Draft PR.\n', 'skipped=true\n'),
      )
    run_mock.assert_not_called()
    sleep_mock.assert_not_called()


if __name__ == '__main__':
  unittest.main()
