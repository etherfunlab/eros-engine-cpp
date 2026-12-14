// SPDX-License-Identifier: MIT
//! `model_config.*` per-task resolvers, first half: image describe to product Q&A, with their boot
//! checks and the `*_enabled` probes, and the resolved structs of every task of that range of
//! `model_config.rs` (the structs of the later resolvers included).
//!
//! The ops named `ModelConfig::<method>` read the config as `model_config_resolve` does (`toml`,
//! `file`, `dir`, `example_block`) and answer what the method returns:
//! - `resolve_*`: the `Resolved*` struct, or `null`;
//! - `validate_*`: `{"Ok": null}` or `{"Err": text}`;
//! - `*_enabled`, `wardrobe_prompt_set`: a bool;
//! - `video_prompt_compose_budget`: a Duration (`{"secs", "nanos"}`), or `null`.
//!
//! The input `calls` (a list of method names without arguments) answers the list of what those
//! methods return, called in order on the one config: a case then shows that a side-effect-free
//! probe moves no round-robin cursor. `ModelConfig::has_task` takes `{"names": [...]}` and answers a
//! list of bool.
//!
//! The ops `ResolvedVoice` … `ResolvedWorldStories` build the struct from the fields of its golden
//! form (a Duration as `{"secs", "nanos"}`) and answer its golden form.

use std::time::Duration;

use eros_engine_llm::model_config::{
    ModelConfig, ResolvedExtract, ResolvedGroupDirector, ResolvedImagePromptCompose, ResolvedPde,
    ResolvedProductQa, ResolvedReaction, ResolvedScene, ResolvedSpeech, ResolvedVideoPromptCompose,
    ResolvedVoice, ResolvedWardrobe, ResolvedWorldComment, ResolvedWorldDirector,
    ResolvedWorldReply, ResolvedWorldStories,
};
use serde_json::{Value, json};

use super::model_config_resolve::config_of;
use super::model_config_types::{
    resolved_extract_json, resolved_group_director_json, resolved_image_prompt_compose_json,
    resolved_pde_json, resolved_product_qa_json, resolved_reaction_json, resolved_scene_json,
    resolved_speech_json, resolved_video_prompt_compose_json, resolved_vision_json,
    resolved_voice_json, resolved_wardrobe_json, resolved_world_comment_json,
    resolved_world_director_json, resolved_world_reply_json, resolved_world_stories_json,
    sampling_of, str_of, strings_of, u32_of,
};
use crate::case::{Case, Ctx, Outcome};
use crate::golden::duration_json;

