# SPDX-License-Identifier: MIT
"""Tests tools/llm_coverage.py against a fake upstream tree, fake headers and fake case files.

Run: python3 -m unittest tools/tests/llm_coverage_test.py
"""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "tools" / "llm_coverage.py"

# One module with every kind of item the script collects, and several it must leave out.
MODULE = """\
//! Docs with a `pub fn in_docs` and a brace {.
use std::fmt;

pub const LIMIT: usize = 1 << 20;
pub(crate) const HIDDEN: usize = 3;
const PRIVATE: usize = 4;
pub static NOT_A_CONST: &str = "static";

pub struct Client {
    pub field: u8,
}

pub struct Wrapper(pub u8);

pub enum Kind {
    A,
    B,
}

pub(crate) struct Internal;

pub fn free_fn() {}

pub async fn free_async() {}

pub const fn const_fn() {}

pub(crate) fn crate_fn() {}

fn private_fn() {}

const TEXT: &str = "pub fn in_a_string() { }";

impl<'a> Client {
    pub fn new() -> Self {
        Client { field: 0 }
    }

    pub async fn send(&self) {}

    pub(crate) fn internal(&self) {}

    fn helper(&self) {}

    pub fn after_closure(&self) {
        let _f = |x: u8| { x };
        let _g = r#"}"#;
    }
}

impl fmt::Display for Client {
    pub fn fmt(&self) {}
}

impl Default for Client {
    fn default() -> Self {
        Self::new()
    }
}

pub fn returns_impl() -> impl Iterator<Item = u8> {
    std::iter::empty()
}

#[cfg(test)]
mod tests {
    pub fn only_in_tests() {}

    #[test]
    fn first_test() {}
}
"""

ITEMS = [
    "LIMIT",
    "Client",
    "Wrapper",
    "Kind",
    "free_fn",
    "free_async",
    "const_fn",
    "Client::new",
    "Client::send",
    "Client::after_closure",
    "returns_impl",
]


def rust_tests(*attributes_and_names: tuple[str, str]) -> str:
    body = "".join(f"    {attr}\n    fn {name}() {{}}\n\n" for attr, name in attributes_and_names)
    return f"#[cfg(test)]\nmod tests {{\n    use super::*;\n\n{body}}}\n"


