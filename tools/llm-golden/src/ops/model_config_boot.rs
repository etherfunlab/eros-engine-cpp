// SPDX-License-Identifier: MIT
//! `model_config.*` providers, removed-task gates, world prompts, output-regex compilation, and the
//! boot sequence of the server.
//!
//! The ops named `ModelConfig::<method>` read the config as `model_config_resolve` does (`toml`,
//! `file`, `dir`, `example_block`) and answer what the method returns:
//! - `validate_providers`: `{"verdict": {"Ok": null} | {"Err": text}, "warnings": [...]}`. The
//!   method reads the keys it needs from the process environment, which the case's `env` sets.
//!   `warnings` are the WARN events the method logs, in order, each the fields of the event
//!   (`message`, and `provider` and `task` where there are some): that is the only way the private
//!   `RETIRED_TASKS`, `BODY_UNSUPPORTED_TASKS` and `BODY_SUPPORTED_NON_CHAT_TASKS` show.
//! - `build_providers`: an object from provider name to
//!   `{"base_url", "api_key", "headers": [[name, value], …], "body_rules": [<BodyRule>, …]}`; its
//!   keys come from `<NAME>_API_KEY` of the `env`.
//! - `openrouter_chat_url`: text or `null`; `openrouter_header_map`: `[[name, value], …]`;
//!   `openrouter_body_rules`: a list of `BodyRule`.
//! - `validate_removed_tasks`: `{"Ok": null}` or `{"Err": text}`.
//! - `validate_world_prompts`: the same, with the input `include_town` and `include_stories`
//!   (bool).
//! - `compile_output_regex`: `{"Ok": [{"models", "regex", "replacement"}, …]}` or `{"Err": text}`.
//!
//! The input `calls` answers the list of what those methods return, called in order on the one
//! config: each entry is a method name, or an object `{"method", "include_town"?,
//! "include_stories"?}` for a method with arguments.
//!
//! `model_config.boot_checks` runs the model-config part of the server's `build_state`
//! (`crates/eros-engine-server/src/main.rs` at the tag, lines 280-470) in its order, on the config
//! of `{"file": path}` or `{"dir": path}`, with `{"world": {"disabled"?, "town_disabled"?,
//! "stories_disabled"?}}` standing for the server's world switches. The answer is `"ok"`, or
//! `{"check": name, "text": text}` for the first check that fails: `OPENROUTER_API_KEY` (the key
//! is not in the environment), `load` (no text: the wording of a load error is free, and the
//! loaders have their own goldens), or the name of the method; for `EmbeddingRouter::from_config`
//! the text is the server's `embedding router construction failed: <error>`.

use std::fmt::Debug;
use std::path::Path;
use std::sync::{Arc, Mutex};

use eros_engine_llm::embedding::EmbeddingRouter;
use eros_engine_llm::model_config::ModelConfig;
use serde_json::{Map, Value, json};
use tracing::field::{Field, Visit};
use tracing::{Event, Level, Metadata, Subscriber, span};

use super::model_config_resolve::config_of;
use super::model_config_types::body_rule_json;
use super::model_config_validate::verdict;
use crate::case::{Case, Ctx, Outcome};
use crate::golden::header_map_json;

/// The methods the `ModelConfig::` ops and `calls` run.
const METHODS: &[&str] = &[
    "validate_providers",
    "build_providers",
    "openrouter_chat_url",
    "openrouter_header_map",
    "openrouter_body_rules",
    "validate_removed_tasks",
    "validate_world_prompts",
    "compile_output_regex",
];

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    if op == "model_config.boot_checks" {
        return Some(Outcome::ok(boot_checks(case)));
    }
    let method = op.strip_prefix("model_config.ModelConfig::")?;
    if !METHODS.contains(&method) {
        return None;
    }
    let config = config_of(case);
    let answer = match case.input["calls"].as_array() {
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
        None => call_method(&config, method, &case.input, case),
    };
    Some(Outcome::ok(answer))
}

/// What `method` returns on `config`, in golden form; `args` holds `include_town` and
/// `include_stories`.
fn call_method(config: &ModelConfig, method: &str, args: &Value, case: &Case) -> Value {
    match method {
        "validate_providers" => {
            let (result, warnings) = capture_warnings(|| config.validate_providers());
            json!({ "verdict": verdict(result), "warnings": warnings })
        }
        "build_providers" => {
            let mut providers = Map::new();
            for (name, endpoint) in config.build_providers() {
                providers.insert(
                    name,
                    json!({
                        "base_url": endpoint.base_url,
                        "api_key": endpoint.api_key,
                        "headers": header_map_json(&endpoint.headers),
                        "body_rules": endpoint.body_rules.iter().map(body_rule_json).collect::<Vec<_>>(),
                    }),
                );
            }
            Value::Object(providers)
        }
        "openrouter_chat_url" => json!(config.openrouter_chat_url()),
        "openrouter_header_map" => header_map_json(&config.openrouter_header_map()),
        "openrouter_body_rules" => Value::Array(
            config
                .openrouter_body_rules()
                .iter()
                .map(body_rule_json)
                .collect(),
        ),
        "validate_removed_tasks" => verdict(config.validate_removed_tasks()),
        "validate_world_prompts" => {
            let flag = |name: &str| {
                args[name].as_bool().unwrap_or_else(|| {
                    panic!("case {}: validate_world_prompts takes `{name}`", case.id)
                })
            };
            verdict(config.validate_world_prompts(flag("include_town"), flag("include_stories")))
        }
        "compile_output_regex" => match config.compile_output_regex() {
            Ok(rules) => {
                let rules: Vec<Value> = rules
                    .iter()
                    .map(|rule| {
                        json!({
                            "models": rule.models,
                            "regex": rule.regex.as_str(),
                            "replacement": rule.replacement,
                        })
                    })
                    .collect();
                json!({ "Ok": rules })
            }
            Err(text) => json!({ "Err": text }),
        },
        _ => panic!("case {}: no method {method}", case.id),
    }
}

