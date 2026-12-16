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
"""Integration/E2E blackbox tests for autoroll.py.

Critical User Journeys (CUJs) Covered:
- CUJ 1: Clean Roll (Full Mode)
  Rolls eligible commits chronologically from source to target. On success,
  updates the autoroll cursor file (.github/AUTOROLL) to the latest rolled SHA.
- CUJ 2: Clean Roll (Label Mode)
  Filters commits strictly by the `cp-<target_branch>` label. On success,
  the AUTOROLL marker file SHA is NEVER updated and remains stickied to the
  last full mode SHA.
- CUJ 3: Target Branch History Deduplication
  Candidate PRs already merged into target branch history (via cherry-pick
  commit metadata or PR references) are detected and skipped.
- CUJ 4: Incremental Stacking on Open PR
  Candidate PRs already cherry-picked onto the active autoroll PR branch
  (target..HEAD) are preserved in the PR description, and new candidate commits
  are stacked incrementally.
- CUJ 5: Conflict on First Commit (Full Mode)
  When the first cherry-pick produces unresolvable conflicts, the unmerged files
  are staged, the commit is committed with 'CONFLICTED ' prefix, the autoroll
  cursor is updated with 'CONFLICTED:<sha>', and the script halts with a
  conflict markdown block.
- CUJ 6: Conflict on First Commit (Label Mode)
  Behaves identically to full mode for conflict detection, staging, and PR
  titling, EXCEPT the AUTOROLL marker file SHA is NOT updated to the candidate
  commit SHA; it remains stickied to the last full mode SHA as
  'CONFLICTED:<last_full_sha>'.
- CUJ 7: Conflict on Subsequent Commit
  If a conflict occurs on a commit after prior clean commits have already been
  applied on the autoroll branch, a hard reset reverts the conflicted commit,
  preserving the prior clean commits, and the script halts cleanly without
  marking the PR as conflicted.
- CUJ 8: Auto-Resolvable Conflicts
  Resolves expected conflicts such as submodule pointer updates and deleted
  files via `resolve_conflicts` without user intervention.
- CUJ 9: Halt on Unresolved Conflicted PR Branch
  If .github/AUTOROLL on HEAD contains 'CONFLICTED:<sha>', the autoroller aborts
  immediately (exit code 1) until resolved.
- CUJ 10: Halt on Resolved Conflicted PR Branch
  If an existing open PR branch contains a commit starting with 'CONFLICTED',
  the autoroller halts (exit code 1) until the PR is squashed and merged.
- CUJ 11: Respects Max Commits Limit
  Halts cherry-picking once the configured `--max-commits` limit is reached.
- CUJ 12: Missing `--prs-json` Validation in Label Mode
  Exits with error (exit code 1) if `--mode label` is invoked without providing
  pre-fetched PR labels via `--prs-json`.
- CUJ 13: Out-of-Order PR Migration in Label Mode
  Because the roll cursor remains stickied to the last full mode SHA, any older
  PRs labeled later are discovered and migrated even if newer PRs have already
  been merged. The AUTOROLL file SHA remains stickied to the last full mode SHA.
- CUJ 14: Conflict Isolation with Subsequent Clean Commit in Label Mode
  When an intermediate candidate PR conflicts, it is isolated onto a dedicated
  conflict branch while subsequent clean candidate PRs continue to roll onto
  the base roll branch.
- CUJ 15: Incremental PR Insertion into Existing Base PR in Label Mode
  Newly labeled PRs across runs are inserted into an existing open base PR
  without corrupting branch state or advancing the stickied AUTOROLL cursor.
- CUJ 16: Label Mode Conflict Resolution by Subsequent Base PR Pick
  When a previously conflicted candidate PR's missing prerequisite is
  subsequently labeled and cherry-picked into the base PR, autoroll re-evaluates
  the candidate, applies it cleanly to the base PR, and cleans up the obsolete
  local and remote conflict branches.
- CUJ 17: Skip Paths in Full Mode
  Commits touching only paths matching `--skip-paths` prefixes or globs are
  skipped and any stale conflict branch for them is cleaned up.
- CUJ 18: Orphaned Bot Conflict Branch Recreation
  When a base roll branch deletion or failed submission leaves an untouched bot
  conflict branch orphaned on origin, autoroll deletes it with
  `--force-with-lease`, prunes the local remote-tracking ref (even under a
  single-branch fetch refspec), and recreates it on the current roll branch.
- CUJ 19: Orphaned Human Conflict Branch Preservation
  When an orphaned conflict branch contains manual commits (either from a closed
  PR or a PR merged into an earlier roll branch), autoroll preserves it intact
  with a warning and records it in the conflicts summary.
- CUJ 20: Open, Manually-Closed, Unknown, and Unset-Email Conflict Branches
  Active open PRs, intentionally manually-closed PRs, unknown API states, and
  orphaned branches with an unset or whitespace-only bot committer email are
  all kept intact and recorded in the conflicts summary.
- CUJ 21: Concurrent Push Aborts Orphan Deletion
  When a human pushes to an orphaned conflict branch between fetch and cleanup,
  `--force-with-lease` rejects deletion cleanly without clobbering the remote
  commit or aborting the autoroll run.

Integration Test Guidelines:
- All integration tests MUST verify the branch state after the SUT finishes:
  1. Verify working tree and index cleanliness via `assert_working_tree_clean`.
  2. Verify applied commits on the branch match expected counts and titles via
     `get_branch_commit_titles`, or verify HEAD remains unchanged on aborts.
  3. Verify working tree files and conflict markers match expected state.
  4. Verify `.github/AUTOROLL` cursor file content matches expected state.
"""

import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

# Add current directory to path
sys.path.append(os.path.dirname(__file__))

import autoroll  # pylint: disable=wrong-import-position
import autoroll_lib as lib  # pylint: disable=wrong-import-position


