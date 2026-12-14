// SPDX-License-Identifier: MIT
//! The ops: each runs one upstream item (or a harness check) on a case's input.

mod byok;
mod byok_analysis;
mod byok_compile;
mod byte_bpe;
mod dep_http;
mod dep_regex;
mod dep_regex_syntax;
mod dep_reqwest;
mod dep_serde_json;
mod dep_sse;
mod dep_toml;
mod dep_url;
mod embedding;
mod error;
mod failure;
mod harness;
mod model_config_boot;
mod model_config_load;
mod model_config_output_regex;
mod model_config_resolve;
mod model_config_tasks_a;
mod model_config_tasks_b;
mod model_config_types;
mod model_config_validate;
mod openrouter_errors;
mod openrouter_execute;
mod openrouter_stream;
mod openrouter_text;
#[cfg(test)]
mod probe;
mod provider;
mod stream_clean;
mod stream_scrub;
mod stream_scrub_classify;
mod voyage;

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
        .or_else(|| dep_regex_syntax::run(op, case, ctx))
        .or_else(|| stream_scrub_classify::run(op, case, ctx))
        .or_else(|| byok_analysis::run(op, case, ctx))
        .or_else(|| dep_regex::run(op, case, ctx))
        .or_else(|| byok_compile::run(op, case, ctx))
        .or_else(|| model_config_output_regex::run(op, case, ctx))
        .or_else(|| dep_toml::run(op, case, ctx))
        .or_else(|| model_config_types::run(op, case, ctx))
        .or_else(|| model_config_load::run(op, case, ctx))
        .or_else(|| model_config_resolve::run(op, case, ctx))
        .or_else(|| model_config_tasks_a::run(op, case, ctx))
        .or_else(|| model_config_tasks_b::run(op, case, ctx))
        .or_else(|| model_config_validate::run(op, case, ctx))
        .or_else(|| model_config_boot::run(op, case, ctx))
        .or_else(|| stream_scrub::run(op, case, ctx))
        .or_else(|| dep_sse::run(op, case, ctx))
        .or_else(|| dep_reqwest::run(op, case, ctx))
        .or_else(|| byok::run(op, case, ctx))
        .or_else(|| voyage::run(op, case, ctx))
        .or_else(|| embedding::run(op, case, ctx))
        .or_else(|| openrouter_execute::run(op, case, ctx))
        .or_else(|| openrouter_stream::run(op, case, ctx))
}

/// The input of `case` as the string an op takes.
fn input_text<'a>(op: &str, case: &'a Case) -> &'a str {
    case.input
        .as_str()
        .unwrap_or_else(|| panic!("case {}: {op} takes a string", case.id))
}