/// The methods without arguments that the `ModelConfig::` ops and `calls` run.
const METHODS: &[&str] = &[
    "resolve_vision",
    "resolve_voice",
    "validate_voice_model",
    "resolve_speech",
    "validate_speech_model",
    "resolve_pde",
    "resolve_group_director",
    "validate_group_director_prompt",
    "validate_pde_timeout",
    "resolve_product_qa",
    "product_qa_enabled",
    "pde_enabled",
    "wardrobe_prompt_set",
    "wardrobe_enabled",
    "resolve_wardrobe",
    "reaction_enabled",
    "resolve_reaction",
    "resolve_video_prompt_compose",
    "video_prompt_compose_budget",
    "validate_video_prompt_compose",
    "validate_reaction",
    "scene_director_enabled",
    "scene_secretary_enabled",
    "resolve_scene_director",
    "resolve_scene_secretary",
    "validate_product_qa_prompt",
];

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let input = &case.input;
    if let Some(method) = op.strip_prefix("model_config.ModelConfig::") {
        if method == "has_task" {
            let config = config_of(case);
            let present: Vec<Value> = input["names"]
                .as_array()
                .unwrap_or_else(|| panic!("case {}: has_task takes `names`", case.id))
                .iter()
                .map(|name| json!(config.has_task(name.as_str().unwrap_or_default())))
                .collect();
            return Some(Outcome::ok(Value::Array(present)));
        }
        if !METHODS.contains(&method) {
            return None;
        }
        let config = config_of(case);
        let answer = match input["calls"].as_array() {
            Some(calls) => Value::Array(
                calls
                    .iter()
                    .map(|call| {
                        let name = call
                            .as_str()
                            .unwrap_or_else(|| panic!("case {}: {call} is no method", case.id));
                        assert!(
                            METHODS.contains(&name),
                            "case {}: no method {name}",
                            case.id
                        );
                        call_method(&config, name)
                    })
                    .collect(),
            ),
            None => call_method(&config, method),
        };
        return Some(Outcome::ok(answer));
    }
    Some(Outcome::ok(match op {
        "model_config.ResolvedVoice" => resolved_voice_json(&ResolvedVoice {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            directive: str_of(input, "directive"),
            recall: input["recall"].as_bool().unwrap_or_default(),
            sampling: sampling_of(&input["sampling"]),
        }),
        "model_config.ResolvedSpeech" => resolved_speech_json(&ResolvedSpeech {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            sampling: sampling_of(&input["sampling"]),
            base: str_of(input, "base"),
        }),
        "model_config.ResolvedVideoPromptCompose" => {
            resolved_video_prompt_compose_json(&ResolvedVideoPromptCompose {
                model: str_of(input, "model"),
                fallback_model: strings_of(&input["fallback_model"]),
                temperature: f64_of(input, "temperature"),
                max_tokens: u32_of(input, "max_tokens"),
                prompt: str_of(input, "prompt"),
                timeout: duration_of(&input["timeout"]),
                sampling: sampling_of(&input["sampling"]),
            })
        }
        "model_config.ResolvedImagePromptCompose" => {
            resolved_image_prompt_compose_json(&ResolvedImagePromptCompose {
                model: str_of(input, "model"),
                fallback_model: strings_of(&input["fallback_model"]),
                temperature: f64_of(input, "temperature"),
                max_tokens: u32_of(input, "max_tokens"),
                compose_prompt: str_of(input, "compose_prompt"),
                retry_depth: u32_of(input, "retry_depth"),
                variant_key: input["variant_key"].as_str().map(str::to_owned),
                sampling: sampling_of(&input["sampling"]),
            })
        }
        "model_config.ResolvedPde" => resolved_pde_json(&ResolvedPde {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            decision_prompt: str_of(input, "decision_prompt"),
            retry_depth: u32_of(input, "retry_depth"),
            structured_output: input["structured_output"].as_bool().unwrap_or_default(),
            sampling: sampling_of(&input["sampling"]),
            timeout: duration_of(&input["timeout"]),
        }),
        "model_config.ResolvedGroupDirector" => {
            resolved_group_director_json(&ResolvedGroupDirector {
                model: str_of(input, "model"),
                fallback_model: strings_of(&input["fallback_model"]),
                temperature: f64_of(input, "temperature"),
                max_tokens: u32_of(input, "max_tokens"),
                director_prompt: str_of(input, "director_prompt"),
                structured_output: input["structured_output"].as_bool().unwrap_or_default(),
                sampling: sampling_of(&input["sampling"]),
            })
        }
        "model_config.ResolvedProductQa" => resolved_product_qa_json(&ResolvedProductQa {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            answer_prompt: str_of(input, "answer_prompt"),
            retry_depth: u32_of(input, "retry_depth"),
            sampling: sampling_of(&input["sampling"]),
        }),
        "model_config.ResolvedWardrobe" => resolved_wardrobe_json(&ResolvedWardrobe {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            steward_prompt: str_of(input, "steward_prompt"),
            retry_depth: u32_of(input, "retry_depth"),
            sampling: sampling_of(&input["sampling"]),
        }),
        "model_config.ResolvedReaction" => resolved_reaction_json(&ResolvedReaction {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            prompt: str_of(input, "prompt"),
            probability: f64_of(input, "probability"),
            sampling: sampling_of(&input["sampling"]),
        }),
        "model_config.ResolvedScene" => resolved_scene_json(&ResolvedScene {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            prompt: str_of(input, "prompt"),
            retry_depth: u32_of(input, "retry_depth"),
            sampling: sampling_of(&input["sampling"]),
        }),
        "model_config.ResolvedExtract" => resolved_extract_json(&ResolvedExtract {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            extract_prompt: str_of(input, "extract_prompt"),
            retry_depth: u32_of(input, "retry_depth"),
            sampling: sampling_of(&input["sampling"]),
        }),
        "model_config.ResolvedWorldDirector" => {
            resolved_world_director_json(&ResolvedWorldDirector {
                model: str_of(input, "model"),
                fallback_model: strings_of(&input["fallback_model"]),
                temperature: f64_of(input, "temperature"),
                max_tokens: u32_of(input, "max_tokens"),
                director_prompt: str_of(input, "director_prompt"),
                retry_depth: u32_of(input, "retry_depth"),
                structured_output: input["structured_output"].as_bool().unwrap_or_default(),
                interval_hours: u32_of(input, "interval_hours"),
                retention_days: u32_of(input, "retention_days"),
                sampling: sampling_of(&input["sampling"]),
            })
        }
        "model_config.ResolvedWorldComment" => resolved_world_comment_json(&ResolvedWorldComment {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            comment_prompt: str_of(input, "comment_prompt"),
            retry_depth: u32_of(input, "retry_depth"),
            structured_output: input["structured_output"].as_bool().unwrap_or_default(),
            round_secs: u64_of(input, "round_secs"),
            sampling: sampling_of(&input["sampling"]),
        }),
        "model_config.ResolvedWorldReply" => resolved_world_reply_json(&ResolvedWorldReply {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            reply_prompt: str_of(input, "reply_prompt"),
            retry_depth: u32_of(input, "retry_depth"),
            debounce_secs: u64_of(input, "debounce_secs"),
            thread_cooldown_secs: u64_of(input, "thread_cooldown_secs"),
            daily_cap: u32_of(input, "daily_cap"),
            reply_window_secs: u64_of(input, "reply_window_secs"),
            sampling: sampling_of(&input["sampling"]),
        }),
        "model_config.ResolvedWorldStories" => resolved_world_stories_json(&ResolvedWorldStories {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: f64_of(input, "temperature"),
            max_tokens: u32_of(input, "max_tokens"),
            director_prompt: str_of(input, "director_prompt"),
            retry_depth: u32_of(input, "retry_depth"),
            structured_output: input["structured_output"].as_bool().unwrap_or_default(),
            interval_hours: u32_of(input, "interval_hours"),
            retention_days: u32_of(input, "retention_days"),
            active_window_hours: u32_of(input, "active_window_hours"),
            context_days: u32_of(input, "context_days"),
            sampling: sampling_of(&input["sampling"]),
        }),
        _ => return None,
    }))
}

