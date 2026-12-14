// SPDX-License-Identifier: MIT
//! `voyage.*`: the Voyage client and `format_vector`.
//!
//! `voyage.constants` answers `{"EMBEDDING_DIM": 512}`.
//!
//! `voyage.format_vector` takes a list of floats and answers `format_vector` of it; an element is
//! a JSON number (read as an `f64` and cast to `f32`) or `{"bits": u32}` (`f32::from_bits`, for
//! the values a decimal cannot name: `-0.0`, NaN, the infinities, subnormals).
//! `voyage.format_vector_each` takes the same list and answers one string per element, each the
//! `format_vector` of that element alone without its brackets, so that a sweep names the value
//! that differs.
//!
//! `voyage.VoyageClient::embed_query`, `::embed_document` and `::embed_documents` take
//! `{"api_key", "base_url"?, "model"?, "text" | "texts"}`: the client is `VoyageClient::new` when
//! `base_url` is absent or `null` (the canonical URL, which no case reaches: the key is empty or
//! the text blank), else `with_base_url`, and `with_model` when `model` is given. A vector is
//! answered as `{"len", "head": [the first three, exact doubles], "last", "sum"}` (`sum` adds the
//! elements as `f64`, in order, from `+0.0`); a batch as the list of those. An `LlmError` is the
//! error outcome with its variant name and Display text.

use eros_engine_llm::LlmError;
use eros_engine_llm::voyage::{EMBEDDING_DIM, VoyageClient, format_vector};
use serde_json::{Value, json};

use super::error::kind_name;
use crate::case::{Case, Ctx, Outcome};
use crate::golden::f32_json;

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "voyage.constants" => Some(Outcome::ok(json!({ "EMBEDDING_DIM": EMBEDDING_DIM }))),
        "voyage.format_vector" => Some(Outcome::ok(json!(format_vector(&floats_of(case))))),
        "voyage.format_vector_each" => Some(Outcome::ok(Value::Array(
            floats_of(case)
                .iter()
                .map(|x| {
                    let text = format_vector(&[*x]);
                    json!(&text[1..text.len() - 1])
                })
                .collect(),
        ))),
        "voyage.VoyageClient::embed_query" => Some(embed(case, ctx, Call::Query)),
        "voyage.VoyageClient::embed_document" => Some(embed(case, ctx, Call::Document)),
        "voyage.VoyageClient::embed_documents" => Some(embed(case, ctx, Call::Documents)),
        _ => None,
    }
}

/// The floats of the input list.
pub(super) fn floats_of(case: &Case) -> Vec<f32> {
    case.input
        .as_array()
        .unwrap_or_else(|| panic!("case {}: the op takes a list of floats", case.id))
        .iter()
        .map(|x| match x["bits"].as_u64() {
            Some(bits) => f32::from_bits(
                u32::try_from(bits)
                    .unwrap_or_else(|_| panic!("case {}: {bits} is not a u32", case.id)),
            ),
            None => x
                .as_f64()
                .unwrap_or_else(|| panic!("case {}: {x} is no float", case.id))
                as f32,
        })
        .collect()
}

enum Call {
    Query,
    Document,
    Documents,
}

fn text_of<'a>(case: &'a Case, field: &str) -> &'a str {
    case.input[field]
        .as_str()
        .unwrap_or_else(|| panic!("case {}: the input takes `{field}`", case.id))
}

pub(super) fn texts_of(case: &Case) -> Vec<&str> {
    case.input["texts"]
        .as_array()
        .unwrap_or_else(|| panic!("case {}: the input takes `texts`", case.id))
        .iter()
        .map(|t| {
            t.as_str()
                .unwrap_or_else(|| panic!("case {}: {t} is no text", case.id))
        })
        .collect()
}

/// A vector as the case answers it: its length, its first three elements, its last, and the sum.
pub(super) fn vector_json(v: &[f32]) -> Value {
    json!({
        "len": v.len(),
        "head": v.iter().take(3).map(|x| f32_json(*x)).collect::<Vec<_>>(),
        "last": v.last().map(|x| f32_json(*x)),
        "sum": crate::golden::f64_json(v.iter().fold(0.0, |sum, x| sum + f64::from(*x))),
    })
}

/// The error outcome of an `LlmError`: its variant and its Display text.
pub(super) fn llm_outcome(error: &LlmError) -> Outcome {
    Outcome::err(kind_name(error), Some(&error.to_string()), None)
}

fn embed(case: &Case, ctx: &Ctx, call: Call) -> Outcome {
    let api_key = text_of(case, "api_key").to_owned();
    let mut client = match case.input["base_url"].as_str() {
        Some(url) => VoyageClient::with_base_url(api_key, url.to_owned()),
        None => VoyageClient::new(api_key),
    };
    if let Some(model) = case.input["model"].as_str() {
        client = client.with_model(model.to_owned());
    }
    let answer = ctx.block_on(async {
        match call {
            Call::Query => client
                .embed_query(text_of(case, "text"))
                .await
                .map(|v| vector_json(&v)),
            Call::Document => client
                .embed_document(text_of(case, "text"))
                .await
                .map(|v| vector_json(&v)),
            Call::Documents => client
                .embed_documents(&texts_of(case))
                .await
                .map(|vs| Value::Array(vs.iter().map(|v| vector_json(v)).collect())),
        }
    });
    match answer {
        Ok(value) => Outcome::ok(value),
        Err(e) => llm_outcome(&e),
    }
}
