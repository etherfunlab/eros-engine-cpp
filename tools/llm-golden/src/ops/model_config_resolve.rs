// SPDX-License-Identifier: MIT
//! `model_config.*` resolution: the resolved model of a task and tier, the display override, and
//! the output, input and tone settings.
//!
//! Every op reads a config from the input: `{"toml": text}` (`from_toml_str`), `{"file": path}`
//! (`from_toml_file`) or `{"dir": path}` (`from_toml_dir`), which the case must make load, or
//! `{"example_block": {"file": path, "marker": text}}`: the commented-out block of an example
//! file, from the line that holds `marker` on, as long as the lines start with `#`, uncommented.
//!
//! Ops:
//! - `ModelConfig::resolve`: `{"calls": [[task, tier | null], …], "times"?, "expand"?, "config"?}`.
//!   The calls run in order on the one config, `times` times over (default 1), after
//!   `expand_presets` was called `expand` more times (default 0). The answer is
//!   `{"resolved": [<ResolvedModel>, …], "config"?: <the config>}`, `config` only when the input
//!   asks for it.
//! - `ModelConfig::display_override`: `{"tasks": [task, …], "actual"?: text}`: a list of
//!   `{"override": <DisplayOverride> | null, "shown": text | null}`; `shown` is
//!   `DisplayOverride::display(actual)` when both an override and `actual` are there.
//! - `ModelConfig::output_filter_enabled`: `{"probes": [[task, tier | null], …]}`: a list of bool.
//! - `ModelConfig::resolve_output_filter`: `{"tiers": [tier | null, …]}`: a list of
//!   `<ResolvedOutputFilter> | null`.
//! - `ModelConfig::input_filter_probability`: the input filter's probability, and with it
//!   `input_filter_enabled` and the five `tone_*_probability`, as one object keyed by method name.
//! - `ModelConfig::resolve_input_filter`: `<ResolvedInputFilter> | null`.

use std::path::Path;

use eros_engine_llm::model_config::ModelConfig;
use serde_json::{Value, json};

use super::model_config_types::{
    config_json, display_override_json, resolved_input_filter_json, resolved_model_json,
    resolved_output_filter_json,
};
use crate::case::{Case, Ctx, Outcome};
use crate::golden::f64_json;

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let input = &case.input;
    match op {
        "model_config.ModelConfig::resolve" => {
            let mut config = config_of(case);
            for _ in 0..input["expand"].as_u64().unwrap_or(0) {
                config
                    .expand_presets()
                    .unwrap_or_else(|e| panic!("case {}: expanding again fails: {e}", case.id));
            }
            let calls = pairs_of(case, "calls");
            let mut resolved = Vec::new();
            for _ in 0..input["times"].as_u64().unwrap_or(1) {
                for (task, tier) in &calls {
                    resolved.push(resolved_model_json(&config.resolve(task, tier.as_deref())));
                }
            }
            let mut answer = json!({ "resolved": resolved });
            if input["config"].as_bool().unwrap_or(false) {
                answer["config"] = config_json(&config);
            }
            Some(Outcome::ok(answer))
        }
        "model_config.ModelConfig::display_override" => {
            let config = config_of(case);
            let actual = input["actual"].as_str();
            let shown: Vec<Value> = strings_of(case, "tasks")
                .iter()
                .map(|task| {
                    let found = config.display_override(task);
                    let shown = found.as_ref().zip(actual).map(|(d, a)| d.display(a));
                    json!({
                        "override": found.as_ref().map_or(Value::Null, display_override_json),
                        "shown": shown.flatten(),
                    })
                })
                .collect();
            Some(Outcome::ok(Value::Array(shown)))
        }
        "model_config.ModelConfig::output_filter_enabled" => {
            let config = config_of(case);
            let enabled: Vec<Value> = pairs_of(case, "probes")
                .iter()
                .map(|(task, tier)| json!(config.output_filter_enabled(task, tier.as_deref())))
                .collect();
            Some(Outcome::ok(Value::Array(enabled)))
        }
        "model_config.ModelConfig::resolve_output_filter" => {
            let config = config_of(case);
            let tiers = input["tiers"]
                .as_array()
                .unwrap_or_else(|| panic!("case {}: the op takes `tiers`", case.id));
            let filters: Vec<Value> = tiers
                .iter()
                .map(|tier| {
                    config
                        .resolve_output_filter(tier.as_str())
                        .as_ref()
                        .map_or(Value::Null, resolved_output_filter_json)
                })
                .collect();
            Some(Outcome::ok(Value::Array(filters)))
        }
        "model_config.ModelConfig::input_filter_probability" => {
            let config = config_of(case);
            Some(Outcome::ok(json!({
                "input_filter_probability": f64_json(config.input_filter_probability()),
                "input_filter_enabled": config.input_filter_enabled(),
                "tone_emotional_probability": f64_json(config.tone_emotional_probability()),
                "tone_focused_probability": f64_json(config.tone_focused_probability()),
                "tone_erotic_probability": f64_json(config.tone_erotic_probability()),
                "tone_mean_probability": f64_json(config.tone_mean_probability()),
                "tone_drowsy_probability": f64_json(config.tone_drowsy_probability()),
            })))
        }
        "model_config.ModelConfig::resolve_input_filter" => {
            let config = config_of(case);
            Some(Outcome::ok(
                config
                    .resolve_input_filter()
                    .as_ref()
                    .map_or(Value::Null, resolved_input_filter_json),
            ))
        }
        _ => None,
    }
}

