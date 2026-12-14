// SPDX-License-Identifier: MIT
//! `model_config.*`: the schema types, loading and presets. The golden JSON of every config type
//! is built here (`config_json` and the functions it uses) for the ops of the later `model_config`
//! areas too.
//!
//! The golden form of a type: a struct is an object with the Rust field names, `None` is `null`,
//! a data enum is `{"Variant": payload}`, a fieldless enum its serde string, a float `f64_json`
//! (`f32_json` for an `f32`), `HashMap` and `BTreeMap` objects with sorted keys, a round-robin
//! cursor is left out, a `toml::Value` as `dep_toml::value_json`.
//!
//! Ops: `ModelConfig::from_toml_str` (the TOML text; the whole config, or the error as `TomlDecode`
//! with the prefix `toml parse error: ` or `Config` with its whole text), `toml_decode_message`
//! (the TOML text of a config that upstream refuses with a message of its own: that message, the
//! last line of the `TomlDecode` text), `ModelConfig::expand_presets`
//! (`{"toml", "times"}`: the config as read without expanding, then `expand_presets` called
//! `times` times; `{"results": ["Ok" | {"Err": text}, …], "config"}`), and over one block of a task
//! (`{"task": <TOML of a `[tasks.x]` body>, …}`) `ModelSpec::select` (`calls`: the results in a
//! list), `DisplayOverride::display` (`actual`), `PromptSpec::select` (`variant`),
//! `FallbackSpec::into_vec`, `OutputFilterTrigger::should_filter` (`probes`: `{model_id, tags, draw}` each, answered in a list),
//! `Sampling`. Others: `style_preset` (`"realistic"` …), `check_header_pairs` (`{"scope",
//! "headers"}`: `{"Ok": null}` or `{"Err": text}`), `ProviderEntry::header_map` (the TOML of one
//! entry), `ResolvedModel`, `ResolvedOutputFilter`, `ResolvedInputFilter`, `ResolvedVision` and
//! `ResolvedEmbedding` (built from the fields of their golden form), `constants`.

use eros_engine_llm::LlmError;
use eros_engine_llm::model_config::{
    ACTIVITY_JUDGE_MIN_TOKENS, ACTIVITY_JUDGE_TASK, ARC_REWRITE_TASK, AUDIO_TAGS_ADDENDUM,
    BodyRule, DEFAULT_PDE_TIMEOUT_SECS, DEFAULT_REACTION_PROBABILITY, DEFAULT_SPEECH_BASE,
    DEFAULT_VIDEO_PROMPT, DEFAULT_VIDEO_TIMEOUT_SECS, DEFAULT_VOICE_DIRECTIVE, DREAMING_SCAN_TASK,
    DefaultConfig, DisplayOverride, EmbedRoute, EmbedTarget, FallbackSpec, FilterTiming,
    FiredPredicates, KNOWN_CHAT_TASKS, ModelConfig, ModelPreset, ModelSpec, OutputFilterTrigger,
    PromptSpec, ProviderEntry, REACTION_TASK, ResolvedEmbedding, ResolvedExtract,
    ResolvedGroupDirector, ResolvedImagePromptCompose, ResolvedInputFilter, ResolvedModel,
    ResolvedOutputFilter, ResolvedPde, ResolvedProductQa, ResolvedReaction, ResolvedScene,
    ResolvedSpeech, ResolvedVideoPromptCompose, ResolvedVision, ResolvedVoice, ResolvedWardrobe,
    ResolvedWorldComment, ResolvedWorldDirector, ResolvedWorldReply, ResolvedWorldStories,
    SCENE_DIRECTOR_TASK, SCENE_SECRETARY_TASK, SPEECH_MODE_REWRITE, SPEECH_MODE_VERBATIM,
    SPEECH_TAGS_GUIDANCE, STYLE_ANIME, STYLE_REALISTIC, STYLE_SEMI_REALISTIC, Sampling, StyleKey,
    TIER_CONSUMING_TASKS, TaskConfig, TierConfig, Tones, TraitPredicate, VIDEO_PROMPT_COMPOSE_TASK,
    WARDROBE_TASK, check_header_pairs, style_preset,
};
use serde_json::{Map, Value, json};

