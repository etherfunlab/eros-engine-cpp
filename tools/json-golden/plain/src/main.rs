// SPDX-License-Identifier: MIT
//! serde_json 1.0.151 as upstream's library crates build alone, without `raw_value`. Each line of
//! standard input is a document as hex bytes; each line of output is
//! `{"str": R | null, "slice": R}`, the result of `from_str` (null when the bytes are not UTF-8)
//! and of `from_slice` into `Value`. `R` is `{"ok": <compact text>}` or
//! `{"err": <Display>, "category": "syntax" | "eof" | "data"}`, as json-golden writes it.

use std::io::{BufRead, Write};

use serde_json::{Value, json};

fn result(decoded: serde_json::Result<Value>) -> Value {
    match decoded {
        Ok(value) => json!({ "ok": value.to_string() }),
        Err(e) => {
            let category = match e.classify() {
                serde_json::error::Category::Syntax => "syntax",
                serde_json::error::Category::Eof => "eof",
                serde_json::error::Category::Data => "data",
                serde_json::error::Category::Io => "io",
            };
            json!({ "err": e.to_string(), "category": category })
        }
    }
}

fn unhex(text: &str) -> Vec<u8> {
    (0..text.len())
        .step_by(2)
        .map(|i| u8::from_str_radix(&text[i..i + 2], 16).expect("hex input"))
        .collect()
}

fn main() {
    let stdin = std::io::stdin();
    let mut out = std::io::BufWriter::new(std::io::stdout().lock());
    for line in stdin.lock().lines() {
        let bytes = unhex(line.expect("an input line").trim());
        let from_str = std::str::from_utf8(&bytes)
            .map_or(Value::Null, |text| result(serde_json::from_str(text)));
        let from_slice = result(serde_json::from_slice(&bytes));
        writeln!(out, "{}", json!({ "str": from_str, "slice": from_slice })).expect("stdout");
    }
}
