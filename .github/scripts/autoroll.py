#!/usr/bin/env python3
"""Script to automatically roll branch."""
import argparse
import os
import subprocess
import sys
import autoroll_lib as lib


def cherry_pick(sha, metadata, first_commit, autoroll_metadata):
  return lib.apply_and_commit('cherry-pick', sha, metadata, first_commit,
                              autoroll_metadata)


def main():
  p = argparse.ArgumentParser()
  p.add_argument('--source-branch', required=True)
  p.add_argument('--target-branch', required=True)
  p.add_argument('--autoroll-file', required=True)
  p.add_argument('--max-commits', type=int, required=True)
  p.add_argument('--existing-pr-sha', required=True)
  p.add_argument(
      '--mode',
      choices=['full', 'label'],
      default='full',
      help='Roll mode: "full" rolls all commits, "label" rolls only PRs with '
      'the target cherry-pick label.')
  p.add_argument(
      '--prs-json',
      help='Path to JSON file containing pre-fetched PRs and labels.')
  p.add_argument(
      '--skip-paths',
      nargs='+',
      help='Never roll source commits that only change files matching these '
      'paths or glob patterns.')
  p.add_argument(
      '--repo',
      default=None,
      help='GitHub owner/repo for inspecting orphaned conflict branch PRs.')
  p.add_argument(
      '--bot-committer-email',
      default=os.environ.get('GIT_COMMITTER_EMAIL', ''),
      help='Committer email used by the autoroll bot when creating conflict '
      'commits.')
  p.add_argument(
      '--conflicts-summary-file',
      default=None,
      help='Optional path to write a Markdown bullet list of isolated or '
      'orphaned conflicts for the roll PR body.')
  args = p.parse_args()
  bot_committer_email = args.bot_committer_email.strip()

  target_start = lib.get_start_sha(args.target_branch, args.autoroll_file)
  autoroll_start = lib.get_start_sha('HEAD', args.autoroll_file)

  if autoroll_start is None:
    lib.log('Autoroll branch has an unresolved CONFLICTED commit.')
    sys.exit(1)

  if args.existing_pr_sha:
    lib.run(['git', 'fetch', 'origin', args.existing_pr_sha])
    commit_title = lib.get_out(
        ['git', 'log', '-1', args.existing_pr_sha, '--format=%s']).strip()
    if commit_title.startswith('CONFLICTED'):
      lib.log('Autoroll branch has a resolved CONFLICTED commit. '
              'Squash and merge before autoroll will continue.')
      sys.exit(1)

  # Commits in source but not in target
  commits_to_target = lib.get_commits(args.source_branch, target_start)
  already_rolled_shas, already_rolled_prs = lib.get_rolled_source_items(
      f'{args.target_branch}..HEAD')
  target_shas, target_prs = lib.get_rolled_source_items(args.target_branch)

  if args.mode == 'label':
    if not args.prs_json:
      lib.log('Error: --prs-json is required in label mode.')
      sys.exit(1)
    lib.load_pr_labels_from_file(args.prs_json)

  target_label = f'cp-{args.target_branch}'
  commits_added = []
  isolated_conflicts = []
  existing_refs = set(
      lib.get_out([
          'git', 'for-each-ref', '--format=%(refname:short)', 'refs/heads/',
          'refs/remotes/origin/'
      ]).splitlines())

  limit_reached = False
  for sha, title, pr_num in commits_to_target:
    identifier = f'- #{pr_num}' if pr_num else f'- {sha}'

    conflict_branch = (f'autoroll-{args.source_branch}-to-'
                       f'{args.target_branch}-conflict-{pr_num or sha[:7]}')
    had_conflict_branch = (
        conflict_branch in existing_refs or
        f'origin/{conflict_branch}' in existing_refs)

    # Skip commits confined to --skip-paths (e.g. Chromium agent syncs).
    if args.skip_paths and lib.only_touches(sha, args.skip_paths):
      lib.log(f'Skipping {sha}: only touches --skip-paths.')
      if had_conflict_branch:
        lib.cleanup_conflict_branch(conflict_branch)
        existing_refs.discard(conflict_branch)
        existing_refs.discard(f'origin/{conflict_branch}')
      continue

    # Skip if already merged in target branch
    pr_num_int = int(pr_num) if pr_num else None
    if sha in target_shas or (pr_num_int and pr_num_int in target_prs):
      if had_conflict_branch:
        lib.cleanup_conflict_branch(conflict_branch)
        existing_refs.discard(conflict_branch)
        existing_refs.discard(f'origin/{conflict_branch}')
      continue

    # Skip if already in autoroll (matched by SHA or original PR number)
    if sha in already_rolled_shas or (pr_num_int and
                                      pr_num_int in already_rolled_prs):
      commits_added.append(identifier)
      if had_conflict_branch:
        lib.cleanup_conflict_branch(conflict_branch)
        existing_refs.discard(conflict_branch)
        existing_refs.discard(f'origin/{conflict_branch}')
      continue

    # In label mode, only migrate PRs that have the cherry pick label applied
    if args.mode == 'label':
      if not pr_num:
        continue
      labels = lib.get_pr_labels(pr_num)
      if target_label not in labels:
        continue

    if not limit_reached and len(commits_added) >= args.max_commits:
      lib.log(f'Reached commit limit ({args.max_commits}).')
      limit_reached = True
    if limit_reached and not had_conflict_branch:
      continue

    # Commit PR
    metadata = lib.get_cherry_pick_metadata(sha, title, pr_num)
    autoroll_metadata = (args.autoroll_file, sha, args.mode == 'full' and
                         not limit_reached)

    result, _ = cherry_pick(sha, metadata, False, autoroll_metadata)

    if result == lib.CommitStatus.FAILED:
      recreate = False
      conflict_note = None
      if not had_conflict_branch:
        recreate = True
        conflict_note = (f'{identifier} (new conflict branch '
                         f'`{conflict_branch}`)')
      elif (args.repo and f'origin/{conflict_branch}' in existing_refs and
            conflict_branch not in existing_refs):
        untouched, remote_sha = lib.is_untouched_bot_conflict_branch(
            f'origin/{conflict_branch}', bot_committer_email)
        pr_state, pr_number = lib.get_conflict_branch_pr_state(
            args.repo,
            conflict_branch,
            expected_head_sha=remote_sha,
            target_branch=args.target_branch)
        if pr_state == 'open':
          lib.log(f'Conflicted commit ({sha}) already isolated on '
                  f'{conflict_branch} (PR #{pr_number}); keeping intact.')
          conflict_note = f'{identifier} (stacked PR #{pr_number})'
        elif pr_state in ('orphaned_no_pr', 'orphaned_base_deleted',
                          'orphaned_merged_earlier'):
          if untouched:
            lib.log(f'Orphaned bot conflict branch {conflict_branch} '
                    f'({pr_state}); recreating on current roll branch.')
            try:
              lib.cleanup_conflict_branch(
                  conflict_branch, expected_remote_sha=remote_sha)
              existing_refs.discard(f'origin/{conflict_branch}')
              recreate = True
              conflict_note = (f'{identifier} (recreated conflict branch '
                               f'`{conflict_branch}`)')
            except subprocess.CalledProcessError as e:
              lib.log(f'::warning::Could not reset orphaned conflict branch '
                      f'{conflict_branch}: {e}')
              conflict_note = (f'{identifier} (orphaned branch '
                               f'`{conflict_branch}` could not reset remote '
                               'branch; keeping intact)')
          elif not bot_committer_email:
            lib.log(f'::warning::Orphaned conflict branch {conflict_branch} '
                    'cannot be verified without --bot-committer-email; '
                    'keeping intact.')
            conflict_note = (f'{identifier} (orphaned branch '
                             f'`{conflict_branch}`; bot email unset, '
                             'keeping intact)')
          else:
            if pr_state == 'orphaned_merged_earlier' and pr_number:
              pr_ref = f' (PR #{pr_number} merged into an earlier roll)'
              action = 'rebase or open a new PR manually'
            else:
              pr_ref = f' (last PR #{pr_number} closed)' if pr_number else ''
              action = 'rebase or reopen manually'
            lib.log(f'::warning::Orphaned conflict branch {conflict_branch} '
                    f'has manual commits{pr_ref}; keeping intact - {action}.')
            conflict_note = (f'{identifier} (orphaned branch '
                             f'`{conflict_branch}` has manual commits{pr_ref}; '
                             f'{action})')
        elif pr_state == 'manually_closed':
          lib.log(f'Conflicted commit ({sha}) PR #{pr_number} was manually '
                  f'closed; keeping {conflict_branch} intact.')
          conflict_note = (f'{identifier} (PR #{pr_number} manually closed; '
                           f'branch `{conflict_branch}` kept intact)')
        else:
          lib.log(f'Conflicted commit ({sha}) already isolated on '
                  f'{conflict_branch} (PR state unknown); keeping intact.')
          conflict_note = f'{identifier} (branch `{conflict_branch}`)'
      else:
        lib.log(f'Conflicted commit ({sha}) already isolated on '
                f'{conflict_branch}; keeping intact.')
        conflict_note = f'{identifier} (branch `{conflict_branch}`)'

      if recreate:
        lib.log(f'Isolating conflicted commit ({sha}) on {conflict_branch}.')
        lib.run(['git', 'checkout', '-B', conflict_branch])
        cherry_pick(sha, metadata, True, None)
        lib.run(['git', 'checkout', '-'])
        existing_refs.add(conflict_branch)
      if conflict_note:
        isolated_conflicts.append(conflict_note)
      continue

    commits_added.append(identifier)
    if had_conflict_branch:
      lib.log(f'Conflict resolved for {sha}; cleaning up {conflict_branch}.')
      lib.cleanup_conflict_branch(conflict_branch)
      existing_refs.discard(conflict_branch)
      existing_refs.discard(f'origin/{conflict_branch}')

  if args.conflicts_summary_file:
    with open(args.conflicts_summary_file, 'w', encoding='utf-8') as f:
      if isolated_conflicts:
        f.write('\n'.join(isolated_conflicts) + '\n')

  if commits_added:
    print('\n'.join(commits_added))


if __name__ == '__main__':
  main()