use super::error::kind_name;
use crate::case::{Case, Ctx, Outcome};
use crate::golden::{duration_json, f32_json, f64_json, header_map_json};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let input = &case.input;
    match op {
        "model_config.ModelConfig::from_toml_str" => {
            let text = super::input_text(op, case);
            Some(match ModelConfig::from_toml_str(text) {
                Ok(config) => Outcome::ok(config_json(&config)),
                Err(error) => error_outcome(&error),
            })
        }
        "model_config.toml_decode_message" => {
            let text = super::input_text(op, case);
            match ModelConfig::from_toml_str(text) {
                Err(LlmError::TomlDecode(error)) => Some(Outcome::ok(json!(error.message()))),
                other => panic!(
                    "case {}: expected a TomlDecode error, got {other:?}",
                    case.id
                ),
            }
        }
        "model_config.ModelConfig::expand_presets" => {
            let text = field_str(case, "toml");
            let times = input["times"].as_u64().unwrap_or(1);
            let mut config: ModelConfig = toml::from_str(text)
                .unwrap_or_else(|e| panic!("case {}: the TOML does not parse: {e}", case.id));
            let results: Vec<Value> = (0..times)
                .map(|_| match config.expand_presets() {
                    Ok(()) => json!("Ok"),
                    Err(text) => json!({ "Err": text }),
                })
                .collect();
            Some(Outcome::ok(
                json!({"results": results, "config": config_json(&config)}),
            ))
        }
        "model_config.ModelSpec::select" => {
            let task = task_of(case);
            let calls = input["calls"].as_u64().unwrap_or(1);
            let selected: Vec<Value> = (0..calls).map(|_| json!(task.model.select())).collect();
            Some(Outcome::ok(Value::Array(selected)))
        }
        "model_config.DisplayOverride::display" => {
            let task = task_of(case);
            let actual = field_str(case, "actual");
            let shown = task
                .model_name_display_override
                .as_ref()
                .map(|d| d.display(actual));
            Some(Outcome::ok(json!(shown)))
        }
        "model_config.PromptSpec::select" => {
            let task = task_of(case);
            let prompt = task
                .filter_prompt
                .as_ref()
                .unwrap_or_else(|| panic!("case {}: the task has no filter_prompt", case.id));
            let variant = input["variant"].as_str();
            Some(Outcome::ok(json!({
                "as_plain": prompt.as_plain(),
                "select": prompt.select(variant),
            })))
        }
        "model_config.FallbackSpec::into_vec" => {
            let task = task_of(case);
            let fallback = task
                .fallback
                .unwrap_or_else(|| panic!("case {}: the task has no fallback", case.id));
            Some(Outcome::ok(json!(fallback.into_vec())))
        }
        "model_config.OutputFilterTrigger::should_filter" => {
            let task = task_of(case);
            let trigger = task
                .trigger
                .unwrap_or_else(|| panic!("case {}: the task has no trigger", case.id));
            let probes = input["probes"]
                .as_array()
                .unwrap_or_else(|| panic!("case {}: the op takes `probes`", case.id));
            let results: Vec<Value> = probes
                .iter()
                .map(|probe| {
                    let tags: Vec<&str> = probe["tags"]
                        .as_array()
                        .map(|tags| tags.iter().filter_map(Value::as_str).collect())
                        .unwrap_or_default();
                    let draw = probe["draw"].as_f64();
                    let model_id = probe["model_id"].as_str().unwrap_or_default();
                    let fired = trigger.should_filter(model_id, &tags, draw);
                    json!({
                        "turn_level_pass": trigger.turn_level_pass(draw, &tags),
                        "should_filter": fired.as_ref().map(|f| serde_json::to_value(f).expect("serialises")),
                        "is_empty": fired.as_ref().map(FiredPredicates::is_empty),
                    })
                })
                .collect();
            Some(Outcome::ok(Value::Array(results)))
        }
        "model_config.Sampling" => {
            let task = task_of(case);
            let sampling = Sampling {
                top_p: task.top_p,
                frequency_penalty: task.frequency_penalty,
                presence_penalty: task.presence_penalty,
                repetition_penalty: task.repetition_penalty,
            };
            Some(Outcome::ok(sampling_json(&sampling)))
        }
        "model_config.style_preset" => {
            let key: StyleKey = serde_json::from_value(input.clone())
                .unwrap_or_else(|e| panic!("case {}: no such style key: {e}", case.id));
            Some(Outcome::ok(json!(style_preset(key))))
        }
        "model_config.check_header_pairs" => {
            let headers = input["headers"]
                .as_object()
                .unwrap_or_else(|| panic!("case {}: check_header_pairs takes `headers`", case.id))
                .iter()
                .map(|(name, value)| (name.clone(), value.as_str().unwrap_or_default().to_owned()))
                .collect();
            let result = check_header_pairs(field_str(case, "scope"), &headers);
            Some(Outcome::ok(match result {
                Ok(()) => json!({"Ok": null}),
                Err(text) => json!({"Err": text}),
            }))
        }
        "model_config.ProviderEntry::header_map" => {
            let entry: ProviderEntry = toml::from_str(super::input_text(op, case))
                .unwrap_or_else(|e| panic!("case {}: the TOML does not parse: {e}", case.id));
            Some(Outcome::ok(json!({
                "entries": header_map_json(&entry.header_map()),
                "is_empty": entry.is_empty(),
            })))
        }
        "model_config.constants" => Some(Outcome::ok(constants_json())),
        "model_config.ResolvedModel" => Some(Outcome::ok(resolved_model_json(&ResolvedModel {
            model: str_of(input, "model"),
            fallback_model: strings_of(&input["fallback_model"]),
            temperature: input["temperature"].as_f64().unwrap_or_default(),
            sampling: sampling_of(&input["sampling"]),
            max_tokens: u32_of(input, "max_tokens"),
            allow_traits: (!input["allow_traits"].is_null())
                .then(|| strings_of(&input["allow_traits"])),
            retry_depth: u32_of(input, "retry_depth"),
        }))),
        "model_config.ResolvedOutputFilter" => {
            let trigger: OutputFilterTrigger = serde_json::from_value(input["trigger"].clone())
                .unwrap_or_else(|e| panic!("case {}: no such trigger: {e}", case.id));
            let timing = match input["timing"].as_str() {
                Some("before_extract") => FilterTiming::BeforeExtract,
                _ => FilterTiming::AfterExtract,
            };
            let resolved = ResolvedOutputFilter {
                model: str_of(input, "model"),
                fallback_model: strings_of(&input["fallback_model"]),
                temperature: input["temperature"].as_f64().unwrap_or_default(),
                max_tokens: u32_of(input, "max_tokens"),
                filter_prompt: str_of(input, "filter_prompt"),
                trigger,
                timing,
                retry_depth: u32_of(input, "retry_depth"),
                sampling: sampling_of(&input["sampling"]),
            };
            Some(Outcome::ok(resolved_output_filter_json(&resolved)))
        }
        "model_config.ResolvedInputFilter" => {
            let resolved = ResolvedInputFilter {
                model: str_of(input, "model"),
                fallback_model: strings_of(&input["fallback_model"]),
                temperature: input["temperature"].as_f64().unwrap_or_default(),
                max_tokens: u32_of(input, "max_tokens"),
                filter_prompt: str_of(input, "filter_prompt"),
                retry_depth: u32_of(input, "retry_depth"),
                probability: input["probability"].as_f64().unwrap_or_default(),
                sampling: sampling_of(&input["sampling"]),
            };
            Some(Outcome::ok(resolved_input_filter_json(&resolved)))
        }
        "model_config.ResolvedVision" => {
            let resolved = ResolvedVision {
                model: str_of(input, "model"),
                fallback_model: strings_of(&input["fallback_model"]),
                temperature: input["temperature"].as_f64().unwrap_or_default(),
                max_tokens: u32_of(input, "max_tokens"),
                describe_prompt: str_of(input, "describe_prompt"),
                retry_depth: u32_of(input, "retry_depth"),
                sampling: sampling_of(&input["sampling"]),
            };
            Some(Outcome::ok(resolved_vision_json(&resolved)))
        }
        "model_config.ResolvedEmbedding" => {
            let resolved = ResolvedEmbedding {
                read: embed_target_of(&input["read"]),
                write: embed_target_of(&input["write"]),
            };
            Some(Outcome::ok(embedding_json(&resolved)))
        }
        _ => None,
    }
}

