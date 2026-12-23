#!/usr/bin/env python3
"""Library for autoroller scripts."""
from collections import defaultdict
from datetime import datetime
import enum
import fnmatch
import json
import re
import shutil
import subprocess
import sys
import urllib.parse


@enum.unique
class CommitStatus(enum.Enum):
  """Represents the outcome of a commit attempt."""
  SUCCESS = 'success'  # Successfully committed.
  CONFLICTED = 'conflicted'  # Committed with conflicts.
  FAILED = 'failed'  # The commit failed due to conflicts or other errors.


def log(msg):
  print(msg, file=sys.stderr)


def run(cmd, cwd=None):
  subprocess.run(cmd, check=True, stdout=sys.stderr, cwd=cwd)


def get_out(cmd):
  res = subprocess.run(cmd, capture_output=True, text=True, check=True)
  return res.stdout


def _matches_path_pattern(path, pattern):
  """Returns True if `path` matches a prefix or glob `pattern`."""
  if any(c in pattern for c in '*?['):
    if pattern.startswith('**/'):
      return (fnmatch.fnmatchcase(path, pattern) or
              fnmatch.fnmatchcase(path, pattern[3:]))
    return fnmatch.fnmatchcase(path, pattern)
  norm = pattern.rstrip('/')
  return path == norm or path.startswith(norm + '/')


def only_touches(sha, patterns):
  """Returns True if every file changed by `sha` matches `patterns`."""
  out = get_out(
      ['git', 'diff-tree', '--no-commit-id', '--name-only', '-r', '-z', sha])
  changed = [f for f in out.split('\0') if f]
  return bool(changed) and all(
      any(_matches_path_pattern(f, p) for p in patterns) for f in changed)


def cleanup_conflict_branch(branch, expected_remote_sha=None):
  """Deletes obsolete local and remote conflict branches.

  When `expected_remote_sha` is provided, pins the deletion with
  `--force-with-lease` so concurrent pushes to the remote branch are never
  clobbered.
  """
  remote_refs = set(
      get_out([
          'git', 'for-each-ref', '--format=%(refname:short)',
          'refs/remotes/origin/'
      ]).splitlines())
  if branch in remote_refs or f'origin/{branch}' in remote_refs:
    cmd = ['git', 'push']
    if expected_remote_sha:
      cmd.append(
          f'--force-with-lease=refs/heads/{branch}:{expected_remote_sha}')
    cmd.extend(['origin', '--delete', branch])
    run(cmd)
    # Remove the local remote-tracking ref explicitly: under single-branch
    # fetch refspecs (such as actions/checkout), `git push --delete` leaves
    # refs/remotes/origin/<branch> behind. No-op when already pruned.
    run(['git', 'update-ref', '-d', f'refs/remotes/origin/{branch}'])

  local_refs = set(
      get_out(
          ['git', 'for-each-ref', '--format=%(refname:short)',
           'refs/heads/']).splitlines())
  if branch in local_refs:
    run(['git', 'branch', '-D', branch])


def is_untouched_bot_conflict_branch(ref, bot_committer_email):
  """Returns (is_untouched, tip_sha) for a conflict branch ref.

  Checks committer email (%ce), never author email (%ae), because
  bot-created cherry-picks preserve the original PR author.
  """
  out = get_out(['git', 'log', '-1', '--format=%H%x00%ce%x00%s', ref])
  sha, committer_email, subject = out.rstrip('\n').split('\x00', 2)
  expected_email = (bot_committer_email or '').strip().lower()
  untouched = (
      bool(expected_email) and
      committer_email.strip().lower() == expected_email and
      subject.startswith('CONFLICTED '))
  return untouched, sha


# Maximum interval between GitHub's asynchronous `base_ref_deleted` and
# `closed` timeline events (in either order) to treat a close as automatic.
_BASE_REF_DELETED_WINDOW_SECONDS = 60


def _parse_github_timestamp(value):
  """Parses a timezone-aware ISO-8601 GitHub timestamp, or returns None."""
  if not isinstance(value, str) or not value:
    return None
  try:
    parsed = datetime.fromisoformat(value.replace('Z', '+00:00'))
  except ValueError:
    return None
  return parsed if parsed.tzinfo is not None else None


