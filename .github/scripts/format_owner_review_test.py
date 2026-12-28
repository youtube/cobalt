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
"""Unit tests for format_owner_review.py."""

import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

from format_owner_review import (
    MAX_COMMENTS,
    format_review,
    main,
    parse_diff_valid_lines,
    sanitize_markdown,
)


class FormatOwnerReviewTest(unittest.TestCase):

  def test_parse_diff_valid_lines(self):
    diff = ("diff --git a/foo.py b/foo.py\n"
            "--- a/foo.py\n"
            "+++ b/foo.py\n"
            "@@ -10,3 +10,4 @@\n"
            " ctx\n"
            "-old\n"
            "+new1\n"
            "+new2\n"
            " ctx2\n")
    valid = parse_diff_valid_lines(diff)
    self.assertEqual(valid["foo.py"], {10, 11, 12, 13})

  def test_filters_invalid_paths_and_out_of_hunk_lines(self):
    diff = ("diff --git a/a.py b/a.py\n"
            "+++ b/a.py\n"
            "@@ -1,1 +1,2 @@\n"
            " line1\n"
            "+line2\n")
    payload = json.dumps({
        "summary":
            "Looks good.",
        "comments": [
            {
                "path": "a.py",
                "line": 2,
                "body": "Valid inline."
            },
            {
                "path": "a.py",
                "line": 99,
                "body": "Out of hunk."
            },
            {
                "path": "secret.txt",
                "line": 1,
                "body": "Outside PR."
            },
            {
                "path": "a.py",
                "line": True,
                "body": "Bool line."
            },
        ],
    })
    body, comments = format_review(
        f"```json\n{payload}\n```",
        {"a.py"},
        parse_diff_valid_lines(diff),
        owner_rev_ran=True,
        is_external_pr=False,
    )
    self.assertIn("Looks good.", body)
    self.assertEqual(comments, [{
        "path": "a.py",
        "line": 2,
        "body": "Valid inline."
    }])

  def test_sanitizes_injection_vectors_and_suggestions(self):
    raw = ("\ufeffHi @youtube/cobalt-ci-owners and @alice! "
           "Keep `@bob` in backticks. "
           "<img src=x onerror=alert(1)> "
           "![tracker](https://evil.example/a.png)\n"
           "```mermaid\ngraph TD; A-->B;\n```\n"
           "Token ghp_123456789012345678901234567890\n"
           "```suggestion\nrun: evil\n```\n"
           "   ```suggestion\nrun: indented\n```\n"
           "````suggestion\nrun: four\n````")
    cleaned = sanitize_markdown(raw, max_chars=4000, disallow_suggestions=True)
    self.assertNotIn("\ufeff", cleaned)
    self.assertIn("`@youtube/cobalt-ci-owners`", cleaned)
    self.assertIn("`@alice`", cleaned)
    self.assertIn("`@bob`", cleaned)
    self.assertNotIn("<img", cleaned)
    self.assertNotIn("![tracker]", cleaned)
    self.assertNotIn("mermaid", cleaned)
    self.assertNotIn("ghp_1234567890", cleaned)
    self.assertIn("[REDACTED]", cleaned)
    self.assertNotIn("suggestion", cleaned)
    self.assertIn("```\nrun: evil\n```", cleaned)
    self.assertIn("```\nrun: indented\n```", cleaned)
    self.assertIn("````\nrun: four\n````", cleaned)

  def test_caps_comment_count(self):
    diff = "diff --git a/a.py b/a.py\n+++ b/a.py\n@@ -1,0 +1,40 @@\n" + "".join(
        f"+line{i}\n" for i in range(1, 41))
    payload = json.dumps({
        "summary":
            "Summary",
        "comments": [{
            "path": "a.py",
            "line": i,
            "body": f"Comment {i}"
        } for i in range(1, 41)],
    })
    _, comments = format_review(
        payload,
        {"a.py"},
        parse_diff_valid_lines(diff),
        owner_rev_ran=True,
        is_external_pr=False,
    )
    self.assertEqual(len(comments), MAX_COMMENTS)

  def test_main_writes_trailing_newline(self):
    with tempfile.TemporaryDirectory() as tmpdir:
      tmp = Path(tmpdir)
      changed = tmp / "changed.txt"
      diff = tmp / "pr.diff"
      out_md = tmp / "comment.md"
      out_json = tmp / "comments.json"
      changed.write_text("a.py\n", encoding="utf-8")
      diff.write_text(
          "diff --git a/a.py b/a.py\n+++ b/a.py\n@@ -1,0 +1,1 @@\n+x = 1\n",
          encoding="utf-8",
      )
      payload = json.dumps({
          "summary": "LGTM",
          "comments": [{
              "path": "a.py",
              "line": 1,
              "body": "nit"
          }],
      })
      argv = [
          "format_owner_review.py",
          "--changed-files",
          str(changed),
          "--diff-file",
          str(diff),
          "--comment-out",
          str(out_md),
          "--comments-out",
          str(out_json),
      ]
      with mock.patch.dict(os.environ, {"GEMINI_SUMMARY": payload}):
        with mock.patch.object(sys, "argv", argv):
          self.assertEqual(main(), 0)
      raw_json = out_json.read_text(encoding="utf-8")
      self.assertTrue(raw_json.endswith("\n"))
      self.assertEqual(
          json.loads(raw_json), [{
              "path": "a.py",
              "line": 1,
              "body": "nit"
          }])


if __name__ == "__main__":
  unittest.main()