/// Every public constant of the module, and the private prompts where upstream hands them out: the
/// composers' built-in prompts through their resolvers, the audio-tags speech base through
/// `resolve_voice`. The private name lists (`RETIRED_TASKS`, `BODY_UNSUPPORTED_TASKS`,
/// `BODY_SUPPORTED_NON_CHAT_TASKS`) are read through the warnings `validate_providers` logs, in
/// `model_config_boot`.
fn constants_json() -> Value {
    let load = |text: &str| {
        ModelConfig::from_toml_str(text)
            .unwrap_or_else(|e| panic!("the constants op's config does not load: {e}"))
    };
    let composer = load("[tasks.chat_image_prompt_compose]\nmodel = \"m\"\n");
    let compose = composer
        .resolve_image_prompt_compose(None)
        .expect("the composer block is there")
        .compose_prompt;
    let edit = composer
        .resolve_image_edit_compose(None)
        .expect("the composer block is there")
        .compose_prompt;
    let tagged = load("[tasks.chat_voice]\nmodel = \"m\"\ntts_audio_tags = true\n")
        .resolve_voice()
        .expect("the voice block is there")
        .directive;
    let speech_base = tagged
        .strip_suffix(&format!("\n\n{AUDIO_TAGS_ADDENDUM}"))
        .expect("the directive ends with the addendum");
    json!({
        "STYLE_REALISTIC": STYLE_REALISTIC,
        "STYLE_SEMI_REALISTIC": STYLE_SEMI_REALISTIC,
        "STYLE_ANIME": STYLE_ANIME,
        "DEFAULT_VOICE_DIRECTIVE": DEFAULT_VOICE_DIRECTIVE,
        "VOICE_SPEECH_BASE_AUDIO_TAGS": speech_base,
        "AUDIO_TAGS_ADDENDUM": AUDIO_TAGS_ADDENDUM,
        "DEFAULT_SPEECH_BASE": DEFAULT_SPEECH_BASE,
        "SPEECH_MODE_VERBATIM": SPEECH_MODE_VERBATIM,
        "SPEECH_MODE_REWRITE": SPEECH_MODE_REWRITE,
        "SPEECH_TAGS_GUIDANCE": SPEECH_TAGS_GUIDANCE,
        "DEFAULT_COMPOSE_PROMPT": compose,
        "DEFAULT_EDIT_PROMPT": edit,
        "DEFAULT_VIDEO_PROMPT": DEFAULT_VIDEO_PROMPT,
        "DEFAULT_VIDEO_TIMEOUT_SECS": DEFAULT_VIDEO_TIMEOUT_SECS,
        "DEFAULT_PDE_TIMEOUT_SECS": DEFAULT_PDE_TIMEOUT_SECS,
        "WARDROBE_TASK": WARDROBE_TASK,
        "REACTION_TASK": REACTION_TASK,
        "VIDEO_PROMPT_COMPOSE_TASK": VIDEO_PROMPT_COMPOSE_TASK,
        "DEFAULT_REACTION_PROBABILITY": f64_json(DEFAULT_REACTION_PROBABILITY),
        "SCENE_DIRECTOR_TASK": SCENE_DIRECTOR_TASK,
        "SCENE_SECRETARY_TASK": SCENE_SECRETARY_TASK,
        "TIER_CONSUMING_TASKS": TIER_CONSUMING_TASKS,
        "DREAMING_SCAN_TASK": DREAMING_SCAN_TASK,
        "ARC_REWRITE_TASK": ARC_REWRITE_TASK,
        "ACTIVITY_JUDGE_TASK": ACTIVITY_JUDGE_TASK,
        "ACTIVITY_JUDGE_MIN_TOKENS": ACTIVITY_JUDGE_MIN_TOKENS,
        "KNOWN_CHAT_TASKS": KNOWN_CHAT_TASKS,
    })
}