def get_conflict_branch_pr_state(repo,
                                 branch,
                                 expected_head_sha=None,
                                 target_branch=None):
  """Returns (state, pr_number) for PRs whose head ref is `branch`.

  When `expected_head_sha` is supplied, a closed PR whose frozen `head.sha`
  differs from `expected_head_sha` is treated as belonging to an earlier branch
  incarnation ('orphaned_no_pr') rather than the current tip. When
  `target_branch` is supplied, a merged PR whose `base.ref` already equals
  `target_branch` fails closed as 'unknown' so deduplication misses never
  recreate an already-landed cherry-pick.

  States:
    - 'open': an open PR exists (targeting roll branch or target branch).
    - 'orphaned_no_pr': no PR exists (e.g., transient API error after push).
    - 'orphaned_base_deleted': latest PR was auto-closed by base deletion.
    - 'orphaned_merged_earlier': latest PR merged into an earlier roll branch
      that never reached the target branch.
    - 'manually_closed': latest PR was closed without base_ref_deleted.
    - 'unknown': GitHub API query failed or state is ambiguous; caller should
      preserve the branch.
  """
  if not isinstance(repo, str) or '/' not in repo:
    log(f'::warning::Invalid repo "{repo}" when querying PR state for '
        f'{branch}; keeping intact.')
    return 'unknown', None
  owner, repo_name = repo.split('/', 1)
  if not owner or not repo_name:
    log(f'::warning::Invalid repo "{repo}" when querying PR state for '
        f'{branch}; keeping intact.')
    return 'unknown', None
  pulls_query = urllib.parse.urlencode({
      'state': 'all',
      'head': f'{owner}:{branch}',
      'sort': 'created',
      'direction': 'desc',
      'per_page': 100,
  })
  try:
    prs = json.loads(
        get_out(['gh', 'api', f'repos/{repo}/pulls?{pulls_query}']))
  except (subprocess.CalledProcessError, json.JSONDecodeError, OSError) as e:
    log(f'::warning::Failed to query PR state for {branch}: {e}')
    return 'unknown', None

  if not isinstance(prs, list):
    log(f'::warning::Unexpected PR list payload for {branch}.')
    return 'unknown', None

  for pr in prs:
    if isinstance(pr, dict) and pr.get('state') == 'open':
      return 'open', pr.get('number')

  if not prs:
    return 'orphaned_no_pr', None

  latest = prs[0]
  if not isinstance(latest, dict) or 'number' not in latest:
    return 'unknown', None
  head = latest.get('head')
  head_sha = head.get('sha') if isinstance(head, dict) else None
  if (expected_head_sha and isinstance(head_sha, str) and head_sha and
      head_sha.lower() != expected_head_sha.lower()):
    return 'orphaned_no_pr', None
  pr_num = latest['number']
  if latest.get('merged_at'):
    base = latest.get('base')
    base_ref = base.get('ref') if isinstance(base, dict) else None
    if target_branch and base_ref == target_branch:
      log(f'::warning::Conflict branch {branch} PR #{pr_num} was '
          f'already merged directly into {target_branch}; keeping intact.')
      return 'unknown', pr_num
    return 'orphaned_merged_earlier', pr_num
  try:
    pages = json.loads(
        get_out([
            'gh', 'api', '--paginate', '--slurp',
            f'repos/{repo}/issues/{pr_num}/timeline?per_page=100'
        ]))
  except (subprocess.CalledProcessError, json.JSONDecodeError, OSError) as e:
    log(f'::warning::Failed to query timeline for PR #{pr_num} ({branch}): {e}')
    return 'unknown', pr_num

  if not isinstance(pages, list):
    log(f'::warning::Unexpected timeline payload for PR #{pr_num} ({branch}).')
    return 'unknown', pr_num

  events = []
  for item in pages:
    if isinstance(item, list):
      events.extend(e for e in item if isinstance(e, dict))
    elif isinstance(item, dict):
      events.append(item)

  # Reset across reopens and retargets so an earlier base deletion (e.g., an
  # auto-retargeted PR) cannot mark a later manual close as automatic.
  # Correlate by timestamp proximity in either order because GitHub emits
  # `base_ref_deleted` and `closed` asynchronously.
  base_deleted_times = []
  closed_time = None
  for event in events:
    kind = event.get('event')
    if kind in ('reopened', 'automatic_base_change_succeeded',
                'base_ref_changed'):
      base_deleted_times.clear()
      closed_time = None
    elif kind == 'base_ref_deleted':
      ts = _parse_github_timestamp(event.get('created_at'))
      if ts is not None:
        base_deleted_times.append(ts)
    elif kind == 'closed':
      closed_time = _parse_github_timestamp(event.get('created_at'))

  closed_by_base_deletion = (
      closed_time is not None and any(
          abs((ts -
               closed_time).total_seconds()) <= _BASE_REF_DELETED_WINDOW_SECONDS
          for ts in base_deleted_times))
  if closed_by_base_deletion:
    return 'orphaned_base_deleted', pr_num
  return 'manually_closed', pr_num


