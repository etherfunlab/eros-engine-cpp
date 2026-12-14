// SPDX-License-Identifier: MIT
//! Runs upstream eros-engine-llm over the case files in `llm/tests/cases` and writes one golden
//! file per case file to `llm/tests/golden`.
//!
//!     llm-golden [--area <a>]... [--check-twice]
//!     llm-golden tables
//!
//! Without `--area` every case file is run. `--check-twice` generates each area two times and
//! fails when the two differ (a case that depends on map order or on the clock does). `tables`
//! writes the Unicode class tables of the C++ regular-expression subset instead (`tables.rs`).

mod case;
mod fake;
mod golden;
mod ops;
mod tables;

use std::collections::BTreeSet;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use case::Runner;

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
            "--area" => parsed
                .areas
                .push(args.next().ok_or("--area needs an area name")?),
            "--check-twice" => parsed.check_twice = true,
            other => return Err(format!("unknown argument {other:?}")),
        }
    }
    Ok(parsed)
}

fn repo_root() -> Result<PathBuf, String> {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    root.canonicalize().map_err(|e| {
        format!(
            "cannot find the repository root from {}: {e}",
            root.display()
        )
    })
}

/// The names of the files `<name>.jsonl` in `dir`, sorted.
fn areas_in(dir: &Path) -> Result<BTreeSet<String>, String> {
    let entries = fs::read_dir(dir).map_err(|e| format!("cannot read {}: {e}", dir.display()))?;
    let mut areas = BTreeSet::new();
    for entry in entries {
        let path = entry.map_err(|e| e.to_string())?.path();
        if path.extension().is_some_and(|ext| ext == "jsonl")
            && let Some(stem) = path.file_stem()
        {
            areas.insert(stem.to_string_lossy().into_owned());
        }
    }
    Ok(areas)
}

/// The golden file of `area`: one line per case, in case order. With `check_twice` it is
/// generated a second time and the two must be equal.
fn generate(
    runner: &Runner,
    cases_dir: &Path,
    area: &str,
    check_twice: bool,
) -> Result<String, String> {
    let once = || -> Result<String, String> {
        let cases = case::read_cases(&cases_dir.join(format!("{area}.jsonl")))?;
        let mut text = String::new();
        for case in &cases {
            let line = runner.run(case).map_err(|e| format!("{area}: {e}"))?;
            text.push_str(&line.to_string());
            text.push('\n');
        }
        Ok(text)
    };
    let text = once()?;
    if check_twice {
        let again = once()?;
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
    let repo = repo_root()?;
    if std::env::args().nth(1).as_deref() == Some("tables") {
        if std::env::args().nth(2).is_some() {
            return Err("tables takes no arguments".to_owned());
        }
        return tables::write(&repo);
    }
    let args = parse_args(std::env::args().skip(1))?;
    let cases_dir = repo.join("llm/tests/cases");
    let golden_dir = repo.join("llm/tests/golden");

    let known = areas_in(&cases_dir)?;
    let areas: Vec<String> = if args.areas.is_empty() {
        let stale: Vec<_> = areas_in(&golden_dir)?.difference(&known).cloned().collect();
        if !stale.is_empty() {
            return Err(format!("goldens without a case file: {}", stale.join(", ")));
        }
        known.iter().cloned().collect()
    } else {
        if let Some(unknown) = args.areas.iter().find(|a| !known.contains(*a)) {
            return Err(format!("no case file for the area {unknown:?}"));
        }
        args.areas
    };

    let runner = Runner::new(repo)?;
    fs::create_dir_all(&golden_dir)
        .map_err(|e| format!("cannot create {}: {e}", golden_dir.display()))?;
    for area in &areas {
        let text = generate(&runner, &cases_dir, area, args.check_twice)?;
        let path = golden_dir.join(format!("{area}.jsonl"));
        fs::write(&path, &text).map_err(|e| format!("cannot write {}: {e}", path.display()))?;
        println!("{area}: {} cases", text.lines().count());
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

    fn cases_dir(cases: &str) -> tempdir::Dir {
        tempdir::Dir::with("c.jsonl", cases)
    }

    #[test]
    fn two_runs_that_differ_are_caught() {
        let _one_at_a_time = case::serial();
        let dir = cases_dir(
            "{\"id\":\"a\",\"op\":\"harness.echo\",\"input\":1}\n\
             {\"id\":\"b\",\"op\":\"probe.cycle\",\"input\":null}\n",
        );
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let runner = Runner::new(repo.canonicalize().unwrap()).unwrap();
        assert!(generate(&runner, dir.path(), "c", false).is_ok());
        let err = generate(&runner, dir.path(), "c", true).unwrap_err();
        assert_eq!(err, "c: two runs differ, first at line 2");
    }

    #[test]
    fn arguments_are_areas_and_check_twice() {
        let args = |list: &[&str]| parse_args(list.iter().map(|a| (*a).to_owned()));
        let parsed = args(&["--area", "a", "--check-twice", "--area", "b"]).unwrap();
        assert_eq!(parsed.areas, ["a", "b"]);
        assert!(parsed.check_twice);
        assert!(args(&["--area"]).is_err());
        assert!(args(&["tables"]).is_err());
    }

    /// A temporary directory holding one file.
    mod tempdir {
        use std::fs;
        use std::path::{Path, PathBuf};

        pub struct Dir(PathBuf);

        impl Dir {
            pub fn with(name: &str, text: &str) -> Dir {
                let path =
                    std::env::temp_dir().join(format!("llm-golden-main-{}", std::process::id()));
                fs::create_dir_all(&path).unwrap();
                fs::write(path.join(name), text).unwrap();
                Dir(path)
            }

            pub fn path(&self) -> &Path {
                &self.0
            }
        }

        impl Drop for Dir {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
    }
}
