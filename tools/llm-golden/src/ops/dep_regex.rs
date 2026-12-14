// SPDX-License-Identifier: MIT
//! `dep.regex.*`: matching with `regex` 1.13.1, which llm's `output_regex` rules and BYOK patterns
//! run on. `find`, `find_iter`, `replace` and `replace_all` take `{"pattern", "haystack"}` (and
//! `"replacement"` for the two replacements) and compile with the crate's default limits;
//! `compile_with_limit` takes `{"pattern", "size_limit"}`. A match is `[start, end]`, `find` answers
//! `null` for none and `find_iter` a list; a replacement is the text; a compiled regex is its
//! pattern. A pattern the crate refuses is the error kind `Syntax` (with its text) or
//! `CompiledTooBig`.

use regex::{Regex, RegexBuilder};
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};
use crate::golden::regex_json;

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let input = &case.input;
    let text = |name: &str| {
        input[name]
            .as_str()
            .unwrap_or_else(|| panic!("case {}: {op} takes `{name}`", case.id))
    };
    match op {
        "dep.regex.compile_with_limit" => {
            let limit = input["size_limit"]
                .as_u64()
                .and_then(|n| usize::try_from(n).ok())
                .unwrap_or_else(|| panic!("case {}: {op} takes `size_limit`", case.id));
            Some(
                match RegexBuilder::new(text("pattern")).size_limit(limit).build() {
                    Ok(regex) => Outcome::ok(regex_json(&regex)),
                    Err(e) => compile_error(&e),
                },
            )
        }
        "dep.regex.find"
        | "dep.regex.find_iter"
        | "dep.regex.replace"
        | "dep.regex.replace_all" => Some(match Regex::new(text("pattern")) {
            Err(e) => compile_error(&e),
            Ok(regex) => {
                let haystack = text("haystack");
                Outcome::ok(match op {
                    "dep.regex.find" => regex
                        .find(haystack)
                        .map_or(Value::Null, |m| json!([m.start(), m.end()])),
                    "dep.regex.find_iter" => Value::Array(
                        regex
                            .find_iter(haystack)
                            .map(|m| json!([m.start(), m.end()]))
                            .collect(),
                    ),
                    "dep.regex.replace" => {
                        json!(regex.replace(haystack, text("replacement")))
                    }
                    _ => json!(regex.replace_all(haystack, text("replacement"))),
                })
            }
        }),
        _ => None,
    }
}

/// The error of `regex::Regex` as the kind of its variant and its Display text.
pub fn compile_error(e: &regex::Error) -> Outcome {
    let kind = match e {
        regex::Error::Syntax(_) => "Syntax",
        regex::Error::CompiledTooBig(_) => "CompiledTooBig",
        _ => "Other",
    };
    Outcome::err(kind, Some(&e.to_string()), None)
}