def get_start_sha(branch, autoroll_file):
  """Returns an autoroll start SHA or None if CONFLICTED."""
  start = get_out(['git', 'show', f'{branch}:{autoroll_file}']).strip()

  if start.startswith('CONFLICTED:'):
    return None
  return start


def get_commits(branch, start):
  """Returns a list of commits in chronological order.

  Starting from the non-inclusive start, the commits are represented as a
  (sha, title, pr_num) tuple.
  """
  cmd = [
      'git', 'rev-list', '--oneline', '--no-abbrev-commit', '--reverse',
      f'{start}..{branch}'
  ]
  lines = get_out(cmd).splitlines()

  commits = []
  for line in lines:
    # match.groups() returns (sha, title, pr_num)
    # If no PR number is found, pr_num will be None
    match = re.search(r'^(\w+) (.*?)(?: \(#(\d+)\))?$', line)
    if match:
      commits.append(match.groups())
  return commits


def get_rolled_source_items(rev_range):
  """Returns (rolled_shas, rolled_pr_nums) cherry-picked in rev_range."""
  output = get_out(['git', 'log', rev_range, '--format=%B'])
  shas = set(
      re.findall(r'\(cherry picked from commit ([0-9a-fA-F]+)\)', output))
  prs = set()
  pattern = (r'(?:Refer to (?:the )?original PR: '
             r'(?:https://github\.com/[^/]+/[^/]+/pull/)?#?|'
             r'Cherry pick PR #)(\d+)')
  for m in re.finditer(pattern, output):
    prs.add(int(m.group(1)))
  for block in re.findall(
      r'^Original pull requests:\r?\n'
      r'((?:- (?:#\d+|[0-9a-fA-F]{7,40})(?:\r?\n|\Z))+)', output, re.MULTILINE):
    for line in block.splitlines():
      item = line[2:]
      if item.startswith('#'):
        prs.add(int(item[1:]))
      else:
        shas.add(item)
  return shas, prs


_PR_LABELS_CACHE = {}


def load_pr_labels_from_file(json_path):
  """Loads PR labels from a JSON file generated by gh pr list.

  The JSON format is expected to be a list of objects containing:
  [{"number": 123, "labels": [{"name": "..."}, ...]}, ...]
  """
  with open(json_path, 'r', encoding='utf-8') as f:
    prs_data = json.load(f)
  for pr in prs_data:
    pr_num = pr.get('number')
    if pr_num is not None:
      labels = {
          label['name']
          for label in pr.get('labels', [])
          if isinstance(label, dict) and 'name' in label
      }
      _PR_LABELS_CACHE[int(pr_num)] = labels


def get_pr_labels(pr_num):
  """Returns a set of label names for a PR number from loaded cache."""
  return _PR_LABELS_CACHE.get(int(pr_num), set())


def get_cherry_pick_metadata(sha, title, pr_num):
  log_output = get_out(
      ['git', 'log', '-1', '--format=%ad%x00%an <%ae>%x00%b', sha])
  parts = log_output.split('\x00', 2)
  date = parts[0]
  author = parts[1]
  body = ''.join(parts[2:])
  body_section = f'{body}\n\n' if body else ''

  if pr_num is not None:
    msg = (f'Cherry pick PR #{pr_num}: {title}\n\n'
           f'Refer to original PR: #{pr_num}\n\n'
           f'{body_section}'
           f'(cherry picked from commit {sha})')
  else:
    msg = (f'Cherry pick commit {sha}: {title}\n\n'
           f'Refer to original commit: {sha}\n\n'
           f'{body_section}'
           f'(cherry picked from commit {sha})')

  return date, author, msg


def get_unmerged_files():
  """Returns a dict of files with conflicts mapping to named stages.

  Stages are mapped as follows:
  - '1': 'ancestor'
  - '2': 'ours'
  - '3': 'theirs'
  """
  lines = get_out(['git', 'ls-files', '-u']).splitlines()
  files = defaultdict(set)
  stage_map = {'1': 'ancestor', '2': 'ours', '3': 'theirs'}
  for line in lines:
    parts = line.split('\t', 1)
    if len(parts) < 2:
      log(f'Warning: Malformed line (missing tab): {line}')
      continue
    metadata, path = parts
    meta_parts = metadata.split()
    if len(meta_parts) < 3:
      log(f'Warning: Malformed metadata: {metadata}')
      continue
    _, _, stage = meta_parts[:3]
    stage_name = stage_map.get(stage, stage)
    files[path].add(stage_name)
  return files


