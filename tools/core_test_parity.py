#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks that the ported core tests are exactly the upstream core tests.

Upstream names are every `#[test]` function in the `#[cfg(test)]` modules of
crates/eros-engine-core/src/<m>.rs at the tag in UPSTREAM, written `m::name`. Ported names are
the tests the Catch2 binary lists in that same shape. Prints `missing:` and `extra:` lines and a
count line; exits 1 on any difference, 2 when a side cannot be read or the upstream source is not
understood: no upstream tests at all, a `#[test]` attribute the extraction cannot read, or one
name used twice in a file.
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

# An attribute, `#[...]`, and the white space after it; one level of nested brackets.
ATTRIBUTE = r"#\[(?:[^\[\]]|\[[^\[\]]*\])*\]\s*"

# `#[cfg(test)]`, any further attributes, then `mod name {`: the start of a test module.
TEST_MODULE = re.compile(
    r"#\[\s*cfg\s*\(\s*test\s*\)\s*\]\s*(?:" + ATTRIBUTE + r")*"
    r"(?:pub(?:\([^)]*\))?\s+)?mod\s+\w+\s*\{"
)

TEST_ATTRIBUTE = re.compile(r"#\[\s*test\s*\]")

# `#[test]`, any further attributes, the qualifiers of a function, then `fn name`.
TEST_FN = re.compile(
    r"#\[\s*test\s*\]\s*(?:" + ATTRIBUTE + r")*"
    r"(?:(?:pub(?:\([^)]*\))?|async|const|unsafe)\s+)*fn\s+(?:r#)?(\w+)"
)

# `r"`, `r#"`, `br"`, `cr#"`: the start of a raw string; the group is its `#`s.
RAW_STRING_START = re.compile(r'(?<!\w)(?:br|cr|r)(#*)"')

# A char literal, `'x'` or `'\n'` or `'\u{1F600}'`, as against a lifetime, `'a`.
CHAR_LITERAL = re.compile(r"'(?:[^'\\\n]|\\[^\n]+?)'")


class Failure(Exception):
    pass


def blank_literals(source: str) -> str:
    """`source` with comments and the contents of string and char literals turned into spaces.

    New lines stay, so line structure survives; the quotes of a literal stay, so its place does.
    What is left is code only: attributes, braces, names.
    """
    out = list(source)
    n = len(source)

    def blank(start: int, end: int) -> None:
        for k in range(start, min(end, n)):
            if out[k] != "\n":
                out[k] = " "

    i = 0
    while i < n:
        c = source[i]
        if source.startswith("//", i):
            end = source.find("\n", i)
            end = n if end < 0 else end
            blank(i, end)
            i = end
        elif source.startswith("/*", i):
            depth, j = 1, i + 2
            while j < n and depth:
                if source.startswith("/*", j):
                    depth, j = depth + 1, j + 2
                elif source.startswith("*/", j):
                    depth, j = depth - 1, j + 2
                else:
                    j += 1
            blank(i, j)
            i = j
        elif c == '"':
            j = i + 1
            while j < n and source[j] != '"':
                j += 2 if source[j] == "\\" else 1
            blank(i + 1, j)
            i = min(j + 1, n)
        elif c in "bcr" and (raw := RAW_STRING_START.match(source, i)) is not None:
            close = '"' + raw.group(1)
            end = source.find(close, raw.end())
            end = n if end < 0 else end
            blank(raw.end(), end)
            i = min(end + len(close), n)
        elif c == "'":
            literal = CHAR_LITERAL.match(source, i)
            if literal is None:  # a lifetime or a label
                i += 1
            else:
                blank(i + 1, literal.end() - 1)
                i = literal.end()
        else:
            i += 1
    return "".join(out)


def matching_brace(code: str, open_at: int) -> int:
    """The index just past the brace that closes the one at `open_at`."""
    depth = 0
    for i in range(open_at, len(code)):
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return i + 1
    raise Failure("a test module is never closed")


def extract_test_fns(source: str) -> list[str]:
    """The names of the `#[test]` functions in the test modules of `source`, in order."""
    code = blank_literals(source)
    fns: list[str] = []
    attributes = 0
    at = 0
    while (module := TEST_MODULE.search(code, at)) is not None:
        end = matching_brace(code, module.end() - 1)
        body = code[module.end() : end - 1]
        fns += TEST_FN.findall(body)
        attributes += len(TEST_ATTRIBUTE.findall(body))
        at = end
    if attributes != len(fns):
        raise Failure(
            f"{attributes} `#[test]` attributes in its test modules, but {len(fns)} test "
            "functions read from them"
        )
    return fns


def upstream_names(src: Path, modules: list[str]) -> set[str]:
    if not src.is_dir():
        raise Failure(f"cannot read the upstream sources: {src} is not a directory")
    files = sorted(src.glob("*.rs"))
    unknown = sorted(set(modules) - {f.stem for f in files})
    if unknown:
        raise Failure(f"no such upstream module: {', '.join(unknown)}")
    names: set[str] = set()
    for file in files:
        if modules and file.stem not in modules:
            continue
        try:
            fns = extract_test_fns(file.read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError) as err:
            raise Failure(f"cannot read {file}: {err}") from err
        except Failure as err:
            raise Failure(f"{file.name}: {err}") from err
        for fn in fns:
            name = f"{file.stem}::{fn}"
            if not NAME.fullmatch(name):
                raise Failure(f"upstream test name outside the counted shape: {name}")
            if name in names:
                raise Failure(f"{file.name}: more than one test is named {name}")
            names.add(name)
    if not names:
        raise Failure(f"no upstream tests found in {src}")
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
