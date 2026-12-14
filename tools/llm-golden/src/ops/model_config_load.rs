// SPDX-License-Identifier: MIT
//! `model_config.*` loaders: where the config comes from and how it is read from disk.
//!
//! Ops: `resolve_config_source` (`{"path": text | null, "dir": text | null}`; `{"File": text}` or
//! `{"Dir": text}`), `ModelConfig::from_toml_file` and `ModelConfig::from_toml_dir` (the path as
//! the input string; the whole config in the golden form of `model_config_types`),
//! `ModelConfig::load` (no input; the `MODEL_CONFIG_PATH` and `MODEL_CONFIG_DIR` of the case's
//! `env`, which sets both, an empty value counting as unset, so that the variables of the machine
//! never leak in).
//!
//! An error is `Config` (or `TomlDecode` through the loaders' own wrapping), compared by its whole
//! text, except where the text embeds wording written by a library: `free_wording` finds where
//! that part starts, and the golden holds the text before it as `text_prefix`. That is an
//! operating-system error message (`No such file or directory (os error 2)`), and the message of
//! the TOML library (a syntax error, or a document of the wrong shape).

use std::path::Path;

use eros_engine_llm::LlmError;
use eros_engine_llm::model_config::{ConfigSource, ModelConfig, resolve_config_source};
use serde_json::json;

use super::error::kind_name;
use super::model_config_types::config_json;
use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "model_config.resolve_config_source" => {
            let text = |name: &str| case.input[name].as_str().map(str::to_owned);
            Some(match resolve_config_source(text("path"), text("dir")) {
                Ok(ConfigSource::File(path)) => Outcome::ok(json!({ "File": path })),
                Ok(ConfigSource::Dir(dir)) => Outcome::ok(json!({ "Dir": dir })),
                Err(error) => error_outcome(&error),
            })
        }
        "model_config.ModelConfig::from_toml_file" => {
            let path = super::input_text(op, case);
            Some(config_outcome(ModelConfig::from_toml_file(Path::new(path))))
        }
        "model_config.ModelConfig::from_toml_dir" => {
            let dir = super::input_text(op, case);
            Some(config_outcome(ModelConfig::from_toml_dir(Path::new(dir))))
        }
        "model_config.ModelConfig::load" => Some(match ModelConfig::load() {
            Ok(config) => Outcome::ok(config_json(&config)),
            Err(error) => error_outcome(&error),
        }),
        _ => None,
    }
}

fn config_outcome(result: Result<ModelConfig, LlmError>) -> Outcome {
    match result {
        Ok(config) => Outcome::ok(config_json(&config)),
        Err(error) => error_outcome(&error),
    }
}

fn error_outcome(error: &LlmError) -> Outcome {
    let kind = kind_name(error);
    let text = error.to_string();
    match free_wording(&text) {
        Some(at) => Outcome::err(kind, None, Some(&text[..at])),
        None => Outcome::err(kind, Some(&text), None),
    }
}

/// Where the text written by a library starts in the Display text of an error of a loader; `None`
/// when all of it is upstream's own.
fn free_wording(text: &str) -> Option<usize> {
    const CONFIG_ERROR: &str = "config error: ";
    const OS_ERROR: &str = " (os error ";
    const PARSE_FAILED: &str = "model_config parse failed: ";
    const DESERIALIZE_FAILED: &str = "model_config deserialize failed after merge: ";
    const TOML_ERROR: &str = "toml parse error: ";
    // `config error: model_config read failed: <path>: <os message> (os error N)`.
    if let Some(at) = text.find(OS_ERROR) {
        return text[..at].rfind(": ").map(|colon| colon + 2);
    }
    // A file: `…parse failed: <path>: toml parse error: <toml message>`.
    if let Some(at) = text.find(TOML_ERROR) {
        return Some(at + TOML_ERROR.len());
    }
    let body = text.strip_prefix(CONFIG_ERROR)?;
    // A directory: `…parse failed: <file name>: <toml message>`. A preset error there reads
    // `…: config error: …`, which is upstream's own text.
    if let Some(rest) = body.strip_prefix(PARSE_FAILED)
        && !rest.contains(": config error: ")
    {
        return rest
            .find(": ")
            .map(|colon| CONFIG_ERROR.len() + PARSE_FAILED.len() + colon + 2);
    }
    if body.starts_with(DESERIALIZE_FAILED) {
        return Some(CONFIG_ERROR.len() + DESERIALIZE_FAILED.len());
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_os_message_is_free_wording() {
        let text = "config error: model_config read failed: /d/nope.toml: No such file or directory (os error 2)";
        assert_eq!(
            &text[..free_wording(text).unwrap()],
            "config error: model_config read failed: /d/nope.toml: "
        );
    }

    #[test]
    fn a_toml_message_is_free_wording() {
        let file = "config error: model_config parse failed: /d/b.toml: toml parse error: TOML parse error at line 1";
        assert_eq!(
            &file[..free_wording(file).unwrap()],
            "config error: model_config parse failed: /d/b.toml: toml parse error: "
        );
        let dir =
            "config error: model_config parse failed: b.toml: TOML parse error at line 1, column 8";
        assert_eq!(
            &dir[..free_wording(dir).unwrap()],
            "config error: model_config parse failed: b.toml: "
        );
        let merged = "config error: model_config deserialize failed after merge: invalid type";
        assert_eq!(
            &merged[..free_wording(merged).unwrap()],
            "config error: model_config deserialize failed after merge: "
        );
    }

    #[test]
    fn upstreams_own_text_is_whole() {
        assert_eq!(
            free_wording("config error: model_config dir contains no .toml files: /d"),
            None
        );
        assert_eq!(
            free_wording(
                "config error: model_config parse failed: /d/a.toml: config error: [tasks.x]: model_preset `n` is not defined"
            ),
            None
        );
        assert_eq!(
            free_wording(
                "config error: model_config read failed: /d/a.toml: stream did not contain valid UTF-8"
            ),
            None
        );
    }
}