/// The error of `from_toml_str` as the golden holds it: a `TomlDecode` by its prefix (the TOML
/// library's message after it is free), anything else by its whole text.
fn error_outcome(error: &LlmError) -> Outcome {
    let kind = kind_name(error);
    match error {
        LlmError::TomlDecode(_) => Outcome::err(kind, None, Some("toml parse error: ")),
        _ => {
            let text = error.to_string();
            Outcome::err(kind, Some(text.as_str()), None)
        }
    }
}

fn field_str<'a>(case: &'a Case, name: &str) -> &'a str {
    case.input[name]
        .as_str()
        .unwrap_or_else(|| panic!("case {}: the input takes `{name}`", case.id))
}

/// The `[tasks.t]` block of the document the input's `toml` holds (read as a whole config, not
/// expanded).
fn task_of(case: &Case) -> TaskConfig {
    let mut config: ModelConfig = toml::from_str(field_str(case, "toml"))
        .unwrap_or_else(|e| panic!("case {}: the document does not parse: {e}", case.id));
    config
        .tasks
        .remove("t")
        .unwrap_or_else(|| panic!("case {}: the document has no [tasks.t]", case.id))
}

pub(super) fn str_of(input: &Value, name: &str) -> String {
    input[name].as_str().unwrap_or_default().to_owned()
}

