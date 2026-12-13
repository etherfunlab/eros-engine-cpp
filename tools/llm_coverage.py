#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks that the llm port and its golden cases cover every public item and test of upstream.

For each module `crates/eros-engine-llm/src/<m>.rs` at the tag in UPSTREAM (every module but
`lib`, or the ones named with `--module`), and with every `#[cfg(test)]` item left out, the
script collects:

- the public items: `pub fn` (also `async`, `const`, `unsafe`), `pub const`, `pub struct`,
  `pub enum`, and the `pub fn` and `pub const` of inherent `impl` blocks, named `Type::method`;
- the tests: every `#[test]` and `#[tokio::test]` function, named `<m>::<test>`.

It prints a line per gap and exits 1 when there is any:

    missing name: <item>         the identifier is not a whole word in llm/include/eros/llm/*.hpp
                                 (`Type::new` is a constructor, so `Type` is the identifier)
    missing case: <m>.<item>     no case names the item; a fn, const or method needs one, a
                                 struct or enum does not
    missing test: <m>::<test>    no case lists the test in `from_test` and `unmined.txt` does not

A case names an item through its `op` or an entry of `covers`, written `<m>.<item>`; an entry
without a module (`<item>`) belongs to the module of the case's own `op`. `unmined.txt` holds one
`<m>::<test> <reason>` per line; blank lines and lines starting with `#` are ignored. A last line
`coverage: <items> items, <tests> tests, <missing> missing` closes the report. Exits 2 when an input
cannot be read or the upstream source is not understood.
"""

import argparse
import json
import re
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

from core_test_parity import (
    ATTRIBUTE,
    TEST_MODULE,
    Failure,
    blank_literals,
    clone_upstream,
    matching_brace,
)

LLM_SRC = Path("crates") / "eros-engine-llm" / "src"
INCLUDE = Path("llm") / "include" / "eros" / "llm"
CASES = Path("llm") / "tests" / "cases"
UNMINED = "unmined.txt"

# `#[test]`, `#[tokio::test]` and `#[tokio::test(start_paused = true)]`.
TEST_ATTRIBUTE = re.compile(r"#\[\s*(?:tokio\s*::\s*)?test\s*(?:\((?:[^()]|\([^()]*\))*\))?\s*\]")

# A test attribute, any further attributes, the qualifiers of a function, then `fn name`.
TEST_FN = re.compile(
    TEST_ATTRIBUTE.pattern + r"\s*(?:" + ATTRIBUTE + r")*"
    r"(?:(?:pub(?:\([^)]*\))?|async|const|unsafe)\s+)*fn\s+(?:r#)?(\w+)"
)

ATTRIBUTES = re.compile(r"(?:" + ATTRIBUTE + r")*")
CFG_TEST = re.compile(r"#\[\s*cfg\s*\(\s*test\s*\)\s*\]\s*")

# The tokens the item walk reads: braces, an `impl` keyword, and a public item.
TOKEN = re.compile(
    r"[{}]"
    r"|(?P<impl>\bimpl\b)"
    r"|\bpub\s+(?:(?:const|async|unsafe)\s+)*fn\s+(?:r#)?(?P<fn>\w+)"
    r"|\bpub\s+const\s+(?P<const>\w+)\s*:"
    r"|\bpub\s+(?:struct|enum)\s+(?P<type>\w+)"
)


@dataclass(frozen=True)
class Item:
    display: str  # `name` or `Type::method`
    word: str  # the identifier the headers must hold
    needs_case: bool


def extract_tests(source: str) -> list[str]:
    """The names of the `#[test]` and `#[tokio::test]` functions in the test modules of `source`."""
    code = blank_literals(source)
    names: list[str] = []
    attributes = 0
    at = 0
    while (module := TEST_MODULE.search(code, at)) is not None:
        end = matching_brace(code, module.end() - 1)
        body = code[module.end() : end - 1]
        names += TEST_FN.findall(body)
        attributes += len(TEST_ATTRIBUTE.findall(body))
        at = end
    if attributes != len(names):
        raise Failure(
            f"{attributes} test attributes in its test modules, but {len(names)} test "
            "functions read from them"
        )
    return names


def item_end(code: str, start: int) -> int:
    """The index just past the item that begins at `start`: its `;`, or its braced body."""
    nesting = 0
    for i in range(start, len(code)):
        c = code[i]
        if c in "([":
            nesting += 1
        elif c in ")]":
            nesting -= 1
        elif nesting == 0 and c == ";":
            return i + 1
        elif nesting == 0 and c == "{":
            return matching_brace(code, i)
    raise Failure("an item under `#[cfg(test)]` never ends")


def strip_cfg_test(code: str) -> str:
    """`code` with every item under `#[cfg(test)]` turned into spaces (new lines stay)."""
    out = list(code)
    at = 0
    while (cfg := CFG_TEST.search(code, at)) is not None:
        attributes = ATTRIBUTES.match(code, cfg.end())
        end = item_end(code, attributes.end() if attributes else cfg.end())
        for k in range(cfg.start(), end):
            if out[k] != "\n":
                out[k] = " "
        at = end
    return "".join(out)


def impl_context(code: str, keyword: re.Match[str]) -> tuple[int, str | None]:
    """The position of the `{` that opens the `impl` at `keyword`, and the type it implements
    when it is an inherent impl (`None` for `impl Trait for Type`)."""
    brace = code.find("{", keyword.end())
    if brace < 0:
        raise Failure("an `impl` block never opens")
    header = re.split(r"\bwhere\b", code[keyword.end() : brace])[0].strip()
    if header.startswith("<"):  # the impl's own generics
        depth = 0
        for i, c in enumerate(header):
            depth += (c == "<") - (c == ">")
            if depth == 0:
                header = header[i + 1 :].strip()
                break
    if re.search(r"\bfor\b", header):
        return brace, None
    path = re.match(r"[\w:]+", header)
    return brace, path.group().rsplit("::", 1)[-1] if path else None


def after_statement(code: str, at: int) -> bool:
    """Whether the text before `at` ends a statement, so a keyword at `at` starts an item."""
    before = code[:at].rstrip()
    return not before or before[-1] in "};]"


def public_items(source: str) -> list[Item]:
    """The public items of a module's non-test code, in source order."""
    code = strip_cfg_test(blank_literals(source))
    items: list[Item] = []
    seen: set[str] = set()
    contexts: list[str | None] = []  # per open brace: the type of an inherent impl, or None
    impl_braces: dict[int, str | None] = {}

    def add(item: Item) -> None:
        if item.display not in seen:
            seen.add(item.display)
            items.append(item)

    for token in TOKEN.finditer(code):
        text = token.group()
        if text == "{":
            contexts.append(impl_braces.get(token.start()))
        elif text == "}":
            if not contexts:
                raise Failure("a `}` closes nothing")
            contexts.pop()
        elif token.group("impl"):
            if not contexts and after_statement(code, token.start()):
                brace, kind = impl_context(code, token)
                impl_braces[brace] = kind
        elif not contexts:
            if token.group("fn"):
                add(Item(token.group("fn"), token.group("fn"), True))
            elif token.group("const"):
                add(Item(token.group("const"), token.group("const"), True))
            else:
                add(Item(token.group("type"), token.group("type"), False))
        elif len(contexts) == 1 and contexts[0] is not None:
            name = token.group("fn") or token.group("const")
            if name:
                word = contexts[0] if name == "new" else name
                add(Item(f"{contexts[0]}::{name}", word, True))
    return items


def read_text(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as err:
        raise Failure(f"cannot read {path}: {err}") from err


def read_cases(cases_dir: Path) -> tuple[set[str], set[str]]:
    """The names the cases give to upstream items, and the tests they were mined from."""
    named: set[str] = set()
    mined: set[str] = set()
    for path in sorted(cases_dir.glob("*.jsonl")):
        # Only `\n` ends a line: a case may hold U+2028 or U+0085 unescaped in a string.
        for number, line in enumerate(read_text(path).split("\n"), start=1):
            if not line.strip():
                continue
            try:
                case = json.loads(line)
                op = case["op"]
                covers = case.get("covers") or []
                from_test = case.get("from_test") or []
            except (ValueError, KeyError, TypeError) as err:
                raise Failure(f"{path}:{number}: not a case: {err!r}") from err
            module = op.split(".", 1)[0]
            named.add(op)
            for entry in covers:
                named.update((entry, f"{module}.{entry}"))
            mined.update([from_test] if isinstance(from_test, str) else from_test)
    return named, mined


def read_unmined(cases_dir: Path) -> set[str]:
    path = cases_dir / UNMINED
    if not path.exists():
        return set()
    lines = (line.strip() for line in read_text(path).split("\n"))
    return {line.split()[0] for line in lines if line and not line.startswith("#")}


def modules_to_check(src: Path, wanted: list[str]) -> list[Path]:
    if not src.is_dir():
        raise Failure(f"cannot read the upstream sources: {src} is not a directory")
    files = {f.stem: f for f in sorted(src.glob("*.rs"))}
    unknown = sorted(set(wanted) - set(files))
    if unknown:
        raise Failure(f"no such upstream module: {', '.join(unknown)}")
    return [files[m] for m in (wanted or files) if m != "lib"]


def check(upstream: Path, repo: Path, wanted: list[str]) -> tuple[list[str], int, int]:
    """The lines of the report, and the number of items and tests looked at."""
    headers = "\n".join(read_text(p) for p in sorted((repo / INCLUDE).glob("*.hpp")))
    named, mined = read_cases(repo / CASES)
    unmined = read_unmined(repo / CASES)

    lines: list[str] = []
    items_seen = tests_seen = 0
    for file in modules_to_check(upstream / LLM_SRC, wanted):
        module = file.stem
        try:
            source = read_text(file)
            items = public_items(source)
            tests = extract_tests(source)
        except Failure as err:
            raise Failure(f"{file.name}: {err}") from err
        if len(set(tests)) != len(tests):
            raise Failure(f"{file.name}: more than one test has the same name")
        items_seen += len(items)
        tests_seen += len(tests)
        lines += [
            f"missing name: {item.display}"
            for item in items
            if not re.search(rf"\b{re.escape(item.word)}\b", headers)
        ]
        lines += [
            f"missing case: {module}.{item.display}"
            for item in items
            if item.needs_case and f"{module}.{item.display}" not in named
        ]
        lines += [
            f"missing test: {module}::{test}"
            for test in tests
            if f"{module}::{test}" not in mined and f"{module}::{test}" not in unmined
        ]
    return lines, items_seen, tests_seen


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument(
        "--upstream-dir",
        help="a checkout of eros-engine at the UPSTREAM tag; without it the tag is cloned",
    )
    parser.add_argument(
        "--module",
        action="append",
        default=[],
        help="check only this upstream module (repeatable); default every module but lib",
    )
    parser.add_argument(
        "--repo-dir",
        default=str(Path(__file__).resolve().parents[1]),
        help="the repository holding the headers and the cases; default this one",
    )
    args = parser.parse_args()
    try:
        with tempfile.TemporaryDirectory() as scratch:
            if args.upstream_dir is not None:
                upstream = Path(args.upstream_dir)
            else:
                upstream = clone_upstream(Path(scratch) / "upstream")
            lines, items, tests = check(upstream, Path(args.repo_dir), args.module)
    except Failure as err:
        print(f"error: {err}", file=sys.stderr)
        return 2
    for line in lines:
        print(line)
    print(f"coverage: {items} items, {tests} tests, {len(lines)} missing")
    return 1 if lines else 0


if __name__ == "__main__":
    sys.exit(main())
