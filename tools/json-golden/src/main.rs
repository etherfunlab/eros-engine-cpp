// SPDX-License-Identifier: MIT
//! Runs serde_json 1.0.151, serde 1.0.229, serde_path_to_error 0.1.20, axum 0.8.9, uuid 1.26.1,
//! chrono 0.4.45, base64 0.22.1 and aes-gcm 0.10.3, at the versions upstream locks, over the cases
//! in this crate and writes one golden file per area to `core/tests/goldens/json/<area>.jsonl`,
//! which the C++ core reader and writer, its timestamp parsers and base64, and the server's
//! rejections, query reader and sealed cards are compared against. `char.alphanumeric` is the toolchain's own `char`
//! class behind core's `is_alphanumeric`.
//!
//!     json-golden [--area <a>]... [--check-twice]
//!
//! Without `--area` every area is written. `--check-twice` generates each area two times and
//! fails when the two differ. Each area's file format is described in its module.

mod aes_gcm_open;
mod base64_codec;
mod char_class;
mod digest;
mod plain;
mod query;
mod read_typed;
mod read_value;
mod time_parse;
mod uuid_parse;
mod write;

use std::fs;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

type Generate = fn() -> Result<String, String>;

const AREAS: [(&str, Generate); 12] = [
    ("read.value", read_value::golden),
    ("read.typed", read_typed::golden),
    ("write.float", write::float_golden),
    ("write.value", || write::value_golden(false)),
    ("write.pretty", || write::value_golden(true)),
    ("write.struct", write::struct_golden),
    ("uuid.parse", uuid_parse::golden),
    ("char.alphanumeric", char_class::golden),
    ("query", query::golden),
    ("time.parse", time_parse::golden),
    ("base64", base64_codec::golden),
    ("aes.gcm", aes_gcm_open::golden),
];

struct Args {
    areas: Vec<String>,
    check_twice: bool,
}

fn parse_args(args: impl Iterator<Item = String>) -> Result<Args, String> {
    let mut parsed = Args {
        areas: Vec::new(),
        check_twice: false,
    };
    let mut args = args;
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--area" => {
                let area = args.next().ok_or("--area needs an area name")?;
                if !AREAS.iter().any(|(name, _)| *name == area) {
                    return Err(format!("no area {area:?}"));
                }
                parsed.areas.push(area);
            }
            "--check-twice" => parsed.check_twice = true,
            other => return Err(format!("unknown argument {other:?}")),
        }
    }
    Ok(parsed)
}

fn golden_dir() -> Result<PathBuf, String> {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let root = root
        .canonicalize()
        .map_err(|e| format!("cannot find the repository root: {e}"))?;
    Ok(root.join("core/tests/goldens/json"))
}

/// The golden text of `area`; with `check_twice` it is generated again and must be equal.
fn generate(area: &str, run: Generate, check_twice: bool) -> Result<String, String> {
    let text = run().map_err(|e| format!("{area}: {e}"))?;
    if check_twice {
        let again = run().map_err(|e| format!("{area}: {e}"))?;
        if again != text {
            let differing = text
                .lines()
                .zip(again.lines())
                .position(|(first, second)| first != second)
                .map_or_else(|| "its length".to_owned(), |n| format!("line {}", n + 1));
            return Err(format!("{area}: two runs differ, first at {differing}"));
        }
    }
    Ok(text)
}

fn run() -> Result<(), String> {
    let args = parse_args(std::env::args().skip(1))?;
    let dir = golden_dir()?;
    fs::create_dir_all(&dir).map_err(|e| format!("cannot create {}: {e}", dir.display()))?;
    for (area, generate_area) in AREAS {
        if !args.areas.is_empty() && !args.areas.iter().any(|a| a == area) {
            continue;
        }
        let text = generate(area, generate_area, args.check_twice)?;
        let path = dir.join(format!("{area}.jsonl"));
        fs::write(&path, &text).map_err(|e| format!("cannot write {}: {e}", path.display()))?;
        println!("{area}: {} lines", text.lines().count());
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
    fn arguments_are_areas_and_check_twice() {
        let args = |list: &[&str]| parse_args(list.iter().map(|a| (*a).to_owned()));
        let parsed = args(&["--area", "read.value", "--check-twice"]).unwrap();
        assert_eq!(parsed.areas, ["read.value"]);
        assert!(parsed.check_twice);
        assert!(args(&["--area"]).is_err());
        assert!(args(&["--area", "nope"]).is_err());
    }

    #[test]
    fn two_runs_that_differ_are_caught() {
        use std::sync::atomic::{AtomicUsize, Ordering};
        static RUNS: AtomicUsize = AtomicUsize::new(0);
        let counting: Generate = || Ok(format!("a\n{}\n", RUNS.fetch_add(1, Ordering::SeqCst)));
        let err = generate("x", counting, true).unwrap_err();
        assert_eq!(err, "x: two runs differ, first at line 2");
    }
}