class CoverageTest(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.upstream = self.root / "upstream"
        self.src = self.upstream / "crates" / "eros-engine-llm" / "src"
        self.src.mkdir(parents=True)
        self.repo = self.root / "repo"
        self.include = self.repo / "llm" / "include" / "eros" / "llm"
        self.cases = self.repo / "llm" / "tests" / "cases"
        self.include.mkdir(parents=True)
        self.cases.mkdir(parents=True)
        (self.cases / "unmined.txt").write_text("", encoding="utf-8")

    def write_upstream(self, module: str, text: str) -> None:
        (self.src / f"{module}.rs").write_text(text, encoding="utf-8")

    def write_header(self, name: str, text: str) -> None:
        (self.include / name).write_text(text, encoding="utf-8")

    def write_cases(self, area: str, *cases: dict) -> None:
        text = "".join(json.dumps(case) + "\n" for case in cases)
        (self.cases / f"{area}.jsonl").write_text(text, encoding="utf-8")

    def write_unmined(self, text: str) -> None:
        (self.cases / "unmined.txt").write_text(text, encoding="utf-8")

    def run_coverage(self, *args: str) -> subprocess.CompletedProcess[str]:
        cmd = [
            sys.executable,
            str(SCRIPT),
            "--upstream-dir",
            str(self.upstream),
            "--repo-dir",
            str(self.repo),
        ]
        return subprocess.run(cmd + list(args), capture_output=True, text=True, check=False)

    def missing(self, result: subprocess.CompletedProcess[str], kind: str) -> list[str]:
        prefix = f"missing {kind}: "
        return [
            line[len(prefix) :] for line in result.stdout.splitlines() if line.startswith(prefix)
        ]

    def test_pub_items_and_methods_collected(self) -> None:
        self.write_upstream("m", MODULE)
        result = self.run_coverage("--module", "m")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(self.missing(result, "name"), ITEMS)
        # Every item needs a case, types included.
        self.assertEqual(self.missing(result, "case"), [f"m.{item}" for item in ITEMS])
        self.assertEqual(self.missing(result, "test"), ["m::first_test"])

    def test_cfg_test_impl_skipped(self) -> None:
        self.write_upstream(
            "m",
            "pub struct Router;\n\n"
            "impl Router {\n    pub fn real(&self) {}\n}\n\n"
            "#[cfg(test)]\n#[allow(dead_code)]\nimpl Router {\n"
            "    pub fn read_url(&self) -> Option<&str> {\n        None\n    }\n}\n\n"
            "#[cfg(test)]\nfn helper_in_tests(x: [u8; 4]) -> u8 {\n    x[0]\n}\n\n"
            "#[cfg(test)]\nmod tests {\n    #[test]\n    fn t() {}\n}\n\n"
            "pub fn last() {}\n",
        )
        result = self.run_coverage("--module", "m")
        self.assertEqual(self.missing(result, "name"), ["Router", "Router::real", "last"])

    def test_tokio_test_counts(self) -> None:
        self.write_upstream(
            "m",
            "pub fn real() {}\n\n"
            + rust_tests(
                ("#[test]", "plain"),
                ("#[tokio::test]", "async_one"),
                ("#[tokio::test(start_paused = true)]", "paused"),
                ('#[tokio::test(flavor = "multi_thread", worker_threads = 2)]', "threaded"),
            ),
        )
        result = self.run_coverage("--module", "m")
        self.assertEqual(
            self.missing(result, "test"),
            ["m::plain", "m::async_one", "m::paused", "m::threaded"],
        )

    def test_unmined_entry_satisfies(self) -> None:
        self.write_upstream(
            "m",
            "pub fn real() {}\n\n" + rust_tests(("#[test]", "mined"), ("#[test]", "skipped")),
        )
        self.write_unmined("m::skipped the input is a live socket\n\n# a comment\n")
        self.write_cases("m", {"id": "a", "op": "m.real", "input": 1, "from_test": "m::mined"})
        self.write_header("m.hpp", "void real();\n")
        result = self.run_coverage("--module", "m")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout, "coverage: 1 items, 2 tests, 0 missing\n")

    def test_missing_case_and_test_reported(self) -> None:
        self.write_upstream(
            "m",
            "pub const A: u8 = 1;\npub const B: u8 = 2;\npub fn f() {}\npub fn g() {}\n\n"
            + rust_tests(("#[test]", "one"), ("#[test]", "two"), ("#[test]", "three")),
        )
        self.write_header("m.hpp", "inline constexpr int A = 1; inline constexpr int B = 2;\n")
        self.write_header("n.hpp", "void f(); void gg();\n")
        self.write_cases(
            "m",
            {"id": "c1", "op": "m.f", "input": 1, "from_test": ["m::one", "other::x"]},
            {"id": "c2", "op": "m.constants", "input": 1, "covers": ["m.A"], "from_test": "m::two"},
            {"id": "c3", "op": "other.g", "input": 1, "covers": ["B", "m.g"]},
        )
        result = self.run_coverage("--module", "m")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(self.missing(result, "name"), ["g"])
        # `m.g` is named by `covers` in full; bare `B` counts only for a case of module m.
        self.assertEqual(self.missing(result, "case"), ["m.B"])
        self.assertEqual(self.missing(result, "test"), ["m::three"])
        self.assertEqual(result.stdout.splitlines()[-1], "coverage: 4 items, 3 tests, 3 missing")

    def test_struct_and_enum_need_a_covering_case(self) -> None:
        self.write_upstream("m", "pub struct Resolved {\n    pub a: u8,\n}\n\npub enum Kind {\n    A,\n}\n")
        self.write_header("m.hpp", "struct Resolved {}; enum class Kind {};\n")
        self.write_cases("m", {"id": "c1", "op": "m.resolve", "input": 1})
        result = self.run_coverage("--module", "m")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(self.missing(result, "name"), [])
        self.assertEqual(self.missing(result, "case"), ["m.Resolved", "m.Kind"])

        self.write_cases(
            "m",
            {"id": "c1", "op": "m.resolve", "input": 1, "covers": ["m.Resolved", "Kind"]},
        )
        result = self.run_coverage("--module", "m")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout, "coverage: 2 items, 0 tests, 0 missing\n")

    def test_a_case_may_hold_a_unicode_line_separator(self) -> None:
        self.write_upstream("m", "pub fn real() {}\n")
        (self.cases / "m.jsonl").write_text(
            json.dumps({"id": "a", "op": "m.real", "input": "x\u2028y\u0085z"}, ensure_ascii=False)
            + "\n",
            encoding="utf-8",
        )
        result = self.run_coverage("--module", "m")
        self.assertEqual(self.missing(result, "case"), [])
        self.assertEqual(result.returncode, 1)  # only the header is missing
        self.assertEqual(self.missing(result, "name"), ["real"])

    def test_name_is_a_whole_word(self) -> None:
        self.write_upstream("m", "pub fn send() {}\n\n" + rust_tests(("#[test]", "t")))
        self.write_header("m.hpp", "void sender(); void resend(); void send_all();\n")
        result = self.run_coverage("--module", "m")
        self.assertEqual(self.missing(result, "name"), ["send"])
        self.write_header("m.hpp", "void sender(); void send();\n")
        result = self.run_coverage("--module", "m")
        self.assertEqual(self.missing(result, "name"), [])

    def test_module_filter(self) -> None:
        self.write_upstream("a", "pub fn in_a() {}\n\n" + rust_tests(("#[test]", "ta")))
        self.write_upstream("b", "pub fn in_b() {}\n\n" + rust_tests(("#[test]", "tb")))
        self.write_upstream("lib", "pub mod a;\npub mod b;\npub use a::in_a;\n")
        only_a = self.run_coverage("--module", "a")
        self.assertEqual(self.missing(only_a, "name"), ["in_a"])
        self.assertEqual(self.missing(only_a, "test"), ["a::ta"])
        both = self.run_coverage()
        self.assertEqual(self.missing(both, "name"), ["in_a", "in_b"])
        self.assertEqual(self.missing(both, "test"), ["a::ta", "b::tb"])
        self.assertEqual(both.stdout.splitlines()[-1], "coverage: 2 items, 2 tests, 6 missing")

    def test_unknown_module_and_unreadable_inputs_are_errors(self) -> None:
        self.write_upstream("a", "pub fn in_a() {}\n")
        result = self.run_coverage("--module", "nosuch")
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertIn("nosuch", result.stderr)

        (self.cases / "bad.jsonl").write_text('{"id": "a"\n', encoding="utf-8")
        result = self.run_coverage("--module", "a")
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertIn("bad.jsonl:1", result.stderr)

    def test_unbalanced_test_module_is_an_error(self) -> None:
        self.write_upstream("a", "#[cfg(test)]\nmod tests {\n    #[test]\n    fn x() {}\n")
        result = self.run_coverage("--module", "a")
        self.assertEqual(result.returncode, 2)
        self.assertIn("a.rs", result.stderr)


if __name__ == "__main__":
    unittest.main()
