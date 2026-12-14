// SPDX-License-Identifier: MIT
//! `stream_scrub.StreamScrubber::push`: a `StreamScrubber` fed deltas.
//!
//! The input is `{"rules": [{"models", "pattern", "replacement"?}], "model", "splits", "text"?}`,
//! each rule compiled as in `model_config.apply_output_regex`. `splits` is a list of splits, each
//! a list of deltas; a split makes a fresh scrubber, pushes its deltas in order and finishes it.
//! Two strings stand for generated splits of `text`: `"every_char"` is one split per char
//! boundary (including both ends), each of two deltas, the text up to the boundary and the rest;
//! `"by_char"` is one split of one delta per char. The answer is a list holding, per split,
//! `{"pushes": [the output of each push], "finish": the output of finish}`.

use eros_engine_llm::stream_scrub::StreamScrubber;
use serde_json::{Value, json};

use super::model_config_output_regex::compile;
use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    if op != "stream_scrub.StreamScrubber::push" {
        return None;
    }
    let input = &case.input;
    let rules: Vec<_> = input["rules"]
        .as_array()
        .unwrap_or_else(|| panic!("case {}: {op} takes `rules`", case.id))
        .iter()
        .map(|rule| compile(case, rule))
        .collect();
    let model = input["model"]
        .as_str()
        .unwrap_or_else(|| panic!("case {}: {op} takes `model`", case.id));
    let results = splits(case)
        .iter()
        .map(|deltas| {
            let mut scrubber = StreamScrubber::new(&rules, model);
            let pushes: Vec<String> = deltas.iter().map(|delta| scrubber.push(delta)).collect();
            json!({"pushes": pushes, "finish": scrubber.finish()})
        })
        .collect();
    Some(Outcome::ok(Value::Array(results)))
}

/// The deltas of each split of the case.
fn splits(case: &Case) -> Vec<Vec<String>> {
    let input = &case.input;
    let text = || {
        input["text"]
            .as_str()
            .unwrap_or_else(|| panic!("case {}: a generated split takes `text`", case.id))
    };
    match &input["splits"] {
        Value::String(kind) if kind == "every_char" => {
            let text = text();
            (0..=text.len())
                .filter(|cut| text.is_char_boundary(*cut))
                .map(|cut| vec![text[..cut].to_owned(), text[cut..].to_owned()])
                .collect()
        }
        Value::String(kind) if kind == "by_char" => {
            vec![text().chars().map(String::from).collect()]
        }
        Value::Array(splits) => splits
            .iter()
            .map(|deltas| {
                deltas
                    .as_array()
                    .unwrap_or_else(|| panic!("case {}: a split is a list of deltas", case.id))
                    .iter()
                    .map(|delta| {
                        delta
                            .as_str()
                            .unwrap_or_else(|| panic!("case {}: a delta is a string", case.id))
                            .to_owned()
                    })
                    .collect()
            })
            .collect(),
        other => panic!("case {}: unknown `splits` {other}", case.id),
    }
}