/// What `method` returns on `config`, in golden form.
fn call_method(config: &ModelConfig, method: &str) -> Value {
    match method {
        "resolve_vision" => opt(config.resolve_vision(), resolved_vision_json),
        "resolve_voice" => opt(config.resolve_voice(), resolved_voice_json),
        "validate_voice_model" => verdict(config.validate_voice_model()),
        "resolve_speech" => opt(config.resolve_speech(), resolved_speech_json),
        "validate_speech_model" => verdict(config.validate_speech_model()),
        "resolve_pde" => opt(config.resolve_pde(), resolved_pde_json),
        "resolve_group_director" => opt(
            config.resolve_group_director(),
            resolved_group_director_json,
        ),
        "validate_group_director_prompt" => verdict(config.validate_group_director_prompt()),
        "validate_pde_timeout" => verdict(config.validate_pde_timeout()),
        "resolve_product_qa" => opt(config.resolve_product_qa(), resolved_product_qa_json),
        "product_qa_enabled" => json!(config.product_qa_enabled()),
        "pde_enabled" => json!(config.pde_enabled()),
        "wardrobe_prompt_set" => json!(config.wardrobe_prompt_set()),
        "wardrobe_enabled" => json!(config.wardrobe_enabled()),
        "resolve_wardrobe" => opt(config.resolve_wardrobe(), resolved_wardrobe_json),
        "reaction_enabled" => json!(config.reaction_enabled()),
        "resolve_reaction" => opt(config.resolve_reaction(), resolved_reaction_json),
        "resolve_video_prompt_compose" => opt(
            config.resolve_video_prompt_compose(),
            resolved_video_prompt_compose_json,
        ),
        "video_prompt_compose_budget" => config
            .video_prompt_compose_budget()
            .map_or(Value::Null, duration_json),
        "validate_video_prompt_compose" => verdict(config.validate_video_prompt_compose()),
        "validate_reaction" => verdict(config.validate_reaction()),
        "scene_director_enabled" => json!(config.scene_director_enabled()),
        "scene_secretary_enabled" => json!(config.scene_secretary_enabled()),
        "resolve_scene_director" => opt(config.resolve_scene_director(), resolved_scene_json),
        "resolve_scene_secretary" => opt(config.resolve_scene_secretary(), resolved_scene_json),
        "validate_product_qa_prompt" => verdict(config.validate_product_qa_prompt()),
        _ => unreachable!("{method} is checked against METHODS"),
    }
}

fn opt<T>(value: Option<T>, to_json: impl Fn(&T) -> Value) -> Value {
    value.as_ref().map_or(Value::Null, to_json)
}

fn verdict(result: Result<(), String>) -> Value {
    match result {
        Ok(()) => json!({"Ok": null}),
        Err(text) => json!({"Err": text}),
    }
}

fn f64_of(input: &Value, name: &str) -> f64 {
    input[name].as_f64().unwrap_or_default()
}

fn u64_of(input: &Value, name: &str) -> u64 {
    input[name].as_u64().unwrap_or_default()
}

fn duration_of(value: &Value) -> Duration {
    let nanos = u32::try_from(u64_of(value, "nanos")).unwrap_or_default();
    Duration::new(u64_of(value, "secs"), nanos)
}
