// SPDX-License-Identifier: MIT
//! Asks the crates upstream's `holiday.rs` uses, at the versions upstream locks, for every holiday
//! they know, and writes the C++ server's holiday table, `server/src/prompt/holiday_table.inc`
//! (described in `table.rs`), and the goldens the server is compared against,
//! `server/tests/goldens/holiday/*.jsonl` (described in `golden.rs`).
//!
//!     holiday-golden [--check-twice]
//!
//! `--check-twice` generates everything two times and fails when the two differ.

mod digest;
mod golden;
mod holidays;
mod names;
mod table;

use std::fs;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

const TABLE: &str = "server/src/prompt/holiday_table.inc";
const GOLDENS: &str = "server/tests/goldens/holiday";

/// The files written, by path from the repository root, and their text.
type Output = Vec<(String, String)>;

fn parse_args(args: impl Iterator<Item = String>) -> Result<bool, String> {
    let mut check_twice = false;
    for arg in args {
        match arg.as_str() {
            "--check-twice" => check_twice = true,
            other => return Err(format!("unknown argument {other:?}")),
        }
    }
    Ok(check_twice)
}

fn repository_root() -> Result<PathBuf, String> {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../..")
        .canonicalize()
        .map_err(|e| format!("cannot find the repository root: {e}"))
}

fn generate() -> Result<Output, String> {
    let calendar = holidays::Calendar::load()?;
    let mut output = vec![(TABLE.to_owned(), table::table(&calendar)?)];
    for (name, text) in golden::goldens(&calendar)? {
        output.push((format!("{GOLDENS}/{name}"), text));
    }
    Ok(output)
}

fn run() -> Result<(), String> {
    let check_twice = parse_args(std::env::args().skip(1))?;
    let root = repository_root()?;
    let output = generate()?;
    if check_twice && generate()? != output {
        return Err("two runs differ".to_owned());
    }
    for (name, text) in output {
        let path = root.join(&name);
        if let Some(dir) = path.parent() {
            fs::create_dir_all(dir).map_err(|e| format!("cannot create {}: {e}", dir.display()))?;
        }
        fs::write(&path, &text).map_err(|e| format!("cannot write {}: {e}", path.display()))?;
        println!(
            "{name}: {} lines, {} bytes",
            text.lines().count(),
            text.len()
        );
    }
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(why) => {
            eprintln!("error: {why}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_only_argument_is_check_twice() {
        let args = |list: &[&str]| parse_args(list.iter().map(|a| (*a).to_owned()));
        assert_eq!(args(&[]), Ok(false));
        assert_eq!(args(&["--check-twice"]), Ok(true));
        assert!(args(&["--area"]).is_err());
    }
}
