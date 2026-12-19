---
name: cobalt-public-pr-hygiene
description: 'Keeps public Cobalt PR descriptions, commit messages, and code comments minimal and neutral, and checks text with check_public_text.py before push or upload.'
---

# Skill: Cobalt Public PR Hygiene

Ensure every commit message, pull request title/description, and public code comment in `youtube/cobalt` stays minimal, neutral, and free of internal or unreleased information.

## When to Use

Run this workflow before:
- Creating a commit (`git commit`) in Cobalt.
- Creating or editing a pull request (`gh pr create` / `gh pr edit`) or posting PR comments.
- Finalizing public code comments or test fixtures.

## Guardrails

1. **Keep PR text minimal and neutral**: Describe the technical change in 1-3 short lines. Put design context, rollout timelines, partner specifics, and benchmark deep-dives inside the linked internal bug (`Bug: <id>`).
2. **Exclude sensitive categories**: Never include:
   - Pre-release hardware codenames or unreleased product/firmware/OS versions.
   - Dogfood, fishfood, or launch-blocker status notes.
   - Internal shortlinks (`go/`), `.corp.google.com` / `.googleplex.com` hosts, or non-public URLs.
   - API keys, tokens, or private key blocks.
3. **Use generic terminology in code and tests**: Prefer functional hardware descriptors (e.g., RAM tier or platform family) instead of internal model or partner codenames.

## Pre-Upload Check

Run the repository scanner before committing or uploading:

```bash
# Check PR title and body text
python3 cobalt/tools/pr_hygiene/check_public_text.py \
  --text "<PR title>" \
  --text "<PR body>"

# Check a commit message file
python3 cobalt/tools/pr_hygiene/check_public_text.py --commit-msg .git/COMMIT_EDITMSG

# Check staged diff added lines
python3 cobalt/tools/pr_hygiene/check_public_text.py --staged-diff
```

Googlers can point `COBALT_PRIVATE_TERMS_FILE` to a local private denylist file (for example, the internal list in `experimental/cobalt/ai_tools/public_text_denylist.txt` when accessible) so the scanner blocks confidential project or device names locally while staying safe in public CI.