class TestAutorollIntegration(unittest.TestCase):
  """End-to-end integration tests for autoroll CUJs using Git repositories."""

  def setUp(self):
    lib._PR_LABELS_CACHE.clear()  # pylint: disable=protected-access
    self.temp_dir_obj = (
        tempfile.TemporaryDirectory()  # pylint: disable=consider-using-with
    )
    self.repo_dir = self.temp_dir_obj.name
    self.old_cwd = os.getcwd()
    os.chdir(self.repo_dir)

    self.git_env = dict(
        os.environ,
        GIT_AUTHOR_NAME='Test Author',
        GIT_AUTHOR_EMAIL='author@example.com',
        GIT_COMMITTER_NAME='Test Committer',
        GIT_COMMITTER_EMAIL='committer@example.com',
    )

    self.git('init', '-b', 'main')
    self.git('config', 'user.name', 'Test Committer')
    self.git('config', 'user.email', 'committer@example.com')
    self.git('config', 'commit.gpgsign', 'false')

    os.makedirs('.github', exist_ok=True)
    with open('initial.txt', 'w', encoding='utf-8') as f:
      f.write('initial repo content\n')
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write('root\n')
    self.git('add', '.')
    self.git('commit', '-m', 'Initial root commit')

    # Commit A on main: base commit where target branch will start
    with open('base.txt', 'w', encoding='utf-8') as f:
      f.write('base\n')
    self.git('add', 'base.txt')
    self.git('commit', '-m', 'Base commit on main')
    self.start_sha = self.get_head_sha()

    # Remote origin pointing to self so fetch origin works
    self.git('remote', 'add', 'origin', self.repo_dir)
    self.prs_files = []

  def tearDown(self):
    for prs_path in self.prs_files:
      if os.path.exists(prs_path):
        os.remove(prs_path)
    os.chdir(self.old_cwd)
    self.temp_dir_obj.cleanup()
    lib._PR_LABELS_CACHE.clear()  # pylint: disable=protected-access

  def git(self, *args):
    """Runs a git command in the test repository."""
    cmd = ['git'] + list(args)
    return subprocess.run(
        cmd,
        cwd=self.repo_dir,
        check=True,
        capture_output=True,
        text=True,
        env=self.git_env)

  def get_head_sha(self):
    """Returns the current HEAD SHA."""
    return self.git('rev-parse', 'HEAD').stdout.strip()

  def commit_file(self, filepath, content, message):
    """Creates or overwrites a file, stages it, and commits."""
    dirname = os.path.dirname(filepath)
    if dirname:
      os.makedirs(dirname, exist_ok=True)
    with open(filepath, 'w', encoding='utf-8') as f:
      f.write(content)
    self.git('add', filepath)
    self.git('commit', '-m', message)
    return self.get_head_sha()

  def init_target_branch(self, branch_name):
    """Creates target branch from start_sha with AUTOROLL initialized."""
    self.git('checkout', '-b', branch_name, self.start_sha)
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{self.start_sha}\n')
    self.git('add', '.github/AUTOROLL')
    self.git('commit', '-m', f'Set autoroll cursor on {branch_name}')
    self.git('checkout', 'main')

  def create_prs_json(self, pr_label_map):
    """Writes candidate PRs JSON from a mapping of {pr_num: [labels]}."""
    prs_data = [{
        'number': int(pr_num),
        'labels': [{
            'name': label
        } for label in labels]
    } for pr_num, labels in pr_label_map.items()]
    with tempfile.NamedTemporaryFile(
        mode='w', encoding='utf-8', suffix='.json', delete=False) as temp_file:
      json.dump(prs_data, temp_file)
      prs_path = temp_file.name
    self.prs_files.append(prs_path)
    return prs_path

  def run_autoroll(self, args_list):
    """Runs autoroll.main() capturing stdout, stderr, and exit code."""
    test_args = ['autoroll.py'] + args_list
    captured_stdout = io.StringIO()
    exit_code = 0
    with tempfile.TemporaryFile(mode='w+') as temp_err:
      with patch('sys.argv', test_args):
        with patch('sys.stdout', captured_stdout):
          with patch('sys.stderr', temp_err):
            try:
              autoroll.main()
            except SystemExit as e:
              exit_code = e.code if isinstance(e.code, int) else 1
      temp_err.seek(0)
      stderr_val = temp_err.read()
    return exit_code, captured_stdout.getvalue(), stderr_val

  def assert_working_tree_clean(self):
    """Asserts that git status shows a clean working tree and index."""
    status = self.git('status', '--porcelain').stdout.strip()
    self.assertEqual(status, '')

  def get_branch_commit_titles(self, base_ref, head_ref='HEAD'):
    """Returns commit titles between base_ref and head_ref in chronological
    order.
    """
    output = self.git('log', '--reverse', f'{base_ref}..{head_ref}',
                      '--format=%s').stdout.strip()
    return output.splitlines() if output else []

  def test_cuj1_clean_roll_full_mode(self):
    """CUJ 1: Clean Roll (Full Mode) rolls all commits and updates cursor."""
    self.init_target_branch('staging')
    self.commit_file('a.txt', 'content a\n', 'Add feature A (#101)')
    sha2 = self.commit_file('b.txt', 'content b\n', 'Direct commit without PR')

    self.git('checkout', 'staging')
    self.git('checkout', '-b', 'autoroll-main-to-staging')

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        'staging',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'full',
    ])

    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), f'- #101\n- {sha2}')
    self.assertTrue(os.path.exists('a.txt'))
    self.assertTrue(os.path.exists('b.txt'))

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('staging')
    self.assertEqual(len(commit_titles), 2)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    self.assertEqual(commit_titles[1],
                     f'Cherry pick commit {sha2}: Direct commit without PR')
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, sha2)

  def test_cuj2_clean_roll_label_mode(self):
    """CUJ 2: Label mode rolls only labeled PRs without moving cursor."""
    self.init_target_branch('27.lts')

    self.commit_file('a.txt', 'content a\n', 'Feature 101 (#101)')
    self.commit_file('b.txt', 'content b\n', 'Feature 102 (#102)')
    self.commit_file('c.txt', 'content c\n', 'Feature 103 (#103)')

    prs_json = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['unrelated-label'],
        103: ['cp-27.lts'],
    })

    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'label',
        '--prs-json',
        prs_json,
    ])

    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #101\n- #103')
    self.assertTrue(os.path.exists('a.txt'))
    self.assertFalse(os.path.exists('b.txt'))
    self.assertTrue(os.path.exists('c.txt'))

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 2)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    self.assertTrue(commit_titles[1].startswith('Cherry pick PR #103:'))
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, self.start_sha)

  def test_cuj3_deduplication_against_merged_target_history(self):
    """CUJ 3: Deduplication recognizes CPs and squashed autoroll commits."""
    self.init_target_branch('27.lts')

    sha1 = self.commit_file('a.txt', 'content a\n', 'Feature 101 (#101)')
    sha2 = self.commit_file('b.txt', 'content b\n', 'Feature 102 (#102)')
    self.commit_file('c.txt', 'content c\n', 'Feature 103 (#103)')

    # On 27.lts: PR 101 merged via individual CP, 102 merged via CP
    self.git('checkout', '27.lts')
    with open('a.txt', 'w', encoding='utf-8') as f:
      f.write('content a\n')
    self.git('add', 'a.txt')
    msg_cp = (f'Cherry pick PR #101: Feature 101\n\n'
              f'Refer to original PR: #101\n\n'
              f'(cherry picked from commit {sha1})')
    self.git('commit', '-m', msg_cp)

    with open('b.txt', 'w', encoding='utf-8') as f:
      f.write('content b\n')
    self.git('add', 'b.txt')
    msg_cp2 = (f'Cherry pick PR #102: Feature 102\n\n'
               f'Refer to original PR: #102\n\n'
               f'(cherry picked from commit {sha2})')
    self.git('commit', '-m', msg_cp2)

    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    prs_json = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
        103: ['cp-27.lts'],
    })

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'label',
        '--prs-json',
        prs_json,
    ])

    self.assertEqual(exit_code, 0)
    # Both 101 and 102 must be skipped as already merged; only 103 rolled
    self.assertEqual(stdout.strip(), '- #103')
    self.assertTrue(os.path.exists('c.txt'))

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 1)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #103:'))
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, self.start_sha)

  def test_cuj4_incremental_stacking_on_open_pr(self):
    """CUJ 4: Incremental stacking preserves commits in target..HEAD."""
    self.init_target_branch('27.lts')

    sha1 = self.commit_file('a.txt', 'content a\n', 'Feature 101 (#101)')
    self.commit_file('b.txt', 'content b\n', 'Feature 102 (#102)')

    # Simulate existing open PR branch that already has 101
    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')
    with open('a.txt', 'w', encoding='utf-8') as f:
      f.write('content a\n')
    self.git('add', 'a.txt')
    msg_open_pr = (f'Cherry pick PR #101: Feature 101\n\n'
                   f'Refer to original PR: #101\n\n'
                   f'(cherry picked from commit {sha1})')
    self.git('commit', '-m', msg_open_pr)

    prs_json = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
    })

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'label',
        '--prs-json',
        prs_json,
    ])

    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #101\n- #102')
    self.assertTrue(os.path.exists('b.txt'))

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 2)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    self.assertTrue(commit_titles[1].startswith('Cherry pick PR #102:'))
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, self.start_sha)

  def assert_conflict_branch(self, base, branch, pr, sha):
    """Verifies conflict branch commit, conflict markers, and cursor."""
    self.assertTrue(
        self.get_branch_commit_titles(
            base, branch)[0].startswith(f'CONFLICTED Cherry pick PR #{pr}:'))
    self.assertIn('<<<<<<< HEAD',
                  self.git('show', f'{branch}:conflict.txt').stdout)
    self.assertEqual(
        self.git('show', f'{branch}:.github/AUTOROLL').stdout.strip(), sha)

  def assert_idempotent(self, branch, args):
    """Verifies that re-running autoroll does not modify the conflict branch."""
    tip = self.git('rev-parse', branch).stdout.strip()
    self.assertEqual(self.run_autoroll(args)[0], 0)
    self.assertEqual(self.git('rev-parse', branch).stdout.strip(), tip)

  def test_cuj5_conflict_on_first_commit_full_mode(self):
    """CUJ 5: Conflict on first commit in full mode isolates conflict branch."""
    self.commit_file('conflict.txt', 'line 1\nline 2\n',
                     'Add base conflict file')
    base_sha = self.get_head_sha()

    # Target branch modifies line 2
    self.git('checkout', '-b', 'staging', base_sha)
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{base_sha}\n')
    self.git('add', '.github/AUTOROLL')
    self.commit_file('conflict.txt', 'line 1\nstaging edit\n', 'Staging edit')

    # Main modifies line 2 differently
    self.git('checkout', 'main')
    self.commit_file('conflict.txt', 'line 1\nmain edit\n', 'Main edit (#101)')
    sha2 = self.commit_file('other.txt', 'other\n', 'Other commit (#102)')

    self.git('checkout', 'staging')
    self.git('checkout', '-b', 'autoroll-main-to-staging')

    args = [
        '--source-branch', 'main', '--target-branch', 'staging',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '10',
        '--existing-pr-sha', '', '--mode', 'full'
    ]

    exit_code, stdout, _ = self.run_autoroll(args)
    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #102')

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('staging')
    self.assertEqual(len(commit_titles), 1)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #102:'))
    self.assertTrue(os.path.exists('other.txt'))
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, sha2)

    cb = 'autoroll-main-to-staging-conflict-101'
    self.assert_conflict_branch('staging', cb, '101', base_sha)
    self.assert_idempotent(cb, args)

  def test_cuj6_conflict_on_first_commit_label_mode(self):
    """CUJ 6: Conflict on first commit in label mode isolates conflict."""
    self.commit_file('conflict.txt', 'line 1\nline 2\n',
                     'Add base conflict file')
    base_sha = self.get_head_sha()

    # Target branch modifies line 2
    self.git('checkout', '-b', '27.lts', base_sha)
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{base_sha}\n')
    self.git('add', '.github/AUTOROLL')
    self.commit_file('conflict.txt', 'line 1\n27.lts edit\n', '27.lts edit')

    # Main modifies line 2 differently
    self.git('checkout', 'main')
    self.commit_file('conflict.txt', 'line 1\nmain edit\n', 'Main edit (#101)')
    self.commit_file('other.txt', 'other\n', 'Other commit (#102)')

    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    prs_json = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
    })

    args = [
        '--source-branch', 'main', '--target-branch', '27.lts',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '10',
        '--existing-pr-sha', '', '--mode', 'label', '--prs-json', prs_json
    ]

    exit_code, stdout, _ = self.run_autoroll(args)
    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #102')

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 1)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #102:'))
    self.assertTrue(os.path.exists('other.txt'))

    # In label mode, AUTOROLL cursor on HEAD remains stickied to base_sha
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, base_sha)

    cb = 'autoroll-main-to-27.lts-conflict-101'
    self.assert_conflict_branch('27.lts', cb, '101', base_sha)
    self.assert_idempotent(cb, args)

  def test_cuj7_conflict_on_subsequent_commit(self):
    """CUJ 7: Conflict on subsequent commit isolates conflict branch."""
    self.commit_file('conflict.txt', 'line 1\nline 2\n',
                     'Add base conflict file')
    base_sha = self.get_head_sha()

    self.git('checkout', '-b', '27.lts', base_sha)
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{base_sha}\n')
    self.git('add', '.github/AUTOROLL')
    self.commit_file('conflict.txt', 'line 1\n27.lts edit\n', '27.lts edit')

    self.git('checkout', 'main')
    self.commit_file('clean.txt', 'clean content\n', 'Clean feature (#101)')
    self.commit_file('conflict.txt', 'line 1\nmain edit\n', 'Conflict (#102)')

    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    prs_json = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
    })

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'label',
        '--prs-json',
        prs_json,
    ])

    self.assertEqual(exit_code, 0)
    # Output contains only the successful commit 101
    self.assertEqual(stdout.strip(), '- #101')
    self.assertTrue(os.path.exists('clean.txt'))

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 1)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    with open('conflict.txt', 'r', encoding='utf-8') as f:
      self.assertEqual(f.read(), 'line 1\n27.lts edit\n')
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, base_sha)

    cb = 'autoroll-main-to-27.lts-conflict-102'
    self.assert_conflict_branch('autoroll-main-to-27.lts', cb, '102', base_sha)

  def test_cuj8_auto_resolvable_deleted_by_them_conflict(self):
    """CUJ 8: Auto-resolves deleted file conflict without failure."""
    self.commit_file('to_delete.txt', 'content\n', 'Add file to delete')
    base_sha = self.get_head_sha()

    self.git('checkout', '-b', '27.lts', base_sha)
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{base_sha}\n')
    self.git('add', '.github/AUTOROLL')
    self.git('rm', 'to_delete.txt')
    self.git('commit', '-m', 'Delete file on 27.lts')

    self.git('checkout', 'main')
    with open('to_delete.txt', 'w', encoding='utf-8') as f:
      f.write('modified content\n')
    self.git('add', 'to_delete.txt')
    with open('added_file.txt', 'w', encoding='utf-8') as f:
      f.write('added feature\n')
    self.git('add', 'added_file.txt')
    self.git('commit', '-m', 'Modify to_delete and add file (#101)')

    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    prs_json = self.create_prs_json({101: ['cp-27.lts']})

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'label',
        '--prs-json',
        prs_json,
    ])

    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #101')
    self.assertTrue(os.path.exists('added_file.txt'))
    self.assertFalse(os.path.exists('to_delete.txt'))

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 1)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    self.assertFalse(commit_titles[0].startswith('CONFLICTED'))
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, base_sha)

  def test_cuj9_halts_on_unresolved_conflicted_pr_branch(self):
    """CUJ 9: Exits with code 1 if HEAD has an unresolved CONFLICTED commit."""
    self.init_target_branch('27.lts')
    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write('CONFLICTED:some_sha_1234\n')
    self.git('add', '.github/AUTOROLL')
    self.git('commit', '-m', 'Conflicted commit')

    prs_json = self.create_prs_json({101: ['cp-27.lts']})

    head_before = self.get_head_sha()

    exit_code, _, stderr = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'label',
        '--prs-json',
        prs_json,
    ])

    self.assertEqual(exit_code, 1)
    self.assertIn('Autoroll branch has an unresolved CONFLICTED commit.',
                  stderr)

    # Verify branch state after SUT finishes (aborted with zero state changes)
    self.assertEqual(self.get_head_sha(), head_before)
    self.assert_working_tree_clean()

  def test_cuj10_halts_on_resolved_conflicted_pr_branch(self):
    """CUJ 10: Halts if existing PR was resolved until squashed & merged."""
    self.init_target_branch('27.lts')
    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    # Commit 1: CONFLICTED
    with open('file.txt', 'w', encoding='utf-8') as f:
      f.write('conflicted\n')
    self.git('add', 'file.txt')
    self.git('commit', '-m', 'CONFLICTED Cherry pick PR #101: Feature 101')
    conflicted_pr_sha = self.get_head_sha()

    # Commit 2: RESOLVED
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{conflicted_pr_sha}\n')
    with open('file.txt', 'w', encoding='utf-8') as f:
      f.write('resolved\n')
    self.git('add', '.')
    self.git('commit', '-m', 'RESOLVED Cherry pick PR #101: Feature 101')

    prs_json = self.create_prs_json({101: ['cp-27.lts']})

    head_before = self.get_head_sha()

    exit_code, _, stderr = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        conflicted_pr_sha,
        '--mode',
        'label',
        '--prs-json',
        prs_json,
    ])

    self.assertEqual(exit_code, 1)
    self.assertIn(
        'Autoroll branch has a resolved CONFLICTED commit. '
        'Squash and merge before autoroll will continue.', stderr)

    # Verify branch state after SUT finishes (halted with zero state changes)
    self.assertEqual(self.get_head_sha(), head_before)
    self.assert_working_tree_clean()

  def test_cuj11_respects_max_commits(self):
    """CUJ 11: Autoroller stops rolling once max commits limit is reached."""
    self.init_target_branch('staging')

    shas = []
    for i in range(1, 6):
      shas.append(
          self.commit_file(f'f{i}.txt', f'content {i}\n',
                           f'Feature {i} (#{100+i})'))

    self.git('checkout', 'staging')
    self.git('checkout', '-b', 'autoroll-main-to-staging')

    exit_code, stdout, stderr = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        'staging',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '2',
        '--existing-pr-sha',
        '',
        '--mode',
        'full',
    ])

    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #101\n- #102')
    self.assertIn('Reached commit limit (2).', stderr)

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('staging')
    self.assertEqual(len(commit_titles), 2)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    self.assertTrue(commit_titles[1].startswith('Cherry pick PR #102:'))
    self.assertTrue(os.path.exists('f1.txt'))
    self.assertTrue(os.path.exists('f2.txt'))
    self.assertFalse(os.path.exists('f3.txt'))
    self.assertFalse(os.path.exists('f4.txt'))
    self.assertFalse(os.path.exists('f5.txt'))
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, shas[1])

  def test_cuj12_label_mode_requires_prs_json(self):
    """CUJ 12: Exits with code 1 if label mode is invoked without --prs-json."""
    self.init_target_branch('27.lts')
    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    head_before = self.get_head_sha()

    exit_code, _, stderr = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'label',
    ])

    self.assertEqual(exit_code, 1)
    self.assertIn('Error: --prs-json is required in label mode.', stderr)

    # Verify branch state after SUT finishes (exited with zero state changes)
    self.assertEqual(self.get_head_sha(), head_before)
    self.assert_working_tree_clean()

  def test_cuj13_out_of_order_prs_in_label_mode(self):
    """CUJ 13: Picks unrolled older PR when newer PR is already merged."""
    self.init_target_branch('27.lts')

    self.commit_file('a.txt', 'content a\n', 'Older PR (#101)')
    sha2 = self.commit_file('b.txt', 'content b\n', 'Newer PR (#102)')

    # On 27.lts: PR 102 was already merged earlier out of order
    self.git('checkout', '27.lts')
    with open('b.txt', 'w', encoding='utf-8') as f:
      f.write('content b\n')
    self.git('add', 'b.txt')
    msg_newer = (f'Cherry pick PR #102: Newer PR\n\n'
                 f'Refer to original PR: #102\n\n'
                 f'(cherry picked from commit {sha2})')
    self.git('commit', '-m', msg_newer)

    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    prs_json = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
    })

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        '27.lts',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'label',
        '--prs-json',
        prs_json,
    ])

    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #101')
    self.assertTrue(os.path.exists('a.txt'))

    # Verify branch state after SUT finishes
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 1)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, self.start_sha)

  def test_cuj14_label_mode_conflict_with_subsequent_clean_commit(self):
    """CUJ 14: Conflicted commit is isolated while subsequent commit rolls."""
    self.commit_file('conflict.txt', 'line 1\nline 2\n',
                     'Add base conflict file')
    base_sha = self.get_head_sha()

    self.git('checkout', '-b', '27.lts', base_sha)
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{base_sha}\n')
    self.git('add', '.github/AUTOROLL')
    self.commit_file('conflict.txt', 'line 1\n27.lts edit\n', '27.lts edit')

    self.git('checkout', 'main')
    self.commit_file('clean1.txt', 'clean 1\n', 'Clean feature 1 (#101)')
    self.commit_file('conflict.txt', 'line 1\nmain edit\n', 'Conflict (#102)')
    self.commit_file('clean2.txt', 'clean 2\n', 'Clean feature 2 (#103)')

    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    prs_json = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
        103: ['cp-27.lts'],
    })

    args = [
        '--source-branch', 'main', '--target-branch', '27.lts',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '10',
        '--existing-pr-sha', '', '--mode', 'label', '--prs-json', prs_json
    ]

    exit_code, stdout, _ = self.run_autoroll(args)
    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #101\n- #103')
    self.assertTrue(os.path.exists('clean1.txt'))
    self.assertTrue(os.path.exists('clean2.txt'))

    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 2)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    self.assertTrue(commit_titles[1].startswith('Cherry pick PR #103:'))

    cb = 'autoroll-main-to-27.lts-conflict-102'
    self.assert_conflict_branch('autoroll-main-to-27.lts', cb, '102', base_sha)
    self.assert_idempotent(cb, args)

  def test_cuj15_label_mode_new_pr_inserted_into_existing_base_pr(self):
    """CUJ 15: Newly labeled PR inserts into existing base PR across runs."""
    self.init_target_branch('27.lts')
    self.commit_file('a.txt', 'content a\n', 'Older PR (#101)')
    self.commit_file('b.txt', 'content b\n', 'Newer PR (#102)')

    # Run 1: Only PR 102 is labeled cp-27.lts
    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    prs_json1 = self.create_prs_json({102: ['cp-27.lts']})
    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch', 'main', '--target-branch', '27.lts',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '10',
        '--existing-pr-sha', '', '--mode', 'label', '--prs-json', prs_json1
    ])
    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #102')

    # Run 2: PR 101 also labeled cp-27.lts, inserting into base PR
    prs_json2 = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
    })
    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch', 'main', '--target-branch', '27.lts',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '10',
        '--existing-pr-sha', '', '--mode', 'label', '--prs-json', prs_json2
    ])
    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #101\n- #102')
    self.assertTrue(os.path.exists('a.txt'))
    self.assertTrue(os.path.exists('b.txt'))

    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 2)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #102:'))
    self.assertTrue(commit_titles[1].startswith('Cherry pick PR #101:'))

  def test_cuj16_label_mode_conflict_resolution_by_subsequent_base_pr_pick(
      self):
    """CUJ 16: Conflict resolved when prerequisite PR is subsequently picked."""
    self.commit_file('context.txt', 'line 1\n', 'Add base context file')
    base_sha = self.get_head_sha()

    self.git('checkout', '-b', '27.lts', base_sha)
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{base_sha}\n')
    self.git('add', '.github/AUTOROLL')
    self.git('commit', '-m', 'Init autoroll on 27.lts')

    self.git('checkout', 'main')
    # PR 101 adds dependency line
    self.commit_file('context.txt', 'line 1\ndependency line\n',
                     'Prerequisite feature (#101)')
    # PR 102 adds feature line right after dependency line
    self.commit_file('context.txt', 'line 1\ndependency line\nfeature line\n',
                     'Dependent feature (#102)')

    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')

    # Run 1: Only PR 102 is labeled cp-27.lts
    prs_json1 = self.create_prs_json({102: ['cp-27.lts']})
    args1 = [
        '--source-branch', 'main', '--target-branch', '27.lts',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '10',
        '--existing-pr-sha', '', '--mode', 'label', '--prs-json', prs_json1
    ]

    exit_code, stdout, _ = self.run_autoroll(args1)
    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '')
    self.assert_working_tree_clean()

    # Verify conflict branch was created and isolated
    cb = 'autoroll-main-to-27.lts-conflict-102'
    local_branches = self.git('branch', '--list', cb).stdout
    self.assertIn(cb, local_branches)
    self.assertIn('<<<<<<< HEAD', self.git('show', f'{cb}:context.txt').stdout)

    # Push conflict branch to origin to simulate remote PR creation
    self.git('push', 'origin', cb)
    remote_branches_before = self.git('branch', '-r', '--list',
                                      f'origin/{cb}').stdout
    self.assertIn(f'origin/{cb}', remote_branches_before)

    # Verify idempotency while conflict is still unresolved
    self.assert_idempotent(cb, args1)

    # Run 2: Prerequisite PR 101 is now approved and labeled cp-27.lts!
    prs_json2 = self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
    })
    args2 = [
        '--source-branch', 'main', '--target-branch', '27.lts',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '10',
        '--existing-pr-sha', '', '--mode', 'label', '--prs-json', prs_json2
    ]

    exit_code2, stdout2, _ = self.run_autoroll(args2)
    self.assertEqual(exit_code2, 0)
    self.assertEqual(stdout2.strip(), '- #101\n- #102')
    self.assert_working_tree_clean()

    # Verify both commits now exist on the base roll branch
    commit_titles = self.get_branch_commit_titles('27.lts')
    self.assertEqual(len(commit_titles), 2)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #101:'))
    self.assertTrue(commit_titles[1].startswith('Cherry pick PR #102:'))

    # Verify file content on HEAD is fully integrated
    with open('context.txt', 'r', encoding='utf-8') as f:
      content = f.read()
    self.assertEqual(content, 'line 1\ndependency line\nfeature line\n')

    # Verify local and remote conflict branches were cleaned up
    local_branches_after = self.git('branch', '--list', cb).stdout
    self.assertNotIn(cb, local_branches_after)
    remote_branches_after = self.git('branch', '-r', '--list',
                                     f'origin/{cb}').stdout
    self.assertNotIn(f'origin/{cb}', remote_branches_after)

    # Verify autoroll cursor in label mode remains stickied to base_sha
    autoroll_content = self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip()
    self.assertEqual(autoroll_content, base_sha)

    # Run 3: Verify post-resolution idempotency
    exit_code3, stdout3, _ = self.run_autoroll(args2)
    self.assertEqual(exit_code3, 0)
    self.assertEqual(stdout3.strip(), '- #101\n- #102')
    self.assert_working_tree_clean()
    self.assertEqual(len(self.get_branch_commit_titles('27.lts')), 2)

  def test_conflict_outside_sparse_cone_missing_from_worktree(self):
    """Conflicted files missing from a sparse worktree are still committed."""
    conflict_path = os.path.join('dir', 'conflict.txt')
    self.commit_file(conflict_path, 'line 1\nline 2\n',
                     'Add base conflict file')
    base_sha = self.get_head_sha()

    self.git('checkout', '-b', 'staging', base_sha)
    self.commit_file(conflict_path, 'line 1\nstaging edit\n', 'Staging edit')

    self.git('checkout', 'main')
    conflict_sha = self.commit_file(conflict_path, 'line 1\nmain edit\n',
                                    'Main edit (#101)')

    self.git('checkout', 'staging')
    self.git('sparse-checkout', 'set', '.github')
    self.git('checkout', '-b', 'autoroll-main-to-staging-conflict-101')

    # Simulate the CI failure mode: the conflicted file is not present in the
    # sparse working tree when it is staged.
    original_resolve = lib.resolve_conflicts

    def resolve_and_remove(unmerged_files):
      if os.path.exists(conflict_path):
        os.remove(conflict_path)
      return original_resolve(unmerged_files)

    metadata = lib.get_cherry_pick_metadata(conflict_sha, 'Main edit (#101)',
                                            '101')
    with patch.object(lib, 'resolve_conflicts', side_effect=resolve_and_remove):
      result, unmerged = lib.apply_and_commit('cherry-pick', conflict_sha,
                                              metadata, True)

    self.assertEqual(result, lib.CommitStatus.CONFLICTED)
    self.assertEqual(unmerged, [conflict_path])
    commit_titles = self.get_branch_commit_titles(
        'staging', 'autoroll-main-to-staging-conflict-101')
    self.assertEqual(len(commit_titles), 1)
    self.assertTrue(commit_titles[0].startswith('CONFLICTED'))
    committed = self.git('show', f'HEAD:{conflict_path}').stdout
    self.assertIn('<<<<<<<', committed)
    self.assertIn('staging edit', committed)
    self.assertIn('main edit', committed)

  def test_squashed_autoroll_commit_deduplication(self):
    """Squashed autoroll commits deduplicate PRs and clean stale conflicts."""
    self.init_target_branch('staging')

    self.commit_file('a.txt', 'content a\n', 'Feature 101 (#101)')
    sha2 = self.commit_file('b.txt', 'content b\n', 'Direct commit')
    self.commit_file('c.txt', 'content c\n', 'Feature 103 (#103)')

    self.git('checkout', 'staging')
    with open('a.txt', 'w', encoding='utf-8') as f:
      f.write('content a\n')
    with open('b.txt', 'w', encoding='utf-8') as f:
      f.write('content b\n')
    self.git('add', 'a.txt', 'b.txt')
    squashed_msg = ('Autoroll from main to staging (#999)\r\n\r\n'
                    'Automated cherry-pick roll to staging.\r\n\r\n'
                    'Original pull requests:\r\n'
                    '- #101\r\n'
                    f'- {sha2}\r\n')
    self.git('commit', '-m', squashed_msg)

    # Simulate a stale conflict branch left over for #101
    cb = 'autoroll-main-to-staging-conflict-101'
    self.git('checkout', '-b', cb)
    self.git('commit', '--allow-empty', '-m', 'CONFLICTED Cherry pick PR #101')
    self.git('push', 'origin', cb)

    self.git('checkout', 'staging')
    self.git('checkout', '-b', 'autoroll-main-to-staging')

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch', 'main', '--target-branch', 'staging',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '10',
        '--existing-pr-sha', '', '--mode', 'full'
    ])

    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #103')
    self.assert_working_tree_clean()
    commit_titles = self.get_branch_commit_titles('staging')
    self.assertEqual(len(commit_titles), 1)
    self.assertTrue(commit_titles[0].startswith('Cherry pick PR #103:'))
    self.assertNotIn(cb, self.git('branch', '--list', cb).stdout)
    self.assertNotIn(f'origin/{cb}',
                     self.git('branch', '-r', '--list', f'origin/{cb}').stdout)

  def test_existing_conflict_retried_past_max_commits(self):
    """Existing conflicts retry past max_commits without moving cursor."""
    self.commit_file('context.txt', 'line 1\n', 'Add base context file')
    base_sha = self.get_head_sha()

    self.git('checkout', '-b', 'staging', base_sha)
    self.commit_file('.github/AUTOROLL', f'{base_sha}\n',
                     'Init autoroll on staging')

    self.git('checkout', 'main')
    sha101 = self.commit_file('a.txt', 'a\n', 'Feature 101 (#101)')
    self.commit_file('c.txt', 'c\n', 'Feature 103 (#103)')
    sha104 = self.commit_file('context.txt', 'line 1\ndep\n',
                              'Prerequisite (#104)')
    self.commit_file('context.txt', 'line 1\ndep\nfeat\n', 'Dependent (#105)')

    # Prepare roll branch with #101 (cursor at sha101) and #104 landed.
    self.git('checkout', 'staging')
    self.git('checkout', '-b', 'autoroll-main-to-staging')
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{sha101}\n')
    self.git('add', '.github/AUTOROLL')
    self.commit_file('a.txt', 'a\n', 'Cherry pick PR #101: Feature 101')

    # Simulate an existing remote conflict branch for #105 created before #104.
    cb = 'autoroll-main-to-staging-conflict-105'
    self.git('checkout', '-b', cb)
    self.git('commit', '--allow-empty', '-m', 'CONFLICTED Cherry pick PR #105')
    self.git('push', 'origin', cb)

    # Now prerequisite #104 lands on the roll branch.
    self.git('checkout', 'autoroll-main-to-staging')
    self.commit_file(
        'context.txt', 'line 1\ndep\n', f'Cherry pick PR #104: Prerequisite\n\n'
        f'Refer to original PR: #104\n\n'
        f'(cherry picked from commit {sha104})')

    exit_code, stdout, stderr = self.run_autoroll([
        '--source-branch', 'main', '--target-branch', 'staging',
        '--autoroll-file', '.github/AUTOROLL', '--max-commits', '1',
        '--existing-pr-sha', '', '--mode', 'full'
    ])

    self.assertEqual(exit_code, 0)
    self.assertIn('Reached commit limit (1).', stderr)
    self.assertEqual(stdout.strip(), '- #101\n- #104\n- #105')
    self.assert_working_tree_clean()
    # #103 was skipped due to max_commits; #105 was retried and unconflicted.
    self.assertFalse(os.path.exists('c.txt'))
    with open('context.txt', 'r', encoding='utf-8') as f:
      self.assertEqual(f.read(), 'line 1\ndep\nfeat\n')
    # Cursor must remain at sha101 so skipped #103 is not lost.
    self.assertEqual(
        self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip(), sha101)
    # Conflict branch for #105 must be cleaned up.
    self.assertNotIn(cb, self.git('branch', '--list', cb).stdout)
    self.assertNotIn(f'origin/{cb}',
                     self.git('branch', '-r', '--list', f'origin/{cb}').stdout)

  def test_cuj17_skip_paths_full_mode(self):
    """Commits touching only --skip-paths (prefix or glob) are skipped."""
    base_sha = self.get_head_sha()
    self.git('checkout', '-b', 'staging', base_sha)
    self.commit_file('.github/AUTOROLL', f'{base_sha}\n',
                     'Init autoroll on staging')

    self.git('checkout', 'main')
    self.commit_file('a.txt', 'a\n', 'Feature 101 (#101)')
    self.commit_file('agents/README.md', 'sync\n',
                     '[infra] Sync agents, title edited (#102)')
    self.commit_file('third_party/blink/renderer/core/AGENTS.md', 'blink\n',
                     'Sync component AGENTS.md (#103)')
    self.commit_file('agents/x.md', 'x\n', 'Temp')
    self.git('reset', '--soft', 'HEAD~1')
    sha104 = self.commit_file('b.txt', 'b\n', 'Mixed commit (#104)')

    # Pre-create stale conflict branch for #102 to verify cleanup.
    self.git('checkout', 'staging')
    cb = 'autoroll-main-to-staging-conflict-102'
    self.git('checkout', '-b', cb)
    self.git('commit', '--allow-empty', '-m', 'CONFLICTED #102')
    self.git('push', 'origin', cb)

    self.git('checkout', 'staging')
    self.git('checkout', '-b', 'autoroll-main-to-staging')

    exit_code, stdout, _ = self.run_autoroll([
        '--source-branch',
        'main',
        '--target-branch',
        'staging',
        '--autoroll-file',
        '.github/AUTOROLL',
        '--max-commits',
        '10',
        '--existing-pr-sha',
        '',
        '--mode',
        'full',
        '--skip-paths',
        'agents',
        '**/AGENTS.md',
    ])

    self.assertEqual(exit_code, 0)
    self.assertEqual(stdout.strip(), '- #101\n- #104')
    self.assert_working_tree_clean()
    self.assertFalse(os.path.exists('agents/README.md'))
    self.assertFalse(
        os.path.exists('third_party/blink/renderer/core/AGENTS.md'))
    self.assertTrue(os.path.exists('agents/x.md'))
    self.assertTrue(os.path.exists('b.txt'))
    self.assertEqual(
        self.git('show', 'HEAD:.github/AUTOROLL').stdout.strip(), sha104)
    self.assertNotIn(cb, self.git('branch', '--list', cb).stdout)
    self.assertNotIn(f'origin/{cb}',
                     self.git('branch', '-r', '--list', f'origin/{cb}').stdout)

  def _create_temp_path(self, suffix='.md'):
    """Returns a temp file path outside repo_dir cleaned up in tearDown."""
    with tempfile.NamedTemporaryFile(
        mode='w', encoding='utf-8', suffix=suffix, delete=False) as temp_file:
      path = temp_file.name
    self.prs_files.append(path)
    return path

  def _setup_conflict_repo(self):
    """Creates a 27.lts branch conflicting with main PR #101."""
    self.commit_file('conflict.txt', 'line 1\nline 2\n', 'Add base file')
    base_sha = self.get_head_sha()

    self.git('checkout', '-b', '27.lts', base_sha)
    with open('.github/AUTOROLL', 'w', encoding='utf-8') as f:
      f.write(f'{base_sha}\n')
    self.git('add', '.github/AUTOROLL')
    self.commit_file('conflict.txt', 'line 1\n27.lts edit\n', '27.lts edit')

    self.git('checkout', 'main')
    self.commit_file('conflict.txt', 'line 1\nmain edit\n', 'Main edit (#101)')
    self.commit_file('clean.txt', 'clean\n', 'Clean follow-up (#102)')

    self.git('checkout', '27.lts')
    self.git('checkout', '-b', 'autoroll-main-to-27.lts')
    return self.create_prs_json({
        101: ['cp-27.lts'],
        102: ['cp-27.lts'],
    })

  # User journey: An earlier roll branch was deleted, auto-closing the stacked
  # conflict PR for #101 via base_ref_deleted while leaving the untouched bot
  # conflict branch on origin. The next autoroll run detects the orphaned bot
  # branch, safely deletes the stale remote ref with --force-with-lease,
  # recreates it locally on the current roll branch, and records it in the
  # conflicts summary file.
  def test_cuj18_orphaned_bot_conflict_branch_recreated(self):
    """CUJ 18: Untouched orphaned bot conflict branch is safely recreated."""
    with tempfile.TemporaryDirectory() as bare_dir:
      subprocess.run(['git', 'init', '--bare', bare_dir],
                     check=True,
                     capture_output=True)
      self.git('remote', 'set-url', 'origin', bare_dir)
      # Mirror actions/checkout's single-branch fetch refspec so git push
      # --delete does not automatically prune refs/remotes/origin/<cb>.
      self.git('config', 'remote.origin.fetch',
               '+refs/heads/27.lts:refs/remotes/origin/27.lts')

      prs_json = self._setup_conflict_repo()
      cb = 'autoroll-main-to-27.lts-conflict-101'

      # Create a stale remote bot conflict branch (preserving original author
      # while committer is the bot), then remove the local branch to match a
      # fresh CI checkout with origin/<cb> fetched.
      self.git('checkout', '-b', cb)
      self.git('commit', '--allow-empty', '--author',
               'PR Author <pr_author@example.com>', '-m',
               'CONFLICTED Cherry pick PR #101: Main edit')
      stale_sha = self.get_head_sha()
      self.git('push', 'origin', cb)
      self.git('fetch', 'origin', f'refs/heads/{cb}:refs/remotes/origin/{cb}')
      self.git('checkout', 'autoroll-main-to-27.lts')
      self.git('branch', '-D', cb)

      summary_path = self._create_temp_path()
      with patch.object(
          lib,
          'get_conflict_branch_pr_state',
          return_value=('orphaned_base_deleted', 900)) as mock_state:
        exit_code, stdout, stderr = self.run_autoroll([
            '--source-branch',
            'main',
            '--target-branch',
            '27.lts',
            '--autoroll-file',
            '.github/AUTOROLL',
            '--max-commits',
            '10',
            '--existing-pr-sha',
            '',
            '--mode',
            'label',
            '--prs-json',
            prs_json,
            '--repo',
            'youtube/cobalt',
            '--bot-committer-email',
            'committer@example.com',
            '--conflicts-summary-file',
            summary_path,
        ])

      mock_state.assert_called_once_with(
          'youtube/cobalt',
          cb,
          expected_head_sha=stale_sha,
          target_branch='27.lts')
      self.assertEqual(exit_code, 0)
      self.assertEqual(stdout.strip(), '- #102')
      self.assertIn('Orphaned bot conflict branch', stderr)
      self.assert_working_tree_clean()
      # Stale remote branch and local remote-tracking ref were both deleted.
      remote_heads = self.git('ls-remote', '--heads', 'origin', cb).stdout
      self.assertEqual(remote_heads.strip(), '')
      self.assertEqual(
          self.git('branch', '-r', '--list', f'origin/{cb}').stdout.strip(), '')
      # Local conflict branch was recreated at a new SHA on top of roll branch.
      self.assertIn(cb, self.git('branch', '--list', cb).stdout)
      new_sha = self.git('rev-parse', cb).stdout.strip()
      self.assertNotEqual(new_sha, stale_sha)
      self.assertEqual(
          self.git('rev-parse', f'{cb}^').stdout.strip(),
          self.git('rev-parse', '27.lts').stdout.strip())
      cb_titles = self.get_branch_commit_titles('27.lts', cb)
      self.assertEqual(cb_titles, ['CONFLICTED Cherry pick PR #101: Main edit'])
      with open(summary_path, 'r', encoding='utf-8') as f:
        summary = f.read()
      self.assertEqual(summary, f'- #101 (recreated conflict branch `{cb}`)\n')

  # User journey: A human engineer pushed conflict-resolution commits to a
  # conflict branch before its stacked PR was auto-closed by base deletion.
  # The next autoroll run must preserve that branch untouched, emit a warning,
  # and surface it in the roll PR conflicts summary rather than deleting work.
  def test_cuj19_orphaned_human_conflict_branch_preserved(self):
    """CUJ 19: Orphaned conflict branch with human commits is preserved."""
    prs_json = self._setup_conflict_repo()
    cb = 'autoroll-main-to-27.lts-conflict-101'

    self.git('checkout', '-b', cb)
    self.git('commit', '--allow-empty', '-m',
             'CONFLICTED Cherry pick PR #101: Main edit')
    human_env = dict(
        self.git_env,
        GIT_COMMITTER_NAME='Human Dev',
        GIT_COMMITTER_EMAIL='human@example.com',
    )
    subprocess.run(
        ['git', 'commit', '--allow-empty', '-m', 'Resolve conflict manually'],
        cwd=self.repo_dir,
        check=True,
        capture_output=True,
        text=True,
        env=human_env)
    human_sha = self.get_head_sha()
    self.git('push', 'origin', cb)
    self.git('fetch', 'origin', f'refs/heads/{cb}:refs/remotes/origin/{cb}')
    self.git('checkout', 'autoroll-main-to-27.lts')
    self.git('branch', '-D', cb)

    summary_path = self._create_temp_path()
    for state, expected_ref, expected_action in [
        (('orphaned_base_deleted', 901), '(last PR #901 closed)',
         'rebase or reopen manually'),
        (('orphaned_merged_earlier',
          904), '(PR #904 merged into an earlier roll)',
         'rebase or open a new PR manually'),
    ]:
      with patch.object(
          lib, 'get_conflict_branch_pr_state', return_value=state):
        exit_code, stdout, stderr = self.run_autoroll([
            '--source-branch',
            'main',
            '--target-branch',
            '27.lts',
            '--autoroll-file',
            '.github/AUTOROLL',
            '--max-commits',
            '10',
            '--existing-pr-sha',
            '',
            '--mode',
            'label',
            '--prs-json',
            prs_json,
            '--repo',
            'youtube/cobalt',
            '--bot-committer-email',
            'committer@example.com',
            '--conflicts-summary-file',
            summary_path,
        ])

      self.assertEqual(exit_code, 0)
      self.assertEqual(stdout.strip(), '- #102')
      self.assertIn('::warning::Orphaned conflict branch', stderr)
      self.assertIn(f'has manual commits {expected_ref}', stderr)
      self.assertIn(expected_action, stderr)
      self.assert_working_tree_clean()
      # Remote human branch stays untouched at human_sha; no local branch made.
      self.assertEqual(
          self.git('rev-parse', f'origin/{cb}').stdout.strip(), human_sha)
      self.assertEqual(self.git('branch', '--list', cb).stdout.strip(), '')
      with open(summary_path, 'r', encoding='utf-8') as f:
        summary = f.read()
      self.assertIn(f'has manual commits {expected_ref}', summary)
      self.assertIn(expected_action, summary)

  # User journey: A conflict branch either has an active open stacked PR or was
  # intentionally closed manually by a reviewer. Autoroll preserves the remote
  # branch untouched in both cases and records its status in the summary file.
  def test_cuj20_open_and_manually_closed_conflict_branches_preserved(self):
    """CUJ 20: Open and manually-closed conflict branches are kept intact."""
    prs_json = self._setup_conflict_repo()
    cb = 'autoroll-main-to-27.lts-conflict-101'

    self.git('checkout', '-b', cb)
    self.git('commit', '--allow-empty', '-m',
             'CONFLICTED Cherry pick PR #101: Main edit')
    tip_sha = self.get_head_sha()
    self.git('push', 'origin', cb)
    self.git('fetch', 'origin', f'refs/heads/{cb}:refs/remotes/origin/{cb}')
    self.git('checkout', 'autoroll-main-to-27.lts')
    self.git('branch', '-D', cb)

    summary_path = self._create_temp_path()
    for state, bot_email, expected_fragment in [
        (('open', 902), 'committer@example.com', 'stacked PR #902'),
        (('manually_closed', 903), 'committer@example.com',
         'PR #903 manually closed'),
        (('unknown', None), 'committer@example.com', f'(branch `{cb}`)'),
        (('orphaned_no_pr', None), '   ', 'bot email unset, keeping intact'),
    ]:
      with patch.object(
          lib, 'get_conflict_branch_pr_state', return_value=state):
        exit_code, _, _ = self.run_autoroll([
            '--source-branch',
            'main',
            '--target-branch',
            '27.lts',
            '--autoroll-file',
            '.github/AUTOROLL',
            '--max-commits',
            '10',
            '--existing-pr-sha',
            '',
            '--mode',
            'label',
            '--prs-json',
            prs_json,
            '--repo',
            'youtube/cobalt',
            '--bot-committer-email',
            bot_email,
            '--conflicts-summary-file',
            summary_path,
        ])
      self.assertEqual(exit_code, 0)
      self.assertEqual(
          self.git('rev-parse', f'origin/{cb}').stdout.strip(), tip_sha)
      self.assertEqual(self.git('branch', '--list', cb).stdout.strip(), '')
      with open(summary_path, 'r', encoding='utf-8') as f:
        self.assertIn(expected_fragment, f.read())

  # User journey: A human pushes a resolution commit to an orphaned conflict
  # branch between fetch and cleanup. Because deletion is pinned with
  # --force-with-lease, the push rejection aborts cleanup cleanly without
  # clobbering the concurrent commit or crashing the autoroll run.
  def test_cuj21_concurrent_push_aborts_orphan_deletion(self):
    """CUJ 21: --force-with-lease protects against concurrent pushes."""
    # Create a separate bare remote so push rejection is exercised end-to-end.
    with tempfile.TemporaryDirectory() as bare_dir:
      subprocess.run(['git', 'init', '--bare', bare_dir],
                     check=True,
                     capture_output=True)
      self.git('remote', 'set-url', 'origin', bare_dir)

      prs_json = self._setup_conflict_repo()
      cb = 'autoroll-main-to-27.lts-conflict-101'

      self.git('checkout', '-b', cb)
      self.git('commit', '--allow-empty', '-m',
               'CONFLICTED Cherry pick PR #101: Main edit')
      stale_sha = self.get_head_sha()
      self.git('push', 'origin', cb)
      self.git('fetch', 'origin', f'refs/heads/{cb}:refs/remotes/origin/{cb}')

      # Simulate a concurrent human push advancing origin/<cb> on the bare repo
      # after the runner's fetch (leaving local origin/<cb> at stale_sha).
      self.git('commit', '--allow-empty', '-m', 'Concurrent human push')
      concurrent_sha = self.get_head_sha()
      self.git('push', 'origin', cb)
      self.git('update-ref', f'refs/remotes/origin/{cb}', stale_sha)
      self.git('checkout', 'autoroll-main-to-27.lts')
      self.git('branch', '-D', cb)

      summary_path = self._create_temp_path()
      with patch.object(
          lib,
          'get_conflict_branch_pr_state',
          return_value=('orphaned_no_pr', None)) as mock_state:
        exit_code, stdout, stderr = self.run_autoroll([
            '--source-branch',
            'main',
            '--target-branch',
            '27.lts',
            '--autoroll-file',
            '.github/AUTOROLL',
            '--max-commits',
            '10',
            '--existing-pr-sha',
            '',
            '--mode',
            'label',
            '--prs-json',
            prs_json,
            '--repo',
            'youtube/cobalt',
            '--bot-committer-email',
            'committer@example.com',
            '--conflicts-summary-file',
            summary_path,
        ])

      mock_state.assert_called_once_with(
          'youtube/cobalt',
          cb,
          expected_head_sha=stale_sha,
          target_branch='27.lts')
      self.assertEqual(exit_code, 0)
      self.assertEqual(stdout.strip(), '- #102')
      self.assertIn('Could not reset orphaned conflict branch', stderr)
      self.assert_working_tree_clean()
      # Concurrent commit on bare remote must still be intact.
      remote_tip = self.git('ls-remote', '--heads', 'origin',
                            cb).stdout.split()[0]
      self.assertEqual(remote_tip, concurrent_sha)
      self.assertEqual(self.git('branch', '--list', cb).stdout.strip(), '')
      with open(summary_path, 'r', encoding='utf-8') as f:
        self.assertIn('could not reset remote branch', f.read())

  # User journey: Autoroll classifies every conflict-branch PR lifecycle state
  # from GitHub's pulls and timeline APIs, including reopened-then-manually-
  # closed PRs and API failures (which must fail closed as 'unknown').
  def test_get_conflict_branch_pr_state_classification(self):
    """Unit test for get_conflict_branch_pr_state across all lifecycle cases."""
    cases = [
        # Open PR takes precedence over older closed PRs.
        ([
            json.dumps([{
                'number': 10,
                'state': 'closed'
            }, {
                'number': 11,
                'state': 'open'
            }])
        ], ('open', 11)),
        # No PRs at all (e.g. API failure after branch push).
        ([json.dumps([])], ('orphaned_no_pr', None)),
        # Latest PR merged into an earlier roll branch.
        ([
            json.dumps([{
                'number': 12,
                'state': 'closed',
                'merged_at': '2026-12-01T00:00:00Z',
                'base': {
                    'ref': 'autoroll-main-to-27.lts'
                },
            }])
        ], ('orphaned_merged_earlier', 12)),
        # Auto-closed by base_ref_deleted across paginated timeline pages.
        ([
            json.dumps([{
                'number': 13,
                'state': 'closed',
                'merged_at': None
            }]),
            json.dumps([[{
                'event': 'base_ref_deleted',
                'created_at': '2026-12-09T21:03:20Z',
            }], [{
                'event': 'closed',
                'created_at': '2026-12-09T21:03:21Z',
            }]])
        ], ('orphaned_base_deleted', 13)),
        # Out-of-order asynchronous events (closed recorded 1s before
        # base_ref_deleted) within the correlation window.
        ([
            json.dumps([{
                'number': 16,
                'state': 'closed',
                'merged_at': None
            }]),
            json.dumps([[{
                'event': 'closed',
                'created_at': '2026-12-09T21:03:20Z',
            }, {
                'event': 'base_ref_deleted',
                'created_at': '2026-12-09T21:03:21Z',
            }]])
        ], ('orphaned_base_deleted', 16)),
        # Auto-retargeted after base deletion, then closed manually.
        ([
            json.dumps([{
                'number': 17,
                'state': 'closed',
                'merged_at': None
            }]),
            json.dumps([[{
                'event': 'base_ref_deleted',
                'created_at': '2026-12-09T21:03:20Z',
            }, {
                'event': 'automatic_base_change_succeeded',
                'created_at': '2026-12-09T21:03:21Z',
            }, {
                'event': 'closed',
                'created_at': '2026-12-09T21:03:25Z',
            }]])
        ], ('manually_closed', 17)),
        # Manually retargeted after base deletion, then closed manually.
        ([
            json.dumps([{
                'number': 18,
                'state': 'closed',
                'merged_at': None
            }]),
            json.dumps([[{
                'event': 'base_ref_deleted',
                'created_at': '2026-12-09T21:03:20Z',
            }, {
                'event': 'base_ref_changed',
                'created_at': '2026-12-09T21:03:22Z',
            }, {
                'event': 'closed',
                'created_at': '2026-12-09T21:03:25Z',
            }]])
        ], ('manually_closed', 18)),
        # Base deletion outside correlation window before close -> manual.
        ([
            json.dumps([{
                'number': 19,
                'state': 'closed',
                'merged_at': None
            }]),
            json.dumps([[{
                'event': 'base_ref_deleted',
                'created_at': '2026-12-09T21:03:20Z',
            }, {
                'event': 'closed',
                'created_at': '2026-12-09T21:05:30Z',
            }]])
        ], ('manually_closed', 19)),
        # Plain manual close with no prior base_ref_deleted event.
        ([
            json.dumps([{
                'number': 20,
                'state': 'closed',
                'merged_at': None
            }]),
            json.dumps([[{
                'event': 'closed',
                'created_at': '2026-12-09T21:03:20Z',
            }]])
        ], ('manually_closed', 20)),
        # Missing created_at timestamps fail closed as manually_closed.
        ([
            json.dumps([{
                'number': 21,
                'state': 'closed',
                'merged_at': None
            }]),
            json.dumps([[{
                'event': 'base_ref_deleted'
            }, {
                'event': 'closed'
            }]])
        ], ('manually_closed', 21)),
        # Auto-closed, reopened, then closed manually without base_ref_deleted.
        ([
            json.dumps([{
                'number': 14,
                'state': 'closed',
                'merged_at': None
            }]),
            json.dumps([[{
                'event': 'base_ref_deleted',
                'created_at': '2026-12-09T21:03:20Z',
            }, {
                'event': 'closed',
                'created_at': '2026-12-09T21:03:21Z',
            }, {
                'event': 'reopened',
                'created_at': '2026-12-09T21:03:22Z',
            }, {
                'event': 'closed',
                'created_at': '2026-12-09T21:03:25Z',
            }]])
        ], ('manually_closed', 14)),
    ]
    for outputs, expected in cases:
      with patch.object(lib, 'get_out', side_effect=outputs):
        self.assertEqual(
            lib.get_conflict_branch_pr_state(
                'youtube/cobalt', 'cb', target_branch='27.lts'), expected)

    # Prior manually-closed PR with stale head.sha does not mask a freshly
    # pushed PR-less branch; matching head.sha (case-insensitive) still honors
    # the manual close.
    with patch.object(
        lib,
        'get_out',
        side_effect=[
            json.dumps([{
                'number': 30,
                'state': 'closed',
                'merged_at': None,
                'head': {
                    'sha': 'a' * 40
                },
            }])
        ]) as mock_get_out:
      self.assertEqual(
          lib.get_conflict_branch_pr_state(
              'youtube/cobalt', 'cb', expected_head_sha='b' * 40),
          ('orphaned_no_pr', None))
      self.assertEqual(mock_get_out.call_count, 1)
    with patch.object(
        lib,
        'get_out',
        side_effect=[
            json.dumps([{
                'number': 30,
                'state': 'closed',
                'merged_at': None,
                'head': {
                    'sha': 'a' * 40
                },
            }]),
            json.dumps([[{
                'event': 'closed',
                'created_at': '2026-12-09T21:03:20Z',
            }]]),
        ]):
      self.assertEqual(
          lib.get_conflict_branch_pr_state(
              'youtube/cobalt', 'cb', expected_head_sha='A' * 40),
          ('manually_closed', 30))

    # PR merged directly into target_branch fails closed as 'unknown'.
    with patch.object(
        lib,
        'get_out',
        return_value=json.dumps([{
            'number': 31,
            'state': 'closed',
            'merged_at': '2026-12-01T00:00:00Z',
            'base': {
                'ref': '27.lts'
            },
        }])):
      self.assertEqual(
          lib.get_conflict_branch_pr_state(
              'youtube/cobalt', 'cb', target_branch='27.lts'), ('unknown', 31))

    # Malformed repo fails closed without invoking gh.
    for bad_repo in ('', 'cobalt', '/', 'youtube/', '/cobalt'):
      with patch.object(lib, 'get_out') as mock_get_out:
        self.assertEqual(
            lib.get_conflict_branch_pr_state(bad_repo, 'cb'), ('unknown', None))
        mock_get_out.assert_not_called()

    # API errors, missing gh binary (OSError), and unexpected JSON fail closed.
    for exc in (subprocess.CalledProcessError(1, ['gh', 'api']),
                FileNotFoundError('gh')):
      with patch.object(lib, 'get_out', side_effect=exc):
        self.assertEqual(
            lib.get_conflict_branch_pr_state('youtube/cobalt', 'cb'),
            ('unknown', None))
      with patch.object(
          lib,
          'get_out',
          side_effect=[
              json.dumps([{
                  'number': 15,
                  'state': 'closed',
                  'merged_at': None
              }]),
              exc,
          ]):
        self.assertEqual(
            lib.get_conflict_branch_pr_state('youtube/cobalt', 'cb'),
            ('unknown', 15))
    with patch.object(lib, 'get_out', return_value=json.dumps({'err': True})):
      self.assertEqual(
          lib.get_conflict_branch_pr_state('youtube/cobalt', 'cb'),
          ('unknown', None))

    # Branch names containing '+' (e.g. 25.lts.1+) must be percent-encoded.
    captured_cmds = []

    def fake_get_out(cmd):
      captured_cmds.append(cmd)
      return json.dumps([{'number': 42, 'state': 'open'}])

    with patch.object(lib, 'get_out', side_effect=fake_get_out):
      state = lib.get_conflict_branch_pr_state(
          'youtube/cobalt', 'autoroll-main-to-25.lts.1+-conflict-101')
    self.assertEqual(state, ('open', 42))
    self.assertIn('25.lts.1%2B-conflict-101', captured_cmds[0][-1])

  # User journey: Before deleting an orphaned conflict branch, autoroll checks
  # the tip committer email (%ce) and CONFLICTED subject prefix independently so
  # amended human commits, non-CONFLICTED bot commits, and unconfigured bot
  # emails all fail closed, while untouched bot cherry-picks with a distinct
  # original PR author (%ae) are recognized as untouched.
  def test_is_untouched_bot_conflict_branch_guards(self):
    """Unit test independently falsifying each untouched-bot branch guard."""
    # Bot committer + CONFLICTED prefix with distinct original PR author -> True
    self.git('checkout', '-b', 'cb-bot')
    self.git('commit', '--allow-empty', '--author',
             'Original Author <orig@example.com>', '-m',
             'CONFLICTED Cherry pick PR #101: Feature')
    untouched, _ = lib.is_untouched_bot_conflict_branch(
        'cb-bot', 'committer@example.com')
    self.assertTrue(untouched)

    # Empty or whitespace-only bot_committer_email must fail closed -> False.
    for empty_email in ('', '   '):
      untouched, _ = lib.is_untouched_bot_conflict_branch('cb-bot', empty_email)
      self.assertFalse(untouched)

    # Leading/trailing whitespace and mixed case on bot email still match.
    untouched, _ = lib.is_untouched_bot_conflict_branch(
        'cb-bot', ' Committer@Example.COM ')
    self.assertTrue(untouched)

    # Bot committer without CONFLICTED prefix -> False.
    self.git('checkout', '-b', 'cb-resolved-subject')
    self.git('commit', '--allow-empty', '-m',
             'RESOLVED Cherry pick PR #101: Feature')
    untouched, _ = lib.is_untouched_bot_conflict_branch(
        'cb-resolved-subject', 'committer@example.com')
    self.assertFalse(untouched)

    # Human committer keeping CONFLICTED subject (e.g. git commit --amend) ->
    # False.
    self.git('checkout', '-b', 'cb-human-amend')
    human_env = dict(
        self.git_env,
        GIT_COMMITTER_NAME='Human Dev',
        GIT_COMMITTER_EMAIL='human@example.com',
    )
    subprocess.run([
        'git', 'commit', '--allow-empty', '-m',
        'CONFLICTED Cherry pick PR #101: Feature'
    ],
                   cwd=self.repo_dir,
                   check=True,
                   capture_output=True,
                   text=True,
                   env=human_env)
    untouched, _ = lib.is_untouched_bot_conflict_branch(
        'cb-human-amend', 'committer@example.com')
    self.assertFalse(untouched)

  # User journey: A roll PR body listing both cleanly rolled PRs and isolated
  # conflicts is squash-merged onto the target branch. Deduplication must only
  # mark the cleanly rolled PRs as landed and never treat isolated conflicts as
  # already rolled.
  def test_isolated_conflicts_section_not_marked_as_rolled(self):
    """Regression test: isolated conflicts in PR body are not deduplicated."""
    self.git('checkout', '-b', 'squash-check')
    squash_msg = (
        'Autoroll from main to 27.lts (#999)\n\n'
        'Automated cherry-pick roll to 27.lts.\n\n'
        'Original pull requests:\n'
        '- #102\n\n'
        'Isolated conflicts (not included in this PR):\n'
        '- #101 (stacked PR #900)\n'
        '- #103 (orphaned branch `autoroll-main-to-27.lts-conflict-103` '
        'has manual commits (last PR #901 closed); rebase or reopen manually)\n'
        '\nTo merge these changes, run the autoroll script:\n')
    self.git('commit', '--allow-empty', '-m', squash_msg)
    _, rolled_prs = lib.get_rolled_source_items('HEAD~1..HEAD')
    self.assertEqual(rolled_prs, {102})


if __name__ == '__main__':
  unittest.main()
