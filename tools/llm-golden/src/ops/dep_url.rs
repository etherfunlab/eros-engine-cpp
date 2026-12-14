// SPDX-License-Identifier: MIT
//! `dep.url.*`: the `url` crate's parsing, which llm inherits through `reqwest::Url`. Both ops
//! take the text to parse as the input.

use serde_json::{Value, json};
use url::Url;

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "dep.url.parse" => Some(parse(op, case, |url| json!(url.as_str()))),
        "dep.url.query_pairs" => Some(parse(op, case, |url| {
            Value::Array(
                url.query_pairs()
                    .map(|(name, value)| json!([name, value]))
                    .collect(),
            )
        })),
        _ => None,
    }
}

/// `show` of the URL the input parses to, or the parse error.
fn parse(op: &str, case: &Case, show: impl FnOnce(&Url) -> Value) -> Outcome {
    let text = case
        .input
        .as_str()
        .unwrap_or_else(|| panic!("case {}: {op} takes a string", case.id));
    match Url::parse(text) {
        Ok(url) => Outcome::ok(show(&url)),
        Err(e) => Outcome::err("ParseError", Some(&e.to_string()), None),
    }
}
