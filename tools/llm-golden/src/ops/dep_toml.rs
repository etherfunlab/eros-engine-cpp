// SPDX-License-Identifier: MIT
//! `dep.toml.*`: what toml 0.8.23 accepts and what serde sees of it, which llm inherits wherever
//! upstream calls `toml::from_str`.
//!
//! `parse` is `toml::from_str::<toml::Value>` of the input, a string or an array of byte values.
//! The answer is the document as the golden JSON of a value: tables are objects, an integer a
//! number without a fraction, a float a number with one (non-finite ones `{"$f64": …}`), a
//! date-time `{"$__toml_private_datetime": <its TOML text>}` as serde sees it. A document toml
//! refuses is the error kind `TomlDecode` with no text (its wording is free); bytes that are not
//! UTF-8, which upstream's loaders reject before toml sees them, are the error kind `Utf8`.

use serde_json::{Map, Value, json};

use crate::case::{Case, Ctx, Outcome};
use crate::golden::f64_json;

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "dep.toml.parse" => {
            let Ok(text) = String::from_utf8(input_bytes(op, case)) else {
                return Some(Outcome::err("Utf8", None, None));
            };
            Some(match toml::from_str::<toml::Value>(&text) {
                Ok(value) => Outcome::ok(value_json(&value)),
                Err(_) => Outcome::err("TomlDecode", None, None),
            })
        }
        _ => None,
    }
}

/// The input as bytes: a string, or an array of byte values.
fn input_bytes(op: &str, case: &Case) -> Vec<u8> {
    match &case.input {
        Value::String(text) => text.clone().into_bytes(),
        Value::Array(values) => values
            .iter()
            .map(|v| v.as_u64().and_then(|b| u8::try_from(b).ok()))
            .collect::<Option<Vec<u8>>>()
            .unwrap_or_else(|| panic!("case {}: {op} takes byte values", case.id)),
        _ => panic!(
            "case {}: {op} takes a string or an array of byte values",
            case.id
        ),
    }
}

/// The golden JSON of a toml value (see the module comment).
pub fn value_json(value: &toml::Value) -> Value {
    match value {
        toml::Value::String(text) => json!(text),
        toml::Value::Integer(n) => json!(n),
        toml::Value::Float(x) => f64_json(*x),
        toml::Value::Boolean(b) => json!(b),
        toml::Value::Datetime(d) => json!({"$__toml_private_datetime": d.to_string()}),
        toml::Value::Array(items) => Value::Array(items.iter().map(value_json).collect()),
        toml::Value::Table(table) => {
            let mut map = Map::new();
            for (key, item) in table {
                map.insert(key.clone(), value_json(item));
            }
            Value::Object(map)
        }
    }
}
