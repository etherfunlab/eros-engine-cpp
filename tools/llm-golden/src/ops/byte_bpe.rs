// SPDX-License-Identifier: MIT
//! `byte_bpe.*`: detection and repair of byte-level-BPE garble. Both ops take the text as a
//! string input.

use eros_engine_llm::byte_bpe;
use serde_json::json;

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "byte_bpe.looks_byte_garbled" => Some(Outcome::ok(json!(byte_bpe::looks_byte_garbled(
            super::input_text(op, case)
        )))),
        "byte_bpe.repair_byte_bpe" => Some(Outcome::ok(json!(byte_bpe::repair_byte_bpe(
            super::input_text(op, case)
        )))),
        _ => None,
    }
}
