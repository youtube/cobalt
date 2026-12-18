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
"""Determines whether a pull request's tvOS build should be skipped."""

import json
import os
import subprocess
import sys
import time
from typing import Any, Dict, List, Optional

POLL_ATTEMPTS = 180
POLL_INTERVAL_SECONDS = 10
REQUEST_TIMEOUT_SECONDS = 30
KOKORO_LABELS = ('kokoro:run', 'kokoro:force-run')


def gh_api(path: str) -> Optional[Dict[str, Any]]:
  """Calls `gh api <path>` and returns the parsed JSON object, or None."""
  try:
    proc = subprocess.run(
        ['gh', 'api', path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        encoding='utf-8',
        check=True,
        timeout=REQUEST_TIMEOUT_SECONDS,
    )
    data = json.loads(proc.stdout)
  except (subprocess.SubprocessError, ValueError) as err:
    detail = ((err.stderr or '').strip() if isinstance(
        err, subprocess.CalledProcessError) else str(err))
    print(f'::warning::gh api {path} failed: {detail or err}', file=sys.stderr)
    return None
  return data if isinstance(data, dict) else None


def list_runs(repo: str, workflow: str, query: str) -> List[Dict[str, Any]]:
  """Lists workflow runs matching query for a repository workflow."""
  data = gh_api(
      f'repos/{repo}/actions/workflows/{workflow}/runs?{query}&per_page=100')
  runs = (data or {}).get('workflow_runs')
  return runs if isinstance(runs, list) else []


def wait_for_label_run(repo: str, commit_sha: str,
                       run_name_suffix: str) -> Dict[str, Any]:
  """Polls until the Auto Label Kokoro run for this commit completes."""
  impact: Dict[str, Any] = {}
  label: Dict[str, Any] = {}
  for attempt in range(POLL_ATTEMPTS):
    if impact.get('status') != 'completed':
      runs = list_runs(
          repo,
          'tvos_impact.yaml',
          f'event=pull_request&head_sha={commit_sha}',
      )
      impact = next(
          (run for run in runs
           if (run.get('display_title') or '').endswith(run_name_suffix)),
          {},
      )
    if impact.get('status') == 'completed':
      label_title = f"Auto Label Kokoro (tvOS Impact run {impact.get('id')})"
      runs = list_runs(repo, 'auto_label_kokoro.yaml', 'event=workflow_run')
      label = next(
          (run for run in runs if run.get('display_title') == label_title),
          {},
      )
      if label.get('status') == 'completed':
        return label
    if attempt + 1 < POLL_ATTEMPTS:
      time.sleep(POLL_INTERVAL_SECONDS)
  return label


def skip_reason(
    repo: str,
    pr_number: str,
    commit_sha: str,
    run_name_suffix: str,
    is_draft: bool,
) -> Optional[str]:
  """Returns a skip message, None to wait for Kokoro, or raises on failure."""
  if is_draft:
    return 'Draft PR.'

  label = wait_for_label_run(repo, commit_sha, run_name_suffix)

  # Kokoro posts a pending status before removing the label, so checking
  # labels first lets us short-circuit the commit status lookup when labeled.
  pr = gh_api(f'repos/{repo}/pulls/{pr_number}')
  if pr is None:
    raise RuntimeError(f'Failed to fetch PR #{pr_number}.')
  if any(lbl.get('name') in KOKORO_LABELS for lbl in pr.get('labels') or []):
    return None

  status = gh_api(f'repos/{repo}/commits/{commit_sha}/status?per_page=100')
  if status is None:
    raise RuntimeError(f'Failed to fetch commit statuses for {commit_sha}.')
  if any(st.get('context') == 'kokoro' for st in status.get('statuses') or []):
    return None

  conclusion = label.get('conclusion') or 'timed out'
  if conclusion == 'success':
    return 'Kokoro build not requested.'

  head_sha = (pr.get('head') or {}).get('sha') or ''
  if head_sha and head_sha != commit_sha:
    return 'Outdated commit.'

  raise RuntimeError(
      f'Auto Label Kokoro run: {conclusion}. Add the kokoro:run label to build.'
  )


def main() -> int:
  """Runs the check_skip step using GitHub Actions environment variables."""
  try:
    reason = skip_reason(
        os.environ['REPO'],
        os.environ['PR_NUMBER'],
        os.environ['COMMIT_SHA'],
        os.environ['RUN_NAME_SUFFIX'],
        os.environ['IS_DRAFT'] == 'true',
    )
  except RuntimeError as err:
    print(f'::error::{err}')
    return 1
  if reason is not None:
    print(reason)
    with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as output:
      output.write('skipped=true\n')
  return 0


if __name__ == '__main__':
  sys.exit(main())
