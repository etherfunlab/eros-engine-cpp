// SPDX-License-Identifier: MIT
//! Reads every zone chrono-tz 0.10.4 knows, with the default features upstream builds it with,
//! through the crate's public API and writes the C++ core's time-zone table,
//! `core/src/tz_table.inc` (described in `table.rs`), and the goldens the core is compared against,
//! `core/tests/goldens/tz/*.jsonl` (described in `golden.rs`).
//!
//!     tz-golden [--check-twice]
//!
//! `--check-twice` generates everything two times and fails when the two differ.

mod digest;
mod golden;
mod scan;
mod table;

use std::fs;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use chrono_tz::{TZ_VARIANTS, Tz};

/// The files written, by path from the repository root, and their text.
type Output = Vec<(&'static str, String)>;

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

/// Every zone chrono-tz knows, in byte order of its name. Each name must parse to its own zone,
/// and its Displays must be safe to write unescaped into C++ and JSON strings.
fn zones() -> Result<Vec<Tz>, String> {
    let mut zones = TZ_VARIANTS.to_vec();
    zones.sort_by_key(|tz| tz.name());
    for tz in &zones {
        if tz.name().parse::<Tz>() != Ok(*tz) {
            return Err(format!("{} does not parse to itself", tz.name()));
        }
    }
    Ok(zones)
}

fn generate() -> Result<Output, String> {
    let zones = zones()?;
    let scanned = scan::scan_all(&zones)?;
    for zone in &scanned {
        for span in std::iter::once(&zone.first).chain(zone.transitions.iter().map(|(_, s)| s)) {
            let safe = |c: char| c.is_ascii_alphanumeric() || c == '+' || c == '-';
            if !span.abbreviation.chars().all(safe) {
                return Err(format!("unexpected abbreviation {:?}", span.abbreviation));
            }
        }
    }
    let named: Vec<(String, scan::Zone)> = zones
        .iter()
        .zip(&scanned)
        .map(|(tz, zone)| (tz.name().to_owned(), zone.clone()))
        .collect();
    let by_zone: Vec<(Tz, &scan::Zone)> = zones.iter().copied().zip(&scanned).collect();
    Ok(vec![
        ("core/src/tz_table.inc", table::table(&named)),
        (
            "core/tests/goldens/tz/zones.jsonl",
            golden::zones_golden(&by_zone),
        ),
        (
            "core/tests/goldens/tz/samples.jsonl",
            golden::samples_golden(&by_zone)?,
        ),
        ("core/tests/goldens/tz/names.jsonl", golden::names_golden()),
    ])
}

fn run() -> Result<(), String> {
    let check_twice = parse_args(std::env::args().skip(1))?;
    let root = repository_root()?;
    let output = generate()?;
    if check_twice && generate()? != output {
        return Err("two runs differ".to_owned());
    }
    for (name, text) in output {
        let path = root.join(name);
        if let Some(dir) = path.parent() {
            fs::create_dir_all(dir).map_err(|e| format!("cannot create {}: {e}", dir.display()))?;
        }
        fs::write(&path, &text).map_err(|e| format!("cannot write {}: {e}", path.display()))?;
        println!("{name}: {} lines", text.lines().count());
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

    #[test]
    fn every_zone_is_listed_once_in_byte_order() {
        let zones = zones().unwrap();
        assert_eq!(zones.len(), TZ_VARIANTS.len());
        assert!(zones.windows(2).all(|w| w[0].name() < w[1].name()));
    }
}
