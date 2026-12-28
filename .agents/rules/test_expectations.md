---
trigger: model_decision
description: "Where to put web test expectations in Cobalt. Apply when adding or changing entries in third_party/blink/web_tests/TestExpectations or CobaltTestExpectations."
---

# Web Test Expectations

Cobalt keeps its own web test expectations in
`third_party/blink/web_tests/CobaltTestExpectations`. The upstream
`third_party/blink/web_tests/TestExpectations` file is owned by Chromium and
changes on every Chromium roll, so Cobalt edits to it cause roll conflicts.

## Rules

- **Add Cobalt expectations to `CobaltTestExpectations`**: Any expectation for a
  Cobalt-specific test (e.g. under `wpt_internal/cobalt/`) or for a failure
  caused by Cobalt, such as one tracked by a `b/` bug, goes in
  `CobaltTestExpectations`.
- **Do not add entries to `TestExpectations`**: Do not add or modify lines in
  the upstream `TestExpectations` file. Removing Cobalt entries that were added
  there earlier is fine.
- **Format**: Follow the existing entries in `CobaltTestExpectations`. Put a
  `# Cobalt bug: b/<id>.` comment above each group of entries, and use only the
  tags and results declared in the file header.

## Example

```
# Cobalt bug: b/123456789.
wpt_internal/cobalt/h5vcc-example/example.https.any.html [ Failure ]
```
