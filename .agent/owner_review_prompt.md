Review the PR diff below as the lead reviewer.
The full PR source tree is available in read-only mode at the path given in
`<pr_src>` (use `read_file`, `list_directory`, `glob`, or `grep_search` with
that path to inspect surrounding code).
Run each matching reviewer persona provided in `<reviewers>` as a subagent using
its prompt file.

Produce comments ONLY on files matching each reviewer's own `paths` globs
(never comment on files outside a reviewer's `paths`).
In `"comments"`, each `"path"` MUST be the repository-relative path from the
diff (never prefix it with the `<pr_src>` directory).
Start EVERY inline comment's body with a markdown header identifying the
reviewer persona (e.g. `#### 🛡️ Review by \`<reviewer-name>\`` followed by a
blank line), and include change suggestions in ` ```suggestion ` blocks where
appropriate.
Write the final review result using the `write_file` tool directly to the path
given in `<review_file>` as raw JSON (no markdown code fences, overriding any
output format in the reviewer prompts) with fields:
{"summary": "overall review summary", "comments": [{"path": "file/path", "line": 12, "body": "#### 🛡️ Review by `<reviewer-name>`\n\ncomment with ```suggestion\nreplacement\n```"}]}
After writing that file, respond with a brief confirmation.
