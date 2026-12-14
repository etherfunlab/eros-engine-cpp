// SPDX-License-Identifier: MIT
//! `byok.*` analysis: the module's constants, and whether a strip rule can lengthen the text it
//! rewrites (`input` is `{"pattern", "replacement"}`).

use eros_engine_llm::byok;
use serde_json::json;

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "byok.constants" => Some(Outcome::ok(json!({
            "AUDIT_LABEL": byok::AUDIT_LABEL,
            "REGEX_SIZE_LIMIT": byok::REGEX_SIZE_LIMIT,
        }))),
        "byok.replacement_is_non_growing" => {
            let field = |name: &str| {
                case.input[name]
                    .as_str()
                    .unwrap_or_else(|| panic!("case {}: {op} takes `{name}`", case.id))
            };
            Some(Outcome::ok(json!(byok::replacement_is_non_growing(
                field("pattern"),
                field("replacement")
            ))))
        }
        _ => None,
    }
}