pub(super) fn u32_of(input: &Value, name: &str) -> u32 {
    input[name]
        .as_u64()
        .and_then(|n| u32::try_from(n).ok())
        .unwrap_or_default()
}

pub(super) fn strings_of(value: &Value) -> Vec<String> {
    value
        .as_array()
        .map(|items| {
            items
                .iter()
                .filter_map(|v| v.as_str().map(str::to_owned))
                .collect()
        })
        .unwrap_or_default()
}

#[allow(clippy::cast_possible_truncation, reason = "a knob is read as an f32")]
pub(super) fn sampling_of(value: &Value) -> Sampling {
    let knob = |name: &str| value[name].as_f64().map(|x| x as f32);
    Sampling {
        top_p: knob("top_p"),
        frequency_penalty: knob("frequency_penalty"),
        presence_penalty: knob("presence_penalty"),
        repetition_penalty: knob("repetition_penalty"),
    }
}

fn embed_target_of(value: &Value) -> EmbedTarget {
    let route = match value["route"].as_str() {
        Some("Voyage") => EmbedRoute::Voyage,
        Some("OpenRouter") => EmbedRoute::OpenRouter,
        _ => EmbedRoute::Custom(str_of(&value["route"], "Custom")),
    };
    EmbedTarget {
        model: str_of(value, "model"),
        route,
    }
}

// ---------------------------------------------------------------------------------------------
// Golden JSON

fn opt<T>(value: &Option<T>, f: impl Fn(&T) -> Value) -> Value {
    value.as_ref().map_or(Value::Null, f)
}

fn opt_f64(value: Option<f64>) -> Value {
    value.map_or(Value::Null, f64_json)
}

fn opt_f32(value: Option<f32>) -> Value {
    value.map_or(Value::Null, f32_json)
}

pub fn fallback_json(spec: &FallbackSpec) -> Value {
    match spec {
        FallbackSpec::Single(s) => json!({ "Single": s }),
        FallbackSpec::Multiple(v) => json!({ "Multiple": v }),
    }
}