/// The config the case's input names, which has to load: `toml`, `file`, `dir`, or
/// `example_block`, the commented-out block of an example file as the tests of the example blocks
/// read it.
pub(super) fn config_of(case: &Case) -> ModelConfig {
    let input = &case.input;
    let loaded = if let Some(text) = input["toml"].as_str() {
        ModelConfig::from_toml_str(text)
    } else if let Some(block) = input.get("example_block") {
        ModelConfig::from_toml_str(&example_block(case, block))
    } else if let Some(path) = input["file"].as_str() {
        ModelConfig::from_toml_file(Path::new(path))
    } else if let Some(dir) = input["dir"].as_str() {
        ModelConfig::from_toml_dir(Path::new(dir))
    } else {
        panic!("case {}: the input takes `toml`, `file` or `dir`", case.id)
    };
    loaded.unwrap_or_else(|e| panic!("case {}: the config does not load: {e}", case.id))
}

/// The lines of `{"file", "marker"}` from the line that holds `marker` on, as long as they start
/// with `#`, without that `#`.
fn example_block(case: &Case, block: &Value) -> String {
    let text_at = |name: &str| {
        block[name]
            .as_str()
            .unwrap_or_else(|| panic!("case {}: the example block takes `{name}`", case.id))
    };
    let text = std::fs::read_to_string(text_at("file"))
        .unwrap_or_else(|e| panic!("case {}: the example file does not read: {e}", case.id));
    let start = text
        .find(text_at("marker"))
        .unwrap_or_else(|| panic!("case {}: the example block is not there", case.id));
    text[start..]
        .lines()
        .take_while(|line| line.starts_with('#'))
        .map(|line| format!("{}\n", &line[1..]))
        .collect()
}

/// `[[task, tier | null], …]` at `name` of the input.
fn pairs_of(case: &Case, name: &str) -> Vec<(String, Option<String>)> {
    case.input[name]
        .as_array()
        .unwrap_or_else(|| panic!("case {}: the op takes `{name}`", case.id))
        .iter()
        .map(|pair| {
            let task = pair[0]
                .as_str()
                .unwrap_or_else(|| panic!("case {}: {pair} has no task", case.id));
            (task.to_owned(), pair[1].as_str().map(str::to_owned))
        })
        .collect()
}

fn strings_of(case: &Case, name: &str) -> Vec<String> {
    case.input[name]
        .as_array()
        .unwrap_or_else(|| panic!("case {}: the op takes `{name}`", case.id))
        .iter()
        .map(|item| {
            item.as_str()
                .unwrap_or_else(|| panic!("case {}: {item} is no string", case.id))
                .to_owned()
        })
        .collect()
}
