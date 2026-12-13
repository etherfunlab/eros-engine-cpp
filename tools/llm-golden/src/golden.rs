// SPDX-License-Identifier: MIT
//! The golden JSON of a value. Ops build their results from these helpers so that every value of
//! one shape is written one way; the C++ runner builds the same shapes.
//!
//! Structs are objects with the Rust field names, `None` is `null`, a data enum is
//! `{"Variant": payload}` and a unit variant `"Variant"` (`variant`, `unit`), serde-derived types
//! are their serde form. The helpers here cover the values serde does not write the way the
//! golden format needs.

#![allow(dead_code, reason = "a toolbox for the ops of later tasks")]

use std::time::Duration;

use reqwest::header::HeaderMap;
use serde_json::{Value, json};

/// A finite float as a number; a non-finite one as `{"$f64": "inf" | "-inf" | "nan"}`.
pub fn f64_json(x: f64) -> Value {
    if x.is_nan() {
        json!({"$f64": "nan"})
    } else if x == f64::INFINITY {
        json!({"$f64": "inf"})
    } else if x == f64::NEG_INFINITY {
        json!({"$f64": "-inf"})
    } else {
        json!(x)
    }
}

/// The exact double value of an `f32` (`0.7f32` is `0.699999988079071`), non-finite as `f64_json`.
pub fn f32_json(x: f32) -> Value {
    f64_json(f64::from(x))
}

pub fn duration_json(d: Duration) -> Value {
    json!({"secs": d.as_secs(), "nanos": d.subsec_nanos()})
}

/// `{"Variant": payload}`.
pub fn variant(name: &str, payload: Value) -> Value {
    json!({ name: payload })
}

/// `"Variant"`.
pub fn unit(name: &str) -> Value {
    Value::String(name.to_owned())
}

/// A regex as its pattern.
pub fn regex_json(regex: &regex::Regex) -> Value {
    Value::String(regex.as_str().to_owned())
}

/// `[[name, value], …]` in the map's iteration order; a value that is not UTF-8 is written lossily.
pub fn header_map_json(map: &HeaderMap) -> Value {
    Value::Array(
        map.iter()
            .map(|(name, value)| json!([name.as_str(), String::from_utf8_lossy(value.as_bytes())]))
            .collect(),
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn non_finite_floats_are_tagged() {
        assert_eq!(f64_json(f64::NAN), json!({"$f64": "nan"}));
        assert_eq!(f64_json(f64::INFINITY), json!({"$f64": "inf"}));
        assert_eq!(f64_json(f64::NEG_INFINITY), json!({"$f64": "-inf"}));
        assert_eq!(f32_json(f32::NAN), json!({"$f64": "nan"}));
        assert_eq!(f32_json(f32::NEG_INFINITY), json!({"$f64": "-inf"}));
    }

    #[test]
    fn finite_floats_keep_their_kind() {
        assert_eq!(f64_json(1.5).to_string(), "1.5");
        assert_eq!(f64_json(2.0).to_string(), "2.0");
        assert_eq!(f64_json(-0.0).to_string(), "-0.0");
    }

    #[test]
    fn an_f32_is_its_exact_double() {
        assert_eq!(f32_json(0.7).to_string(), "0.699999988079071");
        assert_eq!(f32_json(0.5).to_string(), "0.5");
    }

    #[test]
    fn a_duration_is_secs_and_nanos() {
        assert_eq!(
            duration_json(Duration::new(5, 7)).to_string(),
            r#"{"nanos":7,"secs":5}"#
        );
    }

    #[test]
    fn variants_and_units() {
        assert_eq!(variant("Err", json!(1)).to_string(), r#"{"Err":1}"#);
        assert_eq!(unit("Auto").to_string(), r#""Auto""#);
    }

    #[test]
    fn a_regex_is_its_pattern() {
        let regex = regex::Regex::new(r"\s*\[x\]$").unwrap();
        assert_eq!(regex_json(&regex).to_string(), r#""\\s*\\[x\\]$""#);
    }

    #[test]
    fn a_header_map_keeps_its_order() {
        let mut map = HeaderMap::new();
        map.insert("authorization", "Bearer k".parse().unwrap());
        map.insert("x-title", "t".parse().unwrap());
        let expected = json!([["authorization", "Bearer k"], ["x-title", "t"]]);
        assert_eq!(header_map_json(&map), expected);
    }

    #[test]
    fn objects_are_written_with_sorted_keys() {
        // Goldens are one line per case with sorted keys; a crate in the graph enabling
        // serde_json's `preserve_order` would change that.
        let value: Value = serde_json::from_str(r#"{"b":1,"a":{"d":2,"c":3}}"#).unwrap();
        assert_eq!(value.to_string(), r#"{"a":{"c":3,"d":2},"b":1}"#);
    }
}