/// One step of the boot sequence: the name it is reported under, and the check.
type Check<'a> = (&'a str, Box<dyn Fn() -> Result<(), String> + 'a>);

fn boot_checks(case: &Case) -> Value {
    let input = &case.input;
    let failed = |check: &str, text: Option<String>| match text {
        Some(text) => json!({ "check": check, "text": text }),
        None => json!({ "check": check }),
    };
    // `build_state` reads the key before the config. It takes any value, an empty one included.
    if std::env::var("OPENROUTER_API_KEY").is_err() {
        return failed(
            "OPENROUTER_API_KEY",
            Some("OPENROUTER_API_KEY is required".to_owned()),
        );
    }
    let loaded = if let Some(file) = input["file"].as_str() {
        ModelConfig::from_toml_file(Path::new(file))
    } else if let Some(dir) = input["dir"].as_str() {
        ModelConfig::from_toml_dir(Path::new(dir))
    } else {
        panic!("case {}: boot_checks takes `file` or `dir`", case.id)
    };
    let Ok(config) = loaded else {
        return failed("load", None);
    };
    let world = |name: &str| input["world"][name].as_bool().unwrap_or(false);
    let (world_disabled, town_disabled, stories_disabled) = (
        world("disabled"),
        world("town_disabled"),
        world("stories_disabled"),
    );

    let config = &config;
    let checks: Vec<Check> = vec![
        (
            "validate_affinity_prompt_unset",
            Box::new(|| config.validate_affinity_prompt_unset()),
        ),
        (
            "validate_structuring_prompt_unset",
            Box::new(|| config.validate_structuring_prompt_unset()),
        ),
        (
            "validate_prompt_variants",
            Box::new(|| config.validate_prompt_variants()),
        ),
        (
            "validate_extraction_prompts",
            Box::new(|| config.validate_extraction_prompts()),
        ),
        (
            "validate_voice_model",
            Box::new(|| config.validate_voice_model()),
        ),
        (
            "validate_speech_model",
            Box::new(|| config.validate_speech_model()),
        ),
        (
            "validate_product_qa_prompt",
            Box::new(|| config.validate_product_qa_prompt()),
        ),
        (
            "validate_providers",
            Box::new(|| config.validate_providers()),
        ),
        (
            "validate_tier_blocks",
            Box::new(|| config.validate_tier_blocks()),
        ),
        ("validate_sampling", Box::new(|| config.validate_sampling())),
        ("validate_tones", Box::new(|| config.validate_tones())),
        ("validate_reaction", Box::new(|| config.validate_reaction())),
        (
            "validate_video_prompt_compose",
            Box::new(|| config.validate_video_prompt_compose()),
        ),
        (
            "EmbeddingRouter::from_config",
            Box::new(|| {
                EmbeddingRouter::from_config(config)
                    .map(|_| ())
                    .map_err(|e| format!("embedding router construction failed: {e}"))
            }),
        ),
        (
            "validate_removed_tasks",
            Box::new(|| config.validate_removed_tasks()),
        ),
        (
            "validate_world_prompts",
            Box::new(move || {
                if world_disabled {
                    return Ok(());
                }
                config.validate_world_prompts(!town_disabled, !stories_disabled)
            }),
        ),
        (
            "validate_group_director_prompt",
            Box::new(|| config.validate_group_director_prompt()),
        ),
        (
            "validate_pde_timeout",
            Box::new(|| config.validate_pde_timeout()),
        ),
        (
            "compile_output_regex",
            Box::new(|| config.compile_output_regex().map(|_| ())),
        ),
    ];
    for (name, check) in checks {
        if let Err(text) = check() {
            return failed(name, Some(text));
        }
    }
    json!("ok")
}

/// Runs `f` and returns its result with the WARN events it logged: each event's fields, in order.
fn capture_warnings<T>(f: impl FnOnce() -> T) -> (T, Vec<Value>) {
    let capture = Capture::default();
    let result = tracing::subscriber::with_default(capture.clone(), f);
    let events = capture.events.lock().expect("the capture lock").clone();
    (result, events)
}

/// A subscriber that keeps the fields of every WARN (or worse) event and nothing else.
#[derive(Clone, Default)]
struct Capture {
    events: Arc<Mutex<Vec<Value>>>,
}

/// The fields of one event as text: a field written with `%` or as a message is its Display text.
struct EventFields(Map<String, Value>);

impl Visit for EventFields {
    fn record_debug(&mut self, field: &Field, value: &dyn Debug) {
        self.0
            .insert(field.name().to_owned(), Value::String(format!("{value:?}")));
    }

    fn record_str(&mut self, field: &Field, value: &str) {
        self.0
            .insert(field.name().to_owned(), Value::String(value.to_owned()));
    }
}

impl Subscriber for Capture {
    fn enabled(&self, metadata: &Metadata<'_>) -> bool {
        *metadata.level() <= Level::WARN
    }

    fn new_span(&self, _span: &span::Attributes<'_>) -> span::Id {
        span::Id::from_u64(1)
    }

    fn record(&self, _span: &span::Id, _values: &span::Record<'_>) {}

    fn record_follows_from(&self, _span: &span::Id, _follows: &span::Id) {}

    fn event(&self, event: &Event<'_>) {
        let mut fields = EventFields(Map::new());
        event.record(&mut fields);
        self.events
            .lock()
            .expect("the capture lock")
            .push(Value::Object(fields.0));
    }

    fn enter(&self, _span: &span::Id) {}

    fn exit(&self, _span: &span::Id) {}
}
