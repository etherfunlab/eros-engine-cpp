#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks that the golden generator is built from what UPSTREAM pins.

Two things must hold: the tag of the `eros-engine-llm` git dependency in
tools/llm-golden/Cargo.toml equals the tag in UPSTREAM, and every package in
tools/llm-golden/Cargo.lock other than `llm-golden` and the `eros-engine-*` workspace crates is
locked by upstream's Cargo.lock at that tag with the same version (upstream may lock several
versions of a package; the generator's must be one of them). Prints a `mismatch:` line per
difference and exits 1 on any; exits 2 when an input cannot be read.
"""

import argparse
import os
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

DEFAULT_UPSTREAM_REPO = "https://github.com/etherfunlab/eros-engine.git"
GENERATOR = Path("tools") / "llm-golden"
EXEMPT_PACKAGES = ("llm-golden",)
EXEMPT_PREFIX = "eros-engine-"


class Failure(Exception):
    pass


def read_toml(path: Path) -> dict:
    try:
        return tomllib.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, tomllib.TOMLDecodeError) as err:
        raise Failure(f"cannot read {path}: {err}") from err


def upstream_tag(repo: Path) -> str:
    try:
        tag = (repo / "UPSTREAM").read_text(encoding="utf-8").partition("\n")[0].strip()
    except (OSError, UnicodeDecodeError) as err:
        raise Failure(f"cannot read {repo / 'UPSTREAM'}: {err}") from err
    if not tag:
        raise Failure("UPSTREAM names no tag")
    return tag


def generator_tag(manifest: dict) -> str:
    dependency = manifest.get("dependencies", {}).get("eros-engine-llm")
    tag = dependency.get("tag") if isinstance(dependency, dict) else None
    if not isinstance(tag, str):
        raise Failure("tools/llm-golden/Cargo.toml has no eros-engine-llm dependency with a tag")
    return tag


def locked_versions(lock: dict, source: str) -> dict[str, set[str]]:
    """Package name -> every version the lock file holds for it."""
    versions: dict[str, set[str]] = {}
    for package in lock.get("package", []):
        try:
            versions.setdefault(package["name"], set()).add(package["version"])
        except (KeyError, TypeError) as err:
            raise Failure(f"{source}: a [[package]] without a name and version") from err
    return versions


def clone_upstream(tag: str, into: Path) -> Path:
    """Shallow clone of the upstream repository at `tag`."""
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


def check(repo: Path, upstream: Path | None) -> tuple[list[str], int]:
    """The mismatch lines, and how many packages were compared with upstream's lock."""
    tag = upstream_tag(repo)
    manifest = read_toml(repo / GENERATOR / "Cargo.toml")
    ours = locked_versions(read_toml(repo / GENERATOR / "Cargo.lock"), "Cargo.lock")

    problems: list[str] = []
    pinned = generator_tag(manifest)
    if pinned != tag:
        problems.append(
            f"mismatch: {(GENERATOR / 'Cargo.toml').as_posix()} pins tag {pinned}, "
            f"UPSTREAM is {tag}"
        )

    with tempfile.TemporaryDirectory() as scratch:
        checkout = upstream if upstream is not None else clone_upstream(tag, Path(scratch) / "up")
        theirs = locked_versions(read_toml(checkout / "Cargo.lock"), "upstream Cargo.lock")

    checked = 0
    for name in sorted(ours):
        if name in EXEMPT_PACKAGES or name.startswith(EXEMPT_PREFIX):
            continue
        for version in sorted(ours[name]):
            checked += 1
            if name not in theirs:
                problems.append(f"mismatch: {name} {version} is not in upstream's lock")
            elif version not in theirs[name]:
                held = ", ".join(sorted(theirs[name]))
                problems.append(
                    f"mismatch: {name} {version} is not what upstream locks ({held})"
                )
    return problems, checked


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument(
        "--upstream-dir",
        help="a checkout of eros-engine at the UPSTREAM tag; without it the tag is cloned",
    )
    parser.add_argument(
        "--repo-root",
        default=str(Path(__file__).resolve().parent.parent),
        help="the repository holding UPSTREAM and tools/llm-golden (default: this one)",
    )
    args = parser.parse_args()
    repo = Path(args.repo_root)
    try:
        problems, checked = check(repo, Path(args.upstream_dir) if args.upstream_dir else None)
    except Failure as err:
        print(f"error: {err}", file=sys.stderr)
        return 2
    for problem in problems:
        print(problem)
    if problems:
        return 1
    print(f"pins: tag {upstream_tag(repo)}, {checked} packages checked against upstream")
    return 0


if __name__ == "__main__":
    sys.exit(main())
