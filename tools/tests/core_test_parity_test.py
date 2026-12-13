# SPDX-License-Identifier: MIT
"""Tests tools/core_test_parity.py against fake upstream sources and a fake tests binary.

Run: python3 -m unittest tools/tests/core_test_parity_test.py
"""

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "tools" / "core_test_parity.py"


def rust_module(*test_fns: str, plain_fns: tuple[str, ...] = ()) -> str:
    """A fake upstream source: one library fn, then a cfg(test) module holding the given items."""
    body = "".join(f"    {item}\n\n" for item in (*test_fns, *plain_fns))
    return f"pub fn real() {{}}\n\n#[cfg(test)]\nmod tests {{\n    use super::*;\n\n{body}}}\n"


def rust_test(name: str, attrs: tuple[str, ...] = ()) -> str:
    lines = ["#[test]", *attrs, f"fn {name}() {{}}"]
    return "\n    ".join(lines)


class ParityTest(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.upstream = self.root / "upstream"
        self.src = self.upstream / "crates" / "eros-engine-core" / "src"
        self.src.mkdir(parents=True)

    def write_upstream(self, module: str, text: str) -> None:
        (self.src / f"{module}.rs").write_text(text, encoding="utf-8")

    def make_bin(self, names: list[str], status: int = 0) -> Path:
        """A shell script that behaves like `eros_core_tests --list-tests --verbosity quiet`."""
        path = self.root / "fake_tests"
        listing = "\n".join(names)
        path.write_text(
            "#!/bin/sh\n"
            '[ "$*" = "--list-tests --verbosity quiet" ] || { echo "unexpected: $*" >&2; exit 2; }\n'
            f"cat <<'EOF'\n{listing}\nEOF\n"
            f"exit {status}\n",
            encoding="utf-8",
        )
        path.chmod(0o755)
        return path

    def run_parity(
        self, names: list[str], *args: str, status: int = 0, use_upstream_dir: bool = True
    ) -> subprocess.CompletedProcess[str]:
        cmd = [sys.executable, str(SCRIPT), "--tests-bin", str(self.make_bin(names, status))]
        if use_upstream_dir:
            cmd += ["--upstream-dir", str(self.upstream)]
        return subprocess.run(cmd + list(args), capture_output=True, text=True, check=False)

    def test_equal_sets_pass(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x"), rust_test("y")))
        result = self.run_parity(["a::x", "a::y", "support::a spaced name"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "parity: 2 upstream, 2 ported\n")

    def test_attribute_between_test_and_fn(self) -> None:
        self.write_upstream(
            "a",
            rust_module(
                rust_test("x"),
                rust_test("y", ("#[allow(clippy::x)]",)),
                rust_test("z", ("#[allow(clippy::x)] // trailing note", "#[ignore]")),
            ),
        )
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(
            result.stdout, "missing: a::y\nmissing: a::z\nparity: 3 upstream, 1 ported\n"
        )

    def test_comment_between_test_and_fn(self) -> None:
        self.write_upstream(
            "a",
            rust_module(
                rust_test("x"),
                "#[test] // regression\n    fn y() {}",
                "#[test] /* a /* nested */ note */ fn z() {}",
                "#[test]\n    // a note on its own line\n    fn w() {}",
            ),
        )
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(
            result.stdout,
            "missing: a::w\nmissing: a::y\nmissing: a::z\nparity: 4 upstream, 1 ported\n",
        )

    def test_test_module_on_one_line(self) -> None:
        self.write_upstream("a", "#[cfg(test)] mod tests { #[test] fn x() {} #[test] fn y() {} }\n")
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, "missing: a::y\nparity: 2 upstream, 1 ported\n")

    def test_attributes_between_cfg_test_and_mod(self) -> None:
        for header in (
            "#[cfg(test)]\n#[allow(unused_imports)]\nmod tests {",
            "#[cfg(test)] #[allow(unused_imports)] #[rustfmt::skip] pub(crate) mod tests {",
            "#[allow(dead_code)]\n#[cfg( test )]\nmod tests {",
        ):
            with self.subTest(header=header):
                self.write_upstream("a", f"{header}\n    #[test]\n    fn x() {{}}\n}}\n")
                result = self.run_parity(["a::other"])
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(
                    result.stdout, "missing: a::x\nextra: a::other\nparity: 1 upstream, 1 ported\n"
                )

    def test_two_test_modules_in_one_file(self) -> None:
        text = (
            "#[cfg(test)]\nmod one {\n    #[test]\n    fn x() {}\n}\n\n"
            "fn between() {}\n#[test]\nfn stray() {}\n\n"
            "#[cfg(test)]\nmod two {\n    #[test]\n    fn y() {}\n}\n"
        )
        self.write_upstream("a", text)
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, "missing: a::y\nparity: 2 upstream, 1 ported\n")

    def test_comments_strings_and_chars_hold_no_tests(self) -> None:
        text = (
            "#[cfg(test)]\nmod tests {\n"
            "    // #[test] fn commented() {\n"
            "    /* #[test] fn blocked() {} */\n"
            '    const S: &str = "#[test] fn quoted() { \\" } ";\n'
            '    const R: &str = r#"#[test] fn raw() { "# ;\n'
            "    const C: [char; 3] = ['{', '\"', '\\''];\n"
            "    fn borrow<'a>(x: &'a str) -> &'a str { x }\n"
            "    #[test]\n    fn x() {}\n}\n"
        )
        self.write_upstream("a", text)
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "parity: 1 upstream, 1 ported\n")

    def test_test_attribute_the_extraction_cannot_read_is_an_error(self) -> None:
        self.write_upstream(
            "a", rust_module(rust_test("x"), '#[test]\n    extern "C" fn odd() {}')
        )
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertIn("a.rs", result.stderr)

    def test_same_name_in_two_nested_modules_is_an_error(self) -> None:
        text = (
            "#[cfg(test)]\nmod tests {\n"
            "    mod one {\n        #[test]\n        fn x() {}\n    }\n"
            "    mod two {\n        #[test]\n        fn x() {}\n    }\n}\n"
        )
        self.write_upstream("a", text)
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertIn("a.rs", result.stderr)
        self.assertIn("a::x", result.stderr)

    def test_unbalanced_test_module_is_an_error(self) -> None:
        self.write_upstream("a", "#[cfg(test)]\nmod tests {\n    #[test]\n    fn x() {}\n")
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 2)
        self.assertIn("a.rs", result.stderr)

    def test_missing_upstream_dir_is_an_error(self) -> None:
        for names in ([], ["support::a spaced name"], ["a::x"]):
            with self.subTest(names=names):
                result = self.run_parity(names, "--upstream-dir", str(self.root / "nosuch"))
                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, "")
                self.assertIn("nosuch", result.stderr)

    def test_unreadable_upstream_source_is_an_error(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x")))
        (self.src / "b.rs").write_bytes(b"\xff\xfe not utf-8")
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertIn("b.rs", result.stderr)

    def test_no_upstream_tests_is_an_error(self) -> None:
        self.write_upstream("a", "pub fn real() {}\n")
        for names in ([], ["support::a spaced name"]):
            with self.subTest(names=names):
                result = self.run_parity(names)
                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, "")
                self.assertIn("no upstream tests", result.stderr)

    def test_module_without_upstream_tests_is_an_error(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x")))
        self.write_upstream("b", "pub fn real() {}\n")
        result = self.run_parity(["a::x"], "--module", "b")
        self.assertEqual(result.returncode, 2)
        self.assertIn("no upstream tests", result.stderr)

    def test_non_test_fn_ignored(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x"), plain_fns=("fn helper() {}",)))
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "parity: 1 upstream, 1 ported\n")

    def test_test_fn_outside_the_test_module_ignored(self) -> None:
        text = "#[test]\nfn stray() {}\n\n" + rust_module(rust_test("x"))
        self.write_upstream("a", text)
        result = self.run_parity(["a::x"])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "parity: 1 upstream, 1 ported\n")

    def test_missing_and_extra_reported(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x"), rust_test("y")))
        result = self.run_parity(["a::x", "a::w"])
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(
            result.stdout, "missing: a::y\nextra: a::w\nparity: 2 upstream, 2 ported\n"
        )

    def test_names_that_do_not_match_the_shape_are_ignored_in_the_binary(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x")))
        result = self.run_parity(["a::x", "a::X upper", "a::has space", "A::x", "a::x::y", ""])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "parity: 1 upstream, 1 ported\n")

    def test_upstream_name_outside_the_shape_is_an_error(self) -> None:
        self.write_upstream("a", rust_module(rust_test("Shouty")))
        result = self.run_parity([])
        self.assertEqual(result.returncode, 2)
        self.assertIn("a::Shouty", result.stderr)

    def test_module_filter(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x")))
        self.write_upstream("b", rust_module(rust_test("y"), rust_test("z")))
        result = self.run_parity(["a::x", "b::y", "c::w"], "--module", "a")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, "parity: 1 upstream, 1 ported\n")

    def test_module_filter_repeats_and_still_reports(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x")))
        self.write_upstream("b", rust_module(rust_test("y")))
        self.write_upstream("c", rust_module(rust_test("z")))
        result = self.run_parity(["a::x", "c::stray"], "--module", "a", "--module", "c")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(
            result.stdout, "missing: c::z\nextra: c::stray\nparity: 2 upstream, 2 ported\n"
        )

    def test_unknown_module_is_an_error(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x")))
        result = self.run_parity(["a::x"], "--module", "nosuch")
        self.assertEqual(result.returncode, 2)
        self.assertIn("nosuch", result.stderr)

    def test_failing_tests_binary_is_an_error(self) -> None:
        self.write_upstream("a", rust_module(rust_test("x")))
        result = self.run_parity(["a::x"], status=3)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")

    def test_clone_fallback_reads_the_tag_from_upstream_file(self) -> None:
        tag = (REPO / "UPSTREAM").read_text(encoding="utf-8").splitlines()[0].strip()
        self.write_upstream("a", rust_module(rust_test("x"), rust_test("y")))

        def git(*args: str) -> None:
            subprocess.run(
                ["git", "-c", "user.name=test", "-c", "user.email=test@example.invalid", *args],
                cwd=self.upstream,
                check=True,
                capture_output=True,
            )

        git("init", "-q")
        git("add", "-A")
        git("commit", "-q", "-m", "fixture")
        git("tag", tag)

        env = dict(os.environ, EROS_UPSTREAM_REPO=self.upstream.as_uri())
        cmd = [sys.executable, str(SCRIPT), "--tests-bin", str(self.make_bin(["a::x"]))]
        result = subprocess.run(cmd, capture_output=True, text=True, check=False, env=env)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, "missing: a::y\nparity: 2 upstream, 1 ported\n")


if __name__ == "__main__":
    unittest.main()
