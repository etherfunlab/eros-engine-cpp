// SPDX-License-Identifier: MIT
//! `model_config.*` per-task resolvers, second half: the image composers to the world tasks.
//!
//! The ops named `ModelConfig::<method>` read the config as `model_config_resolve` does (`toml`,
//! `file`, `dir`, `example_block`) and answer what the method returns:
//! - `resolve_insight_extract`, `resolve_dreaming_scan`, `resolve_character_insight_extract`,
//!   `resolve_user_insight_extract`, `resolve_world_*`: the `Resolved*` struct, or `null`;
//! - `resolve_arc_rewrite`: a `ResolvedModel`, or `null`;
//! - `resolve_profile_rebuild`, `resolve_activity_judge`: a `ResolvedModel`;
//! - `resolve_embedding`: a `ResolvedEmbedding`;
//! - `pde_ghosting_enabled`: a bool.
//!
//! Three methods take arguments, read from the input: `resolve_image_prompt_compose` and
//! `resolve_image_edit_compose` take `variant` (text, or `null` or absent for none) and answer a
//! `ResolvedImagePromptCompose` or `null`; `resolve_structuring` takes `stage2` and `stage1` and
//! answers a `ResolvedModel`.
//!
//! The input `calls` answers the list of what those methods return, called in order on the one
//! config: each entry is a method name, or an object `{"method", "variant"?, "stage2"?, "stage1"?}`
//! for a method with arguments. A case then shows the round-robin cursor moves once per resolve.
//!
//! The `Resolved*` structs have their echo ops in the types and first-half areas.

use eros_engine_llm::model_config::ModelConfig;
use serde_json::{Value, json};

use super::model_config_resolve::config_of;
use super::model_config_types::{
    embedding_json, resolved_extract_json, resolved_image_prompt_compose_json, resolved_model_json,
    resolved_world_comment_json, resolved_world_director_json, resolved_world_reply_json,
    resolved_world_stories_json,
};
use crate::case::{Case, Ctx, Outcome};

/// The methods the `ModelConfig::` ops and `calls` run.
const METHODS: &[&str] = &[
    "resolve_image_prompt_compose",
    "resolve_image_edit_compose",
    "pde_ghosting_enabled",
    "resolve_embedding",
    "resolve_insight_extract",
    "resolve_dreaming_scan",
    "resolve_arc_rewrite",
    "resolve_character_insight_extract",
    "resolve_user_insight_extract",
    "resolve_structuring",
    "resolve_profile_rebuild",
    "resolve_activity_judge",
    "resolve_world_director",
    "resolve_world_comment",
    "resolve_world_reply",
    "resolve_world_stories_director",
];

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let method = op.strip_prefix("model_config.ModelConfig::")?;
    if !METHODS.contains(&method) {
        return None;
    }
    let input = &case.input;
    let config = config_of(case);
    let answer = match input["calls"].as_array() {
        Some(calls) => Value::Array(
            calls
                .iter()
                .map(|call| match call.as_str() {
                    Some(name) => call_method(&config, name, &Value::Null, case),
                    None => {
                        let name = call["method"]
                            .as_str()
                            .unwrap_or_else(|| panic!("case {}: {call} names no method", case.id));
                        call_method(&config, name, call, case)
                    }
                })
                .collect(),
        ),
        None => call_method(&config, method, input, case),
    };
    Some(Outcome::ok(answer))
}

/// What `method` returns on `config`, in golden form; `args` holds `variant`, `stage2` and `stage1`.
fn call_method(config: &ModelConfig, method: &str, args: &Value, case: &Case) -> Value {
    match method {
        "resolve_image_prompt_compose" => opt(
            config.resolve_image_prompt_compose(args["variant"].as_str()),
            resolved_image_prompt_compose_json,
        ),
        "resolve_image_edit_compose" => opt(
            config.resolve_image_edit_compose(args["variant"].as_str()),
            resolved_image_prompt_compose_json,
        ),
        "pde_ghosting_enabled" => json!(config.pde_ghosting_enabled()),
        "resolve_embedding" => embedding_json(&config.resolve_embedding()),
        "resolve_insight_extract" => opt(config.resolve_insight_extract(), resolved_extract_json),
        "resolve_dreaming_scan" => opt(config.resolve_dreaming_scan(), resolved_extract_json),
        "resolve_arc_rewrite" => opt(config.resolve_arc_rewrite(), resolved_model_json),
        "resolve_character_insight_extract" => opt(
            config.resolve_character_insight_extract(),
            resolved_extract_json,
        ),
        "resolve_user_insight_extract" => {
            opt(config.resolve_user_insight_extract(), resolved_extract_json)
        }
        "resolve_structuring" => {
            let name = |key: &str| {
                args[key].as_str().unwrap_or_else(|| {
                    panic!("case {}: resolve_structuring takes `{key}`", case.id)
                })
            };
            resolved_model_json(&config.resolve_structuring(name("stage2"), name("stage1")))
        }
        "resolve_profile_rebuild" => resolved_model_json(&config.resolve_profile_rebuild()),
        "resolve_activity_judge" => resolved_model_json(&config.resolve_activity_judge()),
        "resolve_world_director" => opt(
            config.resolve_world_director(),
            resolved_world_director_json,
        ),
        "resolve_world_comment" => opt(config.resolve_world_comment(), resolved_world_comment_json),
        "resolve_world_reply" => opt(config.resolve_world_reply(), resolved_world_reply_json),
        "resolve_world_stories_director" => opt(
            config.resolve_world_stories_director(),
            resolved_world_stories_json,
        ),
        _ => panic!("case {}: no method {method}", case.id),
    }
}

fn opt<T>(value: Option<T>, to_json: impl Fn(&T) -> Value) -> Value {
    value.as_ref().map_or(Value::Null, to_json)
}
