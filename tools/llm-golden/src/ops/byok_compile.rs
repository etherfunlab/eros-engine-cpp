// SPDX-License-Identifier: MIT
//! `byok.compile_pattern`: an end user's `output_regex` pattern (the input) compiled under
//! `REGEX_SIZE_LIMIT`, as the compiled regex's pattern, or an error of kind `Syntax` or
//! `CompiledTooBig` with the Display text.

use eros_engine_llm::byok;

use crate::case::{Case, Ctx, Outcome};
use crate::golden::regex_json;

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "byok.compile_pattern" => Some(match byok::compile_pattern(super::input_text(op, case)) {
            Ok(regex) => Outcome::ok(regex_json(&regex)),
            Err(e) => super::dep_regex::compile_error(&e),
        }),
        _ => None,
    }
}
