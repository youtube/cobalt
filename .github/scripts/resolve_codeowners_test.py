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
"""Unit tests for resolve_codeowners.py."""

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).with_name("resolve_codeowners.py")


class ResolveCodeownersTest(unittest.TestCase):

  def _run(self, codeowners, args, reviewers=None, stdin_text=""):
    tmp = Path(tempfile.mkdtemp())
    self.addCleanup(shutil.rmtree, tmp)
    gh_dir = tmp / ".github"
    gh_dir.mkdir()
    (gh_dir / "CODEOWNERS").write_text(codeowners, encoding="utf-8")
    if reviewers:
      rdir = gh_dir / "reviewers"
      rdir.mkdir()
      for name, content in reviewers.items():
        (rdir / name).write_text(content, encoding="utf-8")
    res = subprocess.run(
        [sys.executable, str(SCRIPT), *args],
        cwd=tmp,
        input=stdin_text,
        capture_output=True,
        text=True,
        check=True,
    )
    return res.stdout.splitlines()

  def test_resolve_codeowners(self):
    tmp = tempfile.mkdtemp()
    self.addCleanup(shutil.rmtree, tmp)
    gh_dir = Path(tmp) / ".github"
    gh_dir.mkdir()
    (gh_dir / "CODEOWNERS").write_text(
        "* @youtube/default-owners\n"
        "/cobalt/ @youtube/cobalt-ci\n"
        "starboard/ @youtube/nplb-filters-owners\n",
        encoding="utf-8",
    )
    res = subprocess.run(
        [sys.executable,
         str(SCRIPT), "cobalt/foo.cc", "starboard/bar.cc"],
        cwd=tmp,
        capture_output=True,
        text=True,
        check=True,
    )
    self.assertEqual(
        res.stdout.splitlines(),
        ["cobalt-ci-reviewer.md", "cobalt-starboard-reviewer.md"],
    )

  def test_repository_owners_suffix(self):
    self.assertEqual(
        self._run(
            "/cobalt/ @youtube/cobalt-ci-repository-owners\n",
            ["cobalt/foo.cc"],
        ),
        ["cobalt-ci-reviewer.md"],
    )

  def test_stdin_input(self):
    self.assertEqual(
        self._run(
            "*.idl @youtube/cobalt-web-api\n",
            [],
            stdin_text="cobalt/dom/window.idl\n",
        ),
        ["cobalt-web-api-reviewer.md"],
    )

  def test_paths_mode(self):
    codeowners = ("/.github/ @youtube/cobalt-ci-owners\n"
                  "/.github/CODEOWNERS @youtube/cobalt-starboard-owners\n")
    reviewers = {
        "cobalt-ci-reviewer.md": ("---\n"
                                  "name: cobalt-ci-reviewer\n"
                                  "paths:\n"
                                  "  - './.github/**'\n"
                                  "codeowner_teams:\n"
                                  "  - '@youtube/cobalt-ci-owners'\n"
                                  "---\n"
                                  "Prompt body.\n"),
    }
    self.assertEqual(
        self._run(
            codeowners,
            ["--paths", ".github/workflows/pull_request.yml"],
            reviewers=reviewers,
        ),
        [".github/reviewers/cobalt-ci-reviewer.md"],
    )
    self.assertEqual(
        self._run(codeowners, ["--paths", ".github/CODEOWNERS"], reviewers),
        [],
    )
    self.assertEqual(
        self._run(codeowners, ["--paths", "cobalt/dom/window.idl"], reviewers),
        [],
    )

  def test_explicit_no_owner_rule(self):
    codeowners = "/starboard/\n"
    reviewers = {
        "cobalt-starboard-reviewer.md":
            ("---\n"
             "name: cobalt-starboard-reviewer\n"
             "paths:\n"
             "  - './starboard/**'\n"
             "  - './cobalt/**'\n"
             "codeowner_teams:\n"
             "  - '@youtube/cobalt-starboard-owners'\n"
             "---\n"
             "Prompt body.\n"),
    }
    self.assertEqual(
        self._run(codeowners, ["--paths", "starboard/foo.cc"], reviewers),
        [],
    )
    self.assertEqual(
        self._run(codeowners, ["--paths", "cobalt/bar.cc"], reviewers),
        [".github/reviewers/cobalt-starboard-reviewer.md"],
    )

  def test_root_anchored_pattern_does_not_match_nested_path(self):
    codeowners = "/cobalt/build/*.py @youtube/cobalt-ci-owners\n"
    self.assertEqual(
        self._run(codeowners, ["cobalt/build/foo.py"]),
        ["cobalt-ci-reviewer.md"],
    )
    self.assertEqual(
        self._run(codeowners, ["third_party/cobalt/build/foo.py"]),
        [],
    )

  def test_single_star_and_double_star_directory_semantics(self):
    codeowners = ("/starboard/\n"
                  "/starboard/*.h @youtube/cobalt-starboard-owners\n"
                  "/cobalt/**/*.mm @youtube/cobalt-tvos\n")
    self.assertEqual(
        self._run(codeowners, ["starboard/foo.h"]),
        ["cobalt-starboard-reviewer.md"],
    )
    self.assertEqual(
        self._run(codeowners, ["starboard/sub/foo.h"]),
        [],
    )
    self.assertEqual(
        self._run(codeowners, ["cobalt/foo.mm"]),
        ["cobalt-tvos-reviewer.md"],
    )


if __name__ == "__main__":
  unittest.main()
