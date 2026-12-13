// SPDX-License-Identifier: MIT
//! The ops: each runs one upstream item (or a harness check) on a case's input.

mod byte_bpe;
mod dep_http;
mod dep_serde_json;
mod dep_url;
mod error;
mod failure;
mod harness;
mod openrouter_errors;
mod openrouter_text;
#[cfg(test)]
mod probe;
mod provider;
mod stream_clean;

use crate::case::{Case, Ctx, Outcome};

/// Runs `op` on `case.input` (placeholders already substituted); `None` when no area knows `op`.
pub fn dispatch(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    #[cfg(test)]
    if let Some(outcome) = probe::run(op, case, ctx) {
        return Some(outcome);
    }
    harness::run(op, case, ctx)
        .or_else(|| dep_url::run(op, case, ctx))
        .or_else(|| dep_serde_json::run(op, case, ctx))
        .or_else(|| provider::run(op, case, ctx))
        .or_else(|| byte_bpe::run(op, case, ctx))
        .or_else(|| stream_clean::run(op, case, ctx))
        .or_else(|| openrouter_text::run(op, case, ctx))
        .or_else(|| dep_http::run(op, case, ctx))
        .or_else(|| openrouter_errors::run(op, case, ctx))
        .or_else(|| error::run(op, case, ctx))
        .or_else(|| failure::run(op, case, ctx))
}

/// The input of `case` as the string an op takes.
fn input_text<'a>(op: &str, case: &'a Case) -> &'a str {
    case.input
        .as_str()
        .unwrap_or_else(|| panic!("case {}: {op} takes a string", case.id))
}