pub fn model_spec_json(spec: &ModelSpec) -> Value {
    match spec {
        ModelSpec::Fixed(s) => json!({ "Fixed": s }),
        ModelSpec::RoundRobin { models, .. } => json!({ "RoundRobin": {"models": models} }),
        ModelSpec::Weighted(entries) => {
            let entries: Vec<Value> = entries
                .iter()
                .map(|(id, weight)| json!([id, f64_json(*weight)]))
                .collect();
            json!({ "Weighted": entries })
        }
    }
}

pub fn prompt_json(spec: &PromptSpec) -> Value {
    match spec {
        PromptSpec::Plain(s) => json!({ "Plain": s }),
        PromptSpec::Indexed(v) => json!({ "Indexed": v }),
        PromptSpec::Keyed(m) => json!({ "Keyed": m }),
    }
}

pub fn display_override_json(spec: &DisplayOverride) -> Value {
    match spec {
        DisplayOverride::Bool(b) => json!({ "Bool": b }),
        DisplayOverride::Fixed(s) => json!({ "Fixed": s }),
        DisplayOverride::Random(v) => json!({ "Random": v }),
        DisplayOverride::Map(m) => json!({ "Map": m }),
    }
}

fn traits_json(predicate: &TraitPredicate) -> Value {
    serde_json::to_value(predicate).expect("a trait predicate serialises")
}

pub fn trigger_json(trigger: &OutputFilterTrigger) -> Value {
    json!({
        "random": opt_f64(trigger.random),
        "models": trigger.models,
        "traits": opt(&trigger.traits, traits_json),
    })
}

pub fn timing_json(timing: FilterTiming) -> Value {
    match timing {
        FilterTiming::AfterExtract => json!("after_extract"),
        FilterTiming::BeforeExtract => json!("before_extract"),
    }
}

pub fn sampling_json(sampling: &Sampling) -> Value {
    json!({
        "top_p": opt_f32(sampling.top_p),
        "frequency_penalty": opt_f32(sampling.frequency_penalty),
        "presence_penalty": opt_f32(sampling.presence_penalty),
        "repetition_penalty": opt_f32(sampling.repetition_penalty),
    })
}

fn tier_json(tier: &TierConfig) -> Value {
    json!({
        "model": opt(&tier.model, model_spec_json),
        "fallback": opt(&tier.fallback, fallback_json),
        "allow_traits": tier.allow_traits,
        "output_filter": tier.output_filter,
        "filter_prompt": opt(&tier.filter_prompt, prompt_json),
        "trigger": opt(&tier.trigger, trigger_json),
        "timing": tier.timing.map(timing_json),
        "retry_depth": tier.retry_depth,
        "model_preset": tier.model_preset,
    })
}

fn preset_json(preset: &ModelPreset) -> Value {
    json!({
        "model": model_spec_json(&preset.model),
        "fallback": opt(&preset.fallback, fallback_json),
    })
}

fn defaults_json(defaults: &DefaultConfig) -> Value {
    json!({
        "fallback_model": defaults.fallback_model,
        "fallback_temperature": opt_f64(defaults.fallback_temperature),
        "fallback_max_tokens": defaults.fallback_max_tokens,
        "ignore_providers": defaults.ignore_providers,
        "provider_sort": defaults.provider_sort,
    })
}

pub fn body_rule_json(rule: &BodyRule) -> Value {
    json!({
        "tasks": rule.tasks,
        "params": Value::Object(rule.params.clone()),
    })
}

fn provider_json(entry: &ProviderEntry) -> Value {
    json!({
        "chat": entry.chat,
        "embeddings": entry.embeddings,
        "headers": entry.headers,
        "body": entry.body.as_ref().map(|rules| rules.iter().map(body_rule_json).collect::<Vec<_>>()),
    })
}

fn tones_json(tones: &Tones) -> Value {
    json!({
        "emotional": f64_json(tones.emotional),
        "focused": f64_json(tones.focused),
        "erotic": f64_json(tones.erotic),
        "mean": f64_json(tones.mean),
        "drowsy": f64_json(tones.drowsy),
    })
}

