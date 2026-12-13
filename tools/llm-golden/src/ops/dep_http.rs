// SPDX-License-Identifier: MIT
//! `dep.http.*`: the parts of the `http` crate (1.5.0) that llm inherits through reqwest's
//! `HeaderMap`, `HeaderName`, `HeaderValue` and `StatusCode`.
//!
//! `header_name` and `header_value` take the bytes as a string (its UTF-8), as an array of byte
//! values, or as `{"repeat": text, "count": n}` (the text `n` times), and answer whether
//! `HeaderName::from_bytes` / `HeaderValue::from_bytes` accepts them: `{"valid": bool, "name":
//! <the normalised name, or null>}` for a name, `{"valid": bool}` for a value. `header_name_table`
//! and `header_value_table` list, as an array, every byte `b` for which the one-byte name or value
//! is accepted. `header_map` runs `steps` (`["insert", name, value]`, `["append", name, value]`,
//! `["get", name]`) on a `HeaderMap` and answers `{"entries": [[name, value], ...] in iteration
//! order, "gets": [the first value or null of each `get`]}`. `status_display` is `StatusCode`'s
//! Display of the input code (an `InvalidStatusCode` error outside 100..=999) and `status_table`
//! the Display of every code in 100..=999.

use http::{HeaderMap, HeaderName, HeaderValue, StatusCode};
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};
use crate::golden::header_map_json;

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "dep.http.header_name" => Some(header_name(&input_bytes(op, case))),
        "dep.http.header_name_table" => {
            Some(Outcome::ok(table(|b| HeaderName::from_bytes(&[b]).is_ok())))
        }
        "dep.http.header_value" => Some(Outcome::ok(
            json!({"valid": HeaderValue::from_bytes(&input_bytes(op, case)).is_ok()}),
        )),
        "dep.http.header_value_table" => Some(Outcome::ok(table(|b| {
            HeaderValue::from_bytes(&[b]).is_ok()
        }))),
        "dep.http.header_map" => Some(Outcome::ok(header_map(op, case))),
        "dep.http.status_display" => Some(status_display(op, case)),
        "dep.http.status_table" => Some(Outcome::ok(Value::Array(
            (100..=999)
                .map(|code| json!(StatusCode::from_u16(code).expect("100..=999").to_string()))
                .collect(),
        ))),
        _ => None,
    }
}

fn input_bytes(op: &str, case: &Case) -> Vec<u8> {
    let input = &case.input;
    if let Some(text) = input.as_str() {
        return text.as_bytes().to_vec();
    }
    if let Some(values) = input.as_array() {
        let bytes: Option<Vec<u8>> = values
            .iter()
            .map(|v| v.as_u64().and_then(|b| u8::try_from(b).ok()))
            .collect();
        return bytes.unwrap_or_else(|| panic!("case {}: {op} takes byte values", case.id));
    }
    match (input["repeat"].as_str(), input["count"].as_u64()) {
        (Some(text), Some(count)) => text.repeat(usize::try_from(count).expect("a count")).into(),
        _ => panic!(
            "case {}: {op} takes a string, an array of bytes or {{repeat, count}}",
            case.id
        ),
    }
}

fn header_name(bytes: &[u8]) -> Outcome {
    match HeaderName::from_bytes(bytes) {
        Ok(name) => Outcome::ok(json!({"valid": true, "name": name.as_str()})),
        Err(_) => Outcome::ok(json!({"valid": false, "name": null})),
    }
}

/// Every byte `b` of 0..=255 that `accepts` takes, as an array.
fn table(accepts: impl Fn(u8) -> bool) -> Value {
    Value::Array(
        (0..=255u8)
            .filter(|b| accepts(*b))
            .map(|b| json!(b))
            .collect(),
    )
}

fn text<'a>(op: &str, case: &Case, step: &'a Value, at: usize) -> &'a str {
    step[at]
        .as_str()
        .unwrap_or_else(|| panic!("case {}: {op}: step {step} needs a string at {at}", case.id))
}

fn header_map(op: &str, case: &Case) -> Value {
    let steps = case.input["steps"]
        .as_array()
        .unwrap_or_else(|| panic!("case {}: {op} takes `steps`", case.id));
    let mut map = HeaderMap::new();
    let mut gets = Vec::new();
    for step in steps {
        let name = text(op, case, step, 1);
        match step[0].as_str() {
            Some("insert") | Some("append") => {
                let key = HeaderName::from_bytes(name.as_bytes()).expect("a valid name");
                let value = HeaderValue::from_bytes(text(op, case, step, 2).as_bytes())
                    .expect("a valid value");
                if step[0] == "insert" {
                    map.insert(key, value);
                } else {
                    map.append(key, value);
                }
            }
            Some("get") => gets.push(match map.get(name) {
                Some(value) => json!(String::from_utf8_lossy(value.as_bytes())),
                None => Value::Null,
            }),
            _ => panic!("case {}: {op}: unknown step {step}", case.id),
        }
    }
    json!({"entries": header_map_json(&map), "gets": gets})
}

fn status_display(op: &str, case: &Case) -> Outcome {
    let code = case
        .input
        .as_u64()
        .and_then(|n| u16::try_from(n).ok())
        .unwrap_or_else(|| panic!("case {}: {op} takes a u16", case.id));
    match StatusCode::from_u16(code) {
        Ok(status) => Outcome::ok(json!(status.to_string())),
        Err(e) => Outcome::err("InvalidStatusCode", Some(&e.to_string()), None),
    }
}
