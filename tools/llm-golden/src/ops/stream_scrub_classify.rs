// SPDX-License-Identifier: MIT
//! `stream_scrub.classify`: the streaming strategy upstream infers for a rule's pattern (the
//! input), as `"Head"`, `{"Span": {"open", "close"}}` or `"Opaque"`.

use eros_engine_llm::stream_scrub::{RuleShape, classify};
use serde_json::json;

use crate::case::{Case, Ctx, Outcome};
use crate::golden::{unit, variant};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "stream_scrub.classify" => Some(Outcome::ok(match classify(super::input_text(op, case)) {
            RuleShape::Head => unit("Head"),
            RuleShape::Span { open, close } => variant(
                "Span",
                json!({"open": open.to_string(), "close": close.to_string()}),
            ),
            RuleShape::Opaque => unit("Opaque"),
        })),
        _ => None,
    }
}