def resolve_conflicts(unmerged_files):
  """Attempts to resolve conflicts automatically.

  Returns:
    bool: True if all conflicts were resolved, False otherwise.
  """
  # Special handling for .gitmodules to prevent "bad config" fatal errors
  if '.gitmodules' in unmerged_files:
    shutil.move('.gitmodules', '.gitmodules_conflict')
    run(['git', 'checkout', '--ours', '--', '.gitmodules'])
    run(['git', 'add', '--sparse', '--', '.gitmodules', '.gitmodules_conflict'])
    unmerged_files.pop('.gitmodules', None)

  deleted_by_us = []
  deleted_by_them = []
  submodule_conflicts = []
  other_conflicts = []

  for path, stages in unmerged_files.items():
    # Check if this path is a submodule (mode 160000)
    file_info = get_out(['git', 'ls-files', '-u', '--', path])
    is_submodule = '160000' in file_info

    if 'theirs' in stages and 'ours' not in stages:
      deleted_by_us.append(path)
    elif 'theirs' not in stages and 'ours' in stages:
      deleted_by_them.append(path)
    elif is_submodule:
      submodule_conflicts.append(path)
    else:
      other_conflicts.append(path)

  if deleted_by_us:
    log(f'Resolving \'deleted by us\' conflicts: {deleted_by_us}')
    run(['git', 'rm', '--sparse', '--ignore-unmatch', '--'] + deleted_by_us)
    for path in deleted_by_us:
      unmerged_files.pop(path, None)

  if deleted_by_them:
    log(f'Resolving \'deleted by them\' conflicts: {deleted_by_them}')
    run(['git', 'rm', '--sparse', '--ignore-unmatch', '--'] + deleted_by_them)
    for path in deleted_by_them:
      unmerged_files.pop(path, None)

  if submodule_conflicts:
    log(f'Resolving submodule conflicts: {submodule_conflicts}')
    for path in submodule_conflicts:
      ls_files_out = get_out(['git', 'ls-files', '-u', '--', path])
      match = re.search(r'160000 ([a-f0-9]+) 3', ls_files_out)
      theirs_sha = match.group(1)
      run([
          'git', 'update-index', '--add', '--cacheinfo',
          f'160000,{theirs_sha},{path}'
      ])
      unmerged_files.pop(path, None)

  if other_conflicts:
    log(f'Cannot resolve conflicts: {other_conflicts}')
    return False

  return True


def apply_and_commit(action,
                     sha,
                     metadata,
                     first_commit,
                     autoroll_metadata=None):
  """Attempts to apply a single commit.

  Returns:
    CommitStatus: Enum indicating the outcome of the operation.
      - SUCCESS: Successfully committed.
      - CONFLICTED: Committed with conflicts.
      - FAILED: The commit failed due to conflicts or other errors.
    unmerged_files: List of files with conflicts.
  """
  date, author, msg = metadata
  result = CommitStatus.SUCCESS
  unmerged_files = None

  # Apply
  try:
    run(['git', action, '--no-commit', sha])
  except subprocess.CalledProcessError:
    unmerged_files = get_unmerged_files()
    if resolve_conflicts(unmerged_files):
      unmerged_files = None
    else:
      unmerged_files = list(unmerged_files)

      if not first_commit:
        run(['git', 'reset', '--hard', 'HEAD'])
        return CommitStatus.FAILED, unmerged_files

      # In a sparse checkout, conflicted paths outside the sparse cone are not
      # guaranteed to be materialized in the working tree, which makes
      # `git add` fail with "pathspec did not match any files". Recreate the
      # conflicted merge result (with conflict markers) from the unmerged index
      # entries so the files exist before staging them.
      run(['git', 'checkout', '-m', '--'] + unmerged_files)
      run(['git', 'add', '--sparse', '--'] + unmerged_files)
      msg = f'CONFLICTED {msg}'
      result = CommitStatus.CONFLICTED

  # Update autoroll file
  if autoroll_metadata:
    autoroll_file, autoroll_sha, update_on_success = autoroll_metadata
    if result == CommitStatus.CONFLICTED or update_on_success:
      with open(autoroll_file, 'w', encoding='utf-8') as f:
        if result == CommitStatus.CONFLICTED:
          f.write(f'CONFLICTED:{autoroll_sha}\n')
        else:
          f.write(f'{autoroll_sha}\n')
      run(['git', 'add', '--sparse', '--', autoroll_file])

  # Commit
  run([
      'git', 'commit', '--no-verify', f'--date={date}', f'--author={author}',
      '-m', msg
  ])
  return result, unmerged_files
