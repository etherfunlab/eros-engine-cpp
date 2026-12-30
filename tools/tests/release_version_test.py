# SPDX-License-Identifier: MIT
"""Tests tools/release/version.py against a repository with a main and a side branch.

Run: python3 -m unittest tools/tests/release_version_test.py
"""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "tools" / "release" / "version.py"


class ReleaseVersionTest(unittest.TestCase):
    def setUp(self) -> None:
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.checkout = Path(scratch.name)
        self.git("init", "-q")
        (self.checkout / "UPSTREAM").write_text("v9.8.7\n", encoding="utf-8")
        self.git("add", "-A")
        self.git("commit", "-q", "-m", "on main")
        self.git("update-ref", "refs/remotes/origin/main", "HEAD")

    def git(self, *args: str) -> None:
        identity = ["-c", "user.name=test", "-c", "user.email=test@example.invalid"]
        subprocess.run(["git", *identity, *args], cwd=self.checkout, check=True)

    def run_script(self, tag: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, str(SCRIPT), tag], cwd=self.checkout, capture_output=True, text=True, check=False
        )

    def test_allowed_tags(self) -> None:
        for tag, suffix, moving in [
            ("v9.8.7", "", "latest"),
            ("v9.8.7-12", "-12", "latest"),
            ("v9.8.7-dev.3", "-dev.3", "latest-dev"),
        ]:
            with self.subTest(tag):
                self.git("tag", tag)
                got = self.run_script(tag)
                self.assertEqual(got.returncode, 0, got.stderr)
                self.assertEqual(got.stdout, f"version={tag[1:]}\nsuffix={suffix}\nmoving={moving}\n")

    def test_annotated_tag(self) -> None:
        self.git("tag", "-a", "-m", "release", "v9.8.7-1")
        self.assertEqual(self.run_script("v9.8.7-1").returncode, 0)

    def test_other_tags_are_refused(self) -> None:
        for tag in [
            "9.8.7", "v9.8.8", "v9x8.7", "v9.8.70", "v9.8.7-", "v9.8.7-dev", "v9.8.7-dev3", "v9.8.7-rc.1",
            "v9.8.7-1-2", "v9.8.7-1\n", "v9.8.7-\u0661", "v9.8.7-1;id", "",
        ]:
            with self.subTest(tag):
                got = self.run_script(tag)
                self.assertEqual(got.returncode, 1)
                self.assertEqual(got.stdout, "")
                self.assertIn("is not v9.8.7, v9.8.7-N or v9.8.7-dev.N", got.stderr)

    def test_a_tag_off_main_is_refused(self) -> None:
        self.git("commit", "-q", "--allow-empty", "-m", "on a branch")
        self.git("tag", "v9.8.7")
        got = self.run_script("v9.8.7")
        self.assertEqual((got.returncode, got.stdout), (1, ""))
        self.assertIn("not on main", got.stderr)

    def test_configuring_allows_the_same_suffixes(self) -> None:
        cmake = (REPO / "cmake" / "version_suffix.cmake").read_text(encoding="utf-8")
        script = SCRIPT.read_text(encoding="utf-8")
        self.assertIn(r'"^(-[0-9]+|-dev\\.[0-9]+)?$"', cmake)
        self.assertIn(r'r"(-[0-9]+|-dev\.[0-9]+)?"', script)


if __name__ == "__main__":
    unittest.main()
