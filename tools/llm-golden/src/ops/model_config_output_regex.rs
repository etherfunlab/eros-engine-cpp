// SPDX-License-Identifier: MIT
//! `model_config.*` output-strip rules.
//!
//! `OutputRegexRule` reads its input as serde does and answers `{"models", "pattern",
//! "replacement"}` (`replacement` null when none); an input serde refuses is the error kind
//! `Serde`. `CompiledRegexRule` takes `{"models", "pattern", "replacement"}` (`replacement` as
//! `compile_output_regex` defaults it: none is `""`) and answers `{"models", "regex": its pattern,
//! "replacement"}`. `apply_output_regex` takes `{"rules": [<that input>], "model_id", "text"}`,
//! compiles each rule with `Regex::new`, and answers `{"cleaned", "matched_rules"}`.

use eros_engine_llm::model_config::{
    CompiledRegexRule, OutputRegexRule, RegexStripOutcome, apply_output_regex,
};
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};
use crate::golden::regex_json;

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let input = &case.input;
    match op {
        "model_config.OutputRegexRule" => Some(
            match serde_json::from_value::<OutputRegexRule>(input.clone()) {
                Ok(rule) => Outcome::ok(json!({
                    "models": rule.models,
                    "pattern": rule.pattern,
                    "replacement": rule.replacement,
                })),
                Err(_) => Outcome::err("Serde", None, None),
            },
        ),
        "model_config.CompiledRegexRule" => Some(Outcome::ok(rule_json(&compile(case, input)))),
        "model_config.apply_output_regex" => {
            let rules: Vec<CompiledRegexRule> = input["rules"]
                .as_array()
                .unwrap_or_else(|| panic!("case {}: {op} takes `rules`", case.id))
                .iter()
                .map(|rule| compile(case, rule))
                .collect();
            let text = |name: &str| {
                input[name]
                    .as_str()
                    .unwrap_or_else(|| panic!("case {}: {op} takes `{name}`", case.id))
            };
            let outcome: RegexStripOutcome =
                apply_output_regex(&rules, text("model_id"), text("text"));
            Some(Outcome::ok(json!({
                "cleaned": outcome.cleaned,
                "matched_rules": outcome.matched_rules,
            })))
        }
        _ => None,
    }
}

/// A rule of a case as `compile_output_regex` makes it (shared with `stream_scrub`).
pub(super) fn compile(case: &Case, rule: &Value) -> CompiledRegexRule {
    let field = |name: &str| {
        rule[name]
            .as_str()
            .unwrap_or_else(|| panic!("case {}: a rule takes `{name}`", case.id))
    };
    CompiledRegexRule {
        models: rule["models"]
            .as_array()
            .unwrap_or_else(|| panic!("case {}: a rule takes `models`", case.id))
            .iter()
            .map(|m| m.as_str().expect("a model is a string").to_owned())
            .collect(),
        regex: regex::Regex::new(field("pattern"))
            .unwrap_or_else(|e| panic!("case {}: the pattern does not compile: {e}", case.id)),
        replacement: rule["replacement"].as_str().unwrap_or_default().to_owned(),
    }
}

fn rule_json(rule: &CompiledRegexRule) -> Value {
    json!({
        "models": rule.models,
        "regex": regex_json(&rule.regex),
        "replacement": rule.replacement,
    })
}