fn sorted<T>(map: &std::collections::HashMap<String, T>, f: impl Fn(&T) -> Value) -> Value {
    let mut object = Map::new();
    for (key, item) in map {
        object.insert(key.clone(), f(item));
    }
    Value::Object(object)
}

pub fn task_json(task: &TaskConfig) -> Value {
    let output_regex: Vec<Value> = task
        .output_regex
        .iter()
        .map(|r| json!({"models": r.models, "pattern": r.pattern, "replacement": r.replacement}))
        .collect();
    json!({
        "model": model_spec_json(&task.model),
        "model_read": task.model_read,
        "model_write": task.model_write,
        "temperature": opt_f64(task.temperature),
        "top_p": opt_f32(task.top_p),
        "frequency_penalty": opt_f32(task.frequency_penalty),
        "presence_penalty": opt_f32(task.presence_penalty),
        "repetition_penalty": opt_f32(task.repetition_penalty),
        "max_tokens": task.max_tokens,
        "description": task.description,
        "fallback": opt(&task.fallback, fallback_json),
        "model_preset": task.model_preset,
        "allow_traits": task.allow_traits,
        "reasoning": opt(&task.reasoning, super::dep_toml::value_json),
        "probability": opt_f64(task.probability),
        "model_name_display_override": opt(&task.model_name_display_override, display_override_json),
        "output_filter": task.output_filter,
        "input_filter": task.input_filter.as_ref().map_or(Value::Null, |t| f64_json(t.0)),
        "output_regex": output_regex,
        "filter_prompt": opt(&task.filter_prompt, prompt_json),
        "trigger": opt(&task.trigger, trigger_json),
        "timing": task.timing.map(timing_json),
        "retry_depth": task.retry_depth,
        "ghosting": task.ghosting,
        "timeout_secs": task.timeout_secs,
        "structured_output": task.structured_output,
        "tiers": sorted(&task.tiers, tier_json),
        "tts_audio_tags": task.tts_audio_tags,
        "recall": task.recall,
        "interval_hours": task.interval_hours,
        "retention_days": task.retention_days,
        "round_secs": task.round_secs,
        "debounce_secs": task.debounce_secs,
        "thread_cooldown_secs": task.thread_cooldown_secs,
        "daily_cap": task.daily_cap,
        "reply_window_secs": task.reply_window_secs,
        "active_window_hours": task.active_window_hours,
        "context_days": task.context_days,
        "tones": opt(&task.tones, tones_json),
    })
}

pub fn config_json(config: &ModelConfig) -> Value {
    json!({
        "defaults": defaults_json(&config.defaults),
        "providers": sorted(&config.providers, provider_json),
        "model_presets": sorted(&config.model_presets, preset_json),
        "tasks": sorted(&config.tasks, task_json),
    })
}

pub fn resolved_model_json(resolved: &ResolvedModel) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "sampling": sampling_json(&resolved.sampling),
        "max_tokens": resolved.max_tokens,
        "allow_traits": resolved.allow_traits,
        "retry_depth": resolved.retry_depth,
    })
}

pub fn resolved_output_filter_json(resolved: &ResolvedOutputFilter) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "filter_prompt": resolved.filter_prompt,
        "trigger": trigger_json(&resolved.trigger),
        "timing": timing_json(resolved.timing),
        "retry_depth": resolved.retry_depth,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_input_filter_json(resolved: &ResolvedInputFilter) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "filter_prompt": resolved.filter_prompt,
        "retry_depth": resolved.retry_depth,
        "probability": f64_json(resolved.probability),
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_vision_json(resolved: &ResolvedVision) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "describe_prompt": resolved.describe_prompt,
        "retry_depth": resolved.retry_depth,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_voice_json(resolved: &ResolvedVoice) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "directive": resolved.directive,
        "recall": resolved.recall,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_speech_json(resolved: &ResolvedSpeech) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "sampling": sampling_json(&resolved.sampling),
        "base": resolved.base,
    })
}

