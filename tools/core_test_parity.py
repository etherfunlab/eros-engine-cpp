#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks that the ported core tests are exactly the upstream core tests.

Upstream names are every `#[test]` function in the `#[cfg(test)]` module of
crates/eros-engine-core/src/<m>.rs at the tag in UPSTREAM, written `m::name`. Ported names are
the tests the Catch2 binary lists in that same shape. Prints `missing:` and `extra:` lines and a
count line; exits 1 on any difference, 2 when a side cannot be read.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

DEFAULT_UPSTREAM_REPO = "https://github.com/etherfunlab/eros-engine.git"
CORE_SRC = Path("crates") / "eros-engine-core" / "src"

# The only names that count, on both sides. Catch2 tests with spaces in the name are extra checks.
NAME = re.compile(r"[a-z_]+::[a-z0-9_]+")

# The test module starts at a top-level `#[cfg(test)] mod x {` and runs to the end of the file.
TEST_MODULE = re.compile(r"^#\[cfg\(test\)\][ \t]*\n[ \t]*mod[ \t]+\w+[ \t]*\{", re.MULTILINE)

# `#[test]`, any further attribute lines, then the function.
TEST_FN = re.compile(
    r"^[ \t]*#\[test\]\s*(?:#\[[^\n]*\n\s*)*(?:async\s+)?fn\s+(\w+)", re.MULTILINE
)


class Failure(Exception):
    pass


def extract_test_fns(source: str) -> list[str]:
    module = TEST_MODULE.search(source)
    if module is None:
        return []
    return TEST_FN.findall(source, module.start())


def upstream_names(src: Path, modules: list[str]) -> set[str]:
    files = sorted(src.glob("*.rs"))
    unknown = sorted(set(modules) - {f.stem for f in files})
    if unknown:
        raise Failure(f"no such upstream module: {', '.join(unknown)}")
    names = set()
    for file in files:
        if modules and file.stem not in modules:
            continue
        for fn in extract_test_fns(file.read_text(encoding="utf-8")):
            name = f"{file.stem}::{fn}"
            if not NAME.fullmatch(name):
                raise Failure(f"upstream test name outside the counted shape: {name}")
            names.add(name)
    return names


def ported_names(tests_bin: str, modules: list[str]) -> set[str]:
    try:
        listing = subprocess.run(
            [tests_bin, "--list-tests", "--verbosity", "quiet"],
            capture_output=True,
            text=True,
            check=False,
        )
    except OSError as err:
        raise Failure(f"cannot run {tests_bin}: {err}") from err
    if listing.returncode != 0:
        raise Failure(f"{tests_bin} --list-tests exited {listing.returncode}: {listing.stderr}")
    names = {line for line in listing.stdout.splitlines() if NAME.fullmatch(line)}
    return {n for n in names if not modules or n.split("::", 1)[0] in modules}


def clone_upstream(into: Path) -> Path:
    """Shallow clone of the upstream repository at the tag named by UPSTREAM."""
    here = Path(__file__).resolve().parent
    top = subprocess.run(
        ["git", "-C", str(here), "rev-parse", "--show-toplevel"],
        capture_output=True,
        text=True,
        check=False,
    )
    if top.returncode != 0:
        raise Failure(f"not inside a git repository: {top.stderr.strip()}")
    tag = (Path(top.stdout.strip()) / "UPSTREAM").read_text(encoding="utf-8").partition("\n")[0]
    tag = tag.strip()
    if not tag:
        raise Failure("UPSTREAM names no tag")
    repo = os.environ.get("EROS_UPSTREAM_REPO", DEFAULT_UPSTREAM_REPO)
    clone = subprocess.run(
        [
            "git",
            "-c",
            "advice.detachedHead=false",
            "clone",
            "-q",
            "--depth",
            "1",
            "--branch",
            tag,
            repo,
            str(into),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    if clone.returncode != 0:
        raise Failure(f"cannot clone {repo} at {tag}: {clone.stderr.strip()}")
    return into


def run(args: argparse.Namespace) -> int:
    with tempfile.TemporaryDirectory() as scratch:
        if args.upstream_dir is not None:
            checkout = Path(args.upstream_dir)
        else:
            checkout = clone_upstream(Path(scratch) / "upstream")
        upstream = upstream_names(checkout / CORE_SRC, args.module)
    ported = ported_names(args.tests_bin, args.module)

    for name in sorted(upstream - ported):
        print(f"missing: {name}")
    for name in sorted(ported - upstream):
        print(f"extra: {name}")
    print(f"parity: {len(upstream)} upstream, {len(ported)} ported")
    return 0 if upstream == ported else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--tests-bin", required=True, help="the Catch2 test binary")
    parser.add_argument(
        "--upstream-dir",
        help="a checkout of eros-engine at the UPSTREAM tag; without it the tag is cloned",
    )
    parser.add_argument(
        "--module",
        action="append",
        default=[],
        help="restrict both sides to this module (repeatable)",
    )
    try:
        return run(parser.parse_args())
    except Failure as err:
        print(f"error: {err}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
