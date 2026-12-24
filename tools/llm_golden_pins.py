#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks that the golden generators are built from what UPSTREAM pins.

A generator is a directory `tools/<name>-golden` with a Cargo.toml. For each, two things must
hold: every `eros-engine-*` dependency in its Cargo.toml is a git dependency whose tag equals the
tag in UPSTREAM (tools/llm-golden must have `eros-engine-llm`), and every package in its
Cargo.lock other than its own (`<name>-golden` and `<name>-golden-*`) and the `eros-engine-*`
crates is locked by upstream's Cargo.lock at that tag with the same version (upstream may lock
several versions of a package; the generator's must be one of them). Prints a `mismatch:` line per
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
TOOLS = Path("tools")
# The upstream crate a generator must depend on.
REQUIRED_DEPENDENCY = {"llm-golden": "eros-engine-llm"}
UPSTREAM_PREFIX = "eros-engine-"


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


def generators(repo: Path) -> list[Path]:
    """The generator directories, relative to `repo`, by name."""
    return sorted(
        path.relative_to(repo)
        for path in (repo / TOOLS).glob("*-golden")
        if (path / "Cargo.toml").is_file()
    )


def generator_tags(generator: Path, manifest: dict) -> dict[str, str]:
    """Each `eros-engine-*` dependency of the generator -> the tag it pins."""
    tags: dict[str, str] = {}
    for name, dependency in manifest.get("dependencies", {}).items():
        if not name.startswith(UPSTREAM_PREFIX):
            continue
        tag = dependency.get("tag") if isinstance(dependency, dict) else None
        if not isinstance(tag, str):
            raise Failure(f"{(generator / 'Cargo.toml').as_posix()}: {name} pins no tag")
        tags[name] = tag
    required = REQUIRED_DEPENDENCY.get(generator.name)
    if required is not None and required not in tags:
        raise Failure(f"{(generator / 'Cargo.toml').as_posix()} has no {required} dependency")
    return tags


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


def check_generator(
    repo: Path, generator: Path, tag: str, theirs: dict[str, set[str]]
) -> tuple[list[str], int]:
    """The mismatch lines of one generator, and how many of its packages were compared."""
    manifest = read_toml(repo / generator / "Cargo.toml")
    lock_path = generator / "Cargo.lock"
    ours = locked_versions(read_toml(repo / lock_path), lock_path.as_posix())

    problems: list[str] = []
    for name, pinned in generator_tags(generator, manifest).items():
        if pinned != tag:
            problems.append(
                f"mismatch: {(generator / 'Cargo.toml').as_posix()} pins {name} at tag {pinned}, "
                f"UPSTREAM is {tag}"
            )

    checked = 0
    for name in sorted(ours):
        own = name == generator.name or name.startswith(f"{generator.name}-")
        if own or name.startswith(UPSTREAM_PREFIX):
            continue
        for version in sorted(ours[name]):
            checked += 1
            if name not in theirs:
                problems.append(
                    f"mismatch: {lock_path.as_posix()}: {name} {version} is not in upstream's lock"
                )
            elif version not in theirs[name]:
                held = ", ".join(sorted(theirs[name]))
                problems.append(
                    f"mismatch: {lock_path.as_posix()}: {name} {version} is not what upstream "
                    f"locks ({held})"
                )
    return problems, checked


def check(repo: Path, upstream: Path | None) -> tuple[list[str], dict[Path, int]]:
    """The mismatch lines, and per generator how many packages were compared with upstream's."""
    tag = upstream_tag(repo)
    found = generators(repo)
    if not found:
        raise Failure(f"no generator under {repo / TOOLS}")

    with tempfile.TemporaryDirectory() as scratch:
        checkout = upstream if upstream is not None else clone_upstream(tag, Path(scratch) / "up")
        theirs = locked_versions(read_toml(checkout / "Cargo.lock"), "upstream Cargo.lock")

    problems: list[str] = []
    checked: dict[Path, int] = {}
    for generator in found:
        generator_problems, checked[generator] = check_generator(repo, generator, tag, theirs)
        problems.extend(generator_problems)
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
        help="the repository holding UPSTREAM and the generators (default: this one)",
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
    tag = upstream_tag(repo)
    for generator, count in checked.items():
        print(f"pins: {generator.as_posix()}, {count} packages checked against upstream at {tag}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
