// SPDX-License-Identifier: MIT
//! `openrouter.clean_response`: the reply cleaner of the OpenRouter module, which needs no
//! network. The input is the raw text as a string.

use eros_engine_llm::openrouter;
use serde_json::json;

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "openrouter.clean_response" => Some(Outcome::ok(json!(openrouter::clean_response(
            super::input_text(op, case)
        )))),
        _ => None,
    }
}
