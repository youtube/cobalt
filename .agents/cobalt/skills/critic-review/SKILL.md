---
name: critic-review
description: >-
  Perform multi-perspective code reviews using a pool of specialized
  reviewer personas. Use at the end of each coding task in an
  implementation plan or when reviewing diffs.
---

# Critic Review: Multi-Persona Code Review

A multi-agent code review workflow executed at the end of each task to
verify correctness, robustness, security, style, and project guidelines.

## When to Use

- At the end of each task in an implementation plan before proceeding.
- When performing a comprehensive review of a PR, diff, or patch.
- Whenever multi-perspective validation (e.g. style, security, zero-trust,
  adversarial testing) is requested.

## Skill Folder Structure

```text
.agents/cobalt/skills/critic-review/
├── SKILL.md                 # Main workflow & instructions (this file)
├── references/              # Procedural guidelines & context rules
│   └── context_rule.md      # Mandatory context verification checklist
└── resources/               # Assets, templates, and reviewer configs
    └── reviewers/           # General reviewer personas (*.md)
```

Domain-specific reviewers live in `.github/reviewers/` and
`.agents/cobalt/reviewers/` and are resolved via
`.github/scripts/resolve_codeowners.py`.

## Reviewer Subagents Pool & Discovery

1. `.github/reviewers/{name}.md` (repository domain/CODEOWNERS reviewers).
2. `.agents/cobalt/reviewers/{name}.md` (Cobalt-specific domain reviewers).
3. `resources/reviewers/{name}.md` (general critic reviewers).

## Workflow

### 1. Group Selection
Select all pool critics matching the review area of expertise (up to 5,
matched via `description` and `tags`) plus all resolved CODEOWNERS and
path-matched critics:
```bash
# CODEOWNERS mode (diff vs HEAD, outputs <name>-reviewer.md)
python3 .github/scripts/resolve_codeowners.py
# PR / stdin (CODEOWNERS mode)
git diff --name-only origin/main...HEAD | \
  python3 .github/scripts/resolve_codeowners.py
# Path-matched reviewer mode (used by .github/workflows/pull_request.yml)
git diff --name-only origin/main...HEAD | \
  python3 .github/scripts/resolve_codeowners.py --paths
# Explicit paths (supports default or --paths mode)
python3 .github/scripts/resolve_codeowners.py [--paths] <file1> <file2> ...
```
Default mode matches `.github/CODEOWNERS` and outputs `<name>-reviewer.md`
names; `--paths` scans `.github/reviewers/*.md` and
`.agents/cobalt/reviewers/*.md` for matching frontmatter `paths` (and
optional `codeowner_teams`), outputting reviewer file paths. If
`.github/CODEOWNERS` exists and no domain critics match (or a resolved
persona file is missing), cover with general pool reviewers and escalate to
a human if coverage is unclear.

### 2. Context Preparation & Verification
Before dispatching reviews, verify that all mandatory context is assembled
per [`context_rule.md`](references/context_rule.md):
- `<user_instructions>`: Original goal and all subsequent user prompts.
- `<current_state>`: Exact diffs, changed files, and relevant context.
- `<user_feedback>` (optional): Any specific user feedback or constraints.

### 3. Review Execution
- Invoke the selected reviewer subagents in parallel with the review
  context.
- Each reviewer evaluates the changes against their domain criteria and
  produces an evidence-backed report.
- Remind reviewers if any response is pending.

### 4. Review Synthesis
- Evaluate findings across all reviewer reports.
- Synthesize actionable feedback, prioritizing security and correctness.

## Enablement

Custom critics need `name`, `description`, and `tags`, `paths`, or
`codeowner_teams`.
```markdown
## Source Code Control Policy
- [ ] **Codeowners Review**: Required via `.github/CODEOWNERS` critics.
- [ ] **KISSY Review**: Required via `kissy-reviewer`.
- [ ] **Style Guide Review**: Required via `styleguide-reviewer`.
```
