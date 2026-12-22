---
trigger: always_on
description: "Keep public commit messages, PR titles and descriptions, and public code comments minimal, neutral, and free of internal or unreleased terms."
---

# Public Text Hygiene

`youtube/cobalt` and its public forks are world-readable and permanently archived. Keep every string authored for the public repo minimal, neutral, and free of non-public context.

## Rules

- **Keep PR titles and descriptions terse**: State what changed and why in 1-3 short, neutral bullets. Move rationale, partner context, rollout plans, and detailed diagnostics to the internal bug (`Bug: <id>`).
- **Never mention non-public identifiers**: Do not include pre-release device codenames, unreleased product or OS versions, dogfood/launch-blocker status, customer/partner specifics, internal shortlinks (`go/`), `.corp.google.com` / `.googleplex.com` URLs, or credentials/tokens in code comments, commit messages, PR titles/descriptions, or bot prompts.
- **Scan before publishing**: Run `python3 cobalt/tools/pr_hygiene/check_public_text.py` on commit messages, PR titles/bodies, and staged diffs before committing, pushing, or creating/editing a PR.

Use `--text "<text>"` for each public field, `--commit-msg <path>` for a commit message, and `--staged-diff` for staged additions. Review warnings and fix errors before publishing. To check private terms locally, set `COBALT_PRIVATE_TERMS_FILE` to a private list outside the repository. Never commit the list.
