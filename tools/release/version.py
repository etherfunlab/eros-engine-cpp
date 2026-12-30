#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks a release tag and prints what the release workflow takes from it.

    tools/release/version.py <tag>

Run in a checkout of the tag that has origin/main. The tag must be the one in UPSTREAM, alone or
followed by `-N` (a fix release) or `-dev.N` (a pre-release), and its commit must be on main.
Prints `version=`, `suffix=` and `moving=` lines, the last the image tag that follows the newest
release; otherwise says why on stderr and exits 1.
"""

import re
import subprocess
import sys
from pathlib import Path

# As cmake/version_suffix.cmake has it.
SUFFIX = r"(-[0-9]+|-dev\.[0-9]+)?"


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    tag = sys.argv[1]
    upstream = Path("UPSTREAM").read_text(encoding="utf-8").strip()
    match = re.fullmatch(re.escape(upstream) + SUFFIX, tag)
    if not match:
        print(f"tag {tag!r} is not {upstream}, {upstream}-N or {upstream}-dev.N", file=sys.stderr)
        return 1
    on_main = subprocess.run(
        ["git", "merge-base", "--is-ancestor", f"refs/tags/{tag}^{{commit}}", "refs/remotes/origin/main"],
        check=False,
    )
    if on_main.returncode != 0:
        print(f"tag {tag} is not on main", file=sys.stderr)
        return 1
    suffix = match[1] or ""
    print(f"version={tag.removeprefix('v')}")
    print(f"suffix={suffix}")
    print(f"moving={'latest-dev' if suffix.startswith('-dev') else 'latest'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
