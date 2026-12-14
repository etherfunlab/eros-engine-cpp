// SPDX-License-Identifier: MIT
//! `model_config.*` boot gates of the prompt, tier, sampling and tone settings.
//!
//! The ops named `ModelConfig::<method>` read the config as `model_config_resolve` does (`toml`,
//! `file`, `dir`, `example_block`) and answer what the method returns, `{"Ok": null}` or
//! `{"Err": text}`:
//! - `validate_extraction_prompts`, `validate_prompt_variants`, `validate_affinity_prompt_unset`,
//!   `validate_structuring_prompt_unset`, `validate_tier_blocks`, `validate_sampling`,
//!   `validate_tones`.
//!
//! The input `calls` (a list of those method names) answers the list of what they return, called
//! in order on the one config.

use eros_engine_llm::model_config::ModelConfig;
use serde_json::{Value, json};

use super::model_config_resolve::config_of;
use crate::case::{Case, Ctx, Outcome};

/// The methods the `ModelConfig::` ops and `calls` run.
const METHODS: &[&str] = &[
    "validate_extraction_prompts",
    "validate_prompt_variants",
    "validate_affinity_prompt_unset",
    "validate_structuring_prompt_unset",
    "validate_tier_blocks",
    "validate_sampling",
    "validate_tones",
];

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let method = op.strip_prefix("model_config.ModelConfig::")?;
    if !METHODS.contains(&method) {
        return None;
    }
    let config = config_of(case);
    let answer = match case.input["calls"].as_array() {
        Some(calls) => Value::Array(
            calls
                .iter()
                .map(|call| {
                    let name = call
                        .as_str()
                        .unwrap_or_else(|| panic!("case {}: {call} is no method", case.id));
                    call_method(&config, name, case)
                })
                .collect(),
        ),
        None => call_method(&config, method, case),
    };
    Some(Outcome::ok(answer))
}

/// What `method` returns on `config`, in golden form.
fn call_method(config: &ModelConfig, method: &str, case: &Case) -> Value {
    verdict(match method {
        "validate_extraction_prompts" => config.validate_extraction_prompts(),
        "validate_prompt_variants" => config.validate_prompt_variants(),
        "validate_affinity_prompt_unset" => config.validate_affinity_prompt_unset(),
        "validate_structuring_prompt_unset" => config.validate_structuring_prompt_unset(),
        "validate_tier_blocks" => config.validate_tier_blocks(),
        "validate_sampling" => config.validate_sampling(),
        "validate_tones" => config.validate_tones(),
        _ => panic!("case {}: no method {method}", case.id),
    })
}

/// `{"Ok": null}` or `{"Err": text}`.
pub(super) fn verdict(result: Result<(), String>) -> Value {
    match result {
        Ok(()) => json!({ "Ok": null }),
        Err(text) => json!({ "Err": text }),
    }
}
