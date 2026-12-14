// SPDX-License-Identifier: MIT
//! `dep.serde_json.*`: serde_json's decoding, which llm inherits wherever upstream calls
//! `serde_json::from_str`, and the parts of serde's error wording that depend on Rust's own
//! formatting.
//!
//! `from_str_value` is `serde_json::from_str::<Value>` of the input text, written as a result:
//! `{"Ok": <value>}`, or `{"Err": {"text", "line", "column"}}` with `text` the error's Display, so
//! that the position is compared exactly rather than only up to ` at line`. `from_slice_value` and
//! `from_slice_ignored` are `serde_json::from_slice` (what reqwest's `Response::json` calls) of the
//! input bytes, given as an array of byte values, into `Value` and into `IgnoredAny` (`Ok` is
//! `null`), as the same result.
//! `unexpected_float` and `unexpected_str` are the Display of serde's `invalid type` error for
//! `Unexpected::Float` of the input decimal (parsed with correct rounding) and `Unexpected::Str`
//! of the input string. `debug_escaped_ranges` lists, as `[[first, last], …]`, the code points
//! above ASCII that Rust's `{:?}` of a string escapes (surrogates, which no string holds, are
//! bridged), the table behind `Unexpected::Str`.
//! `f32_to_string_each` and `f32_value_to_string_each` take a list of floats (a JSON number, read
//! as an `f64` and cast to `f32`, or `{"bits": u32}` for the values a decimal cannot name) and
//! answer one string per element: `serde_json::to_string` of the `f32` (zmij's `f32` form, `null`
//! when it is not finite), and the text of `Value::from(f32)` (the float widened to a double).

use serde::de::{Error as _, IgnoredAny, Unexpected};
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "dep.serde_json.from_str_value" => Some(Outcome::ok(result(
            serde_json::from_str::<Value>(super::input_text(op, case)),
        ))),
        "dep.serde_json.from_slice_value" => {
            Some(Outcome::ok(result(serde_json::from_slice::<Value>(
                &input_bytes(op, case),
            ))))
        }
        "dep.serde_json.from_slice_ignored" => Some(Outcome::ok(result(
            serde_json::from_slice::<IgnoredAny>(&input_bytes(op, case)).map(|_| Value::Null),
        ))),
        "dep.serde_json.unexpected_float" => {
            let text = super::input_text(op, case);
            let x: f64 = text
                .parse()
                .unwrap_or_else(|e| panic!("case {}: {text:?} is not a float: {e}", case.id));
            Some(Outcome::ok(json!(invalid_type(Unexpected::Float(x)))))
        }
        "dep.serde_json.unexpected_str" => Some(Outcome::ok(json!(invalid_type(Unexpected::Str(
            super::input_text(op, case)
        ))))),
        "dep.serde_json.debug_escaped_ranges" => Some(Outcome::ok(debug_escaped_ranges())),
        "dep.serde_json.f32_to_string_each" => Some(Outcome::ok(Value::Array(
            super::voyage::floats_of(case)
                .iter()
                .map(|x| json!(serde_json::to_string(x).expect("an f32 is written")))
                .collect(),
        ))),
        "dep.serde_json.f32_value_to_string_each" => Some(Outcome::ok(Value::Array(
            super::voyage::floats_of(case)
                .iter()
                .map(|x| json!(Value::from(*x).to_string()))
                .collect(),
        ))),
        _ => None,
    }
}

fn result(decoded: serde_json::Result<Value>) -> Value {
    match decoded {
        Ok(value) => json!({ "Ok": value }),
        Err(e) => json!({
            "Err": {"text": e.to_string(), "line": e.line(), "column": e.column()}
        }),
    }
}

/// The input as bytes: an array of byte values.
fn input_bytes(op: &str, case: &Case) -> Vec<u8> {
    let bytes = case.input.as_array().and_then(|values| {
        values
            .iter()
            .map(|v| v.as_u64().and_then(|b| u8::try_from(b).ok()))
            .collect::<Option<Vec<u8>>>()
    });
    bytes.unwrap_or_else(|| panic!("case {}: {op} takes an array of byte values", case.id))
}

fn invalid_type(unexpected: Unexpected) -> String {
    serde_json::Error::invalid_type(unexpected, &"u64").to_string()
}

fn debug_escaped_ranges() -> Value {
    let mut ranges: Vec<(u32, u32)> = Vec::new();
    for c in (0x80..=0x10_FFFF).filter_map(char::from_u32) {
        let text = c.to_string();
        if format!("{text:?}") == format!("\"{text}\"") {
            continue;
        }
        let code = u32::from(c);
        match ranges.last_mut() {
            Some(last) if last.1 + 1 == code || (last.1 == 0xD7FF && code == 0xE000) => {
                last.1 = code;
            }
            _ => ranges.push((code, code)),
        }
    }
    Value::Array(
        ranges
            .into_iter()
            .map(|(first, last)| json!([first, last]))
            .collect(),
    )
}
