// SPDX-License-Identifier: MIT
//! `provider.*`: model slug parsing. Every op takes the slug (or model id) as a string input.

use eros_engine_llm::provider::{self, SlugError};
use serde_json::json;

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "provider.split_model_slug" => Some(split_model_slug(super::input_text(op, case))),
        "provider.escape_model_id" => Some(Outcome::ok(json!(provider::escape_model_id(
            super::input_text(op, case)
        )))),
        "provider.bare_model_id" => Some(Outcome::ok(json!(provider::bare_model_id(
            super::input_text(op, case)
        )))),
        _ => None,
    }
}

/// `[id, provider]` with `null` for no provider, or the `SlugError` by its variant and Display.
fn split_model_slug(slug: &str) -> Outcome {
    match provider::split_model_slug(slug) {
        Ok((id, name)) => Outcome::ok(json!([id, name])),
        Err(e) => {
            let kind = match &e {
                SlugError::MultipleAt { .. } => "MultipleAt",
                SlugError::EmptyModelId { .. } => "EmptyModelId",
                SlugError::EmptyProvider { .. } => "EmptyProvider",
            };
            Outcome::err(kind, Some(&e.to_string()), None)
        }
    }
}