pub fn resolved_video_prompt_compose_json(resolved: &ResolvedVideoPromptCompose) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "prompt": resolved.prompt,
        "timeout": duration_json(resolved.timeout),
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_image_prompt_compose_json(resolved: &ResolvedImagePromptCompose) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "compose_prompt": resolved.compose_prompt,
        "retry_depth": resolved.retry_depth,
        "variant_key": resolved.variant_key,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_pde_json(resolved: &ResolvedPde) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "decision_prompt": resolved.decision_prompt,
        "retry_depth": resolved.retry_depth,
        "structured_output": resolved.structured_output,
        "sampling": sampling_json(&resolved.sampling),
        "timeout": duration_json(resolved.timeout),
    })
}

pub fn resolved_group_director_json(resolved: &ResolvedGroupDirector) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "director_prompt": resolved.director_prompt,
        "structured_output": resolved.structured_output,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_product_qa_json(resolved: &ResolvedProductQa) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "answer_prompt": resolved.answer_prompt,
        "retry_depth": resolved.retry_depth,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_wardrobe_json(resolved: &ResolvedWardrobe) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "steward_prompt": resolved.steward_prompt,
        "retry_depth": resolved.retry_depth,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_reaction_json(resolved: &ResolvedReaction) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "prompt": resolved.prompt,
        "probability": f64_json(resolved.probability),
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_scene_json(resolved: &ResolvedScene) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "prompt": resolved.prompt,
        "retry_depth": resolved.retry_depth,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_extract_json(resolved: &ResolvedExtract) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "extract_prompt": resolved.extract_prompt,
        "retry_depth": resolved.retry_depth,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_world_director_json(resolved: &ResolvedWorldDirector) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "director_prompt": resolved.director_prompt,
        "retry_depth": resolved.retry_depth,
        "structured_output": resolved.structured_output,
        "interval_hours": resolved.interval_hours,
        "retention_days": resolved.retention_days,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_world_comment_json(resolved: &ResolvedWorldComment) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "comment_prompt": resolved.comment_prompt,
        "retry_depth": resolved.retry_depth,
        "structured_output": resolved.structured_output,
        "round_secs": resolved.round_secs,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_world_reply_json(resolved: &ResolvedWorldReply) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "reply_prompt": resolved.reply_prompt,
        "retry_depth": resolved.retry_depth,
        "debounce_secs": resolved.debounce_secs,
        "thread_cooldown_secs": resolved.thread_cooldown_secs,
        "daily_cap": resolved.daily_cap,
        "reply_window_secs": resolved.reply_window_secs,
        "sampling": sampling_json(&resolved.sampling),
    })
}

pub fn resolved_world_stories_json(resolved: &ResolvedWorldStories) -> Value {
    json!({
        "model": resolved.model,
        "fallback_model": resolved.fallback_model,
        "temperature": f64_json(resolved.temperature),
        "max_tokens": resolved.max_tokens,
        "director_prompt": resolved.director_prompt,
        "retry_depth": resolved.retry_depth,
        "structured_output": resolved.structured_output,
        "interval_hours": resolved.interval_hours,
        "retention_days": resolved.retention_days,
        "active_window_hours": resolved.active_window_hours,
        "context_days": resolved.context_days,
        "sampling": sampling_json(&resolved.sampling),
    })
}

fn embed_target_json(target: &EmbedTarget) -> Value {
    let route = match &target.route {
        EmbedRoute::Voyage => json!("Voyage"),
        EmbedRoute::OpenRouter => json!("OpenRouter"),
        EmbedRoute::Custom(url) => json!({ "Custom": url }),
    };
    json!({"model": target.model, "route": route})
}

pub fn embedding_json(resolved: &ResolvedEmbedding) -> Value {
    json!({
        "read": embed_target_json(&resolved.read),
        "write": embed_target_json(&resolved.write),
    })
}
