// SPDX-License-Identifier: MIT
//! Runs `json-golden-plain` (serde_json without `raw_value`) over inputs. Cargo builds it on its
//! own, so that this package's axum does not turn `raw_value` on for it.

use std::io::Write;
use std::path::Path;
use std::process::{Command, Stdio};

use serde_json::Value;

use crate::digest::hex;

/// `{"str": R | null, "slice": R}` for each input, in order.
pub fn run(inputs: &[Vec<u8>]) -> Result<Vec<Value>, String> {
    let manifest = Path::new(env!("CARGO_MANIFEST_DIR")).join("Cargo.toml");
    // `cargo run` names itself in `CARGO`; that is the pinned toolchain's cargo.
    let cargo = std::env::var("CARGO").unwrap_or_else(|_| "cargo".to_owned());
    let mut child = Command::new(cargo)
        .args([
            "run",
            "--quiet",
            "--release",
            "--locked",
            "-p",
            "json-golden-plain",
        ])
        .arg("--manifest-path")
        .arg(&manifest)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(|e| format!("cannot run json-golden-plain: {e}"))?;
    {
        let mut stdin = child.stdin.take().ok_or("json-golden-plain has no stdin")?;
        for input in inputs {
            writeln!(stdin, "{}", hex(input)).map_err(|e| e.to_string())?;
        }
    }
    let output = child.wait_with_output().map_err(|e| e.to_string())?;
    if !output.status.success() {
        return Err(format!("json-golden-plain failed: {}", output.status));
    }
    let text = String::from_utf8(output.stdout).map_err(|e| e.to_string())?;
    let results: Vec<Value> = text
        .lines()
        .map(|line| serde_json::from_str(line).map_err(|e| format!("json-golden-plain: {e}")))
        .collect::<Result<_, _>>()?;
    if results.len() != inputs.len() {
        return Err(format!(
            "json-golden-plain answered {} of {} inputs",
            results.len(),
            inputs.len()
        ));
    }
    Ok(results)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn plain_has_raw_value_off() {
        let input = b"{\"$serde_json::private::RawValue\":\"[1]\"}".to_vec();
        let results = run(&[input]).unwrap();
        assert_eq!(
            results[0]["slice"]["ok"],
            "{\"$serde_json::private::RawValue\":\"[1]\"}"
        );
    }
}
