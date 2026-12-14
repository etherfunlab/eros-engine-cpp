// SPDX-License-Identifier: MIT
//! `failure.*`: the failure records and their status functions.
//!
//! `is_upstream_status`, `is_retryable_status` take a `u16`. `UpstreamAttempt`, `GatewayError`,
//! `GatewayKind` and `AttemptFailure` read the input as that type, as serde does, and answer what
//! serde writes back (`AttemptFailure`: `{"failure": <that>, "display": its Display,
//! "response_status": response_status_for}`); an input serde refuses is the error kind `Serde`
//! (serde's wording is free text). `response_status_for` takes an `AttemptFailure` as serde writes
//! it. `AttemptFailure::from_llm_error` takes `{"task", "model", "error": <recipe of
//! error.rs>}` and answers the failure as serde writes it (without its `message` when the error
//! is a `TomlDecode`, whose Display embeds toml's own wording); `AttemptFailure::should_record`
//! takes the recipe.

use eros_engine_llm::LlmError;
use eros_engine_llm::failure::{self, AttemptFailure, GatewayError, GatewayKind, UpstreamAttempt};
use serde::{Serialize, de::DeserializeOwned};
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    let input = &case.input;
    match op {
        "failure.is_upstream_status" => Some(Outcome::ok(json!(failure::is_upstream_status(
            status(op, case)
        )))),
        "failure.is_retryable_status" => Some(Outcome::ok(json!(failure::is_retryable_status(
            status(op, case)
        )))),
        "failure.response_status_for" => Some(Outcome::ok(json!(failure::response_status_for(
            &attempt_failure(case)
        )))),
        "failure.AttemptFailure" => Some(
            match serde_json::from_value::<AttemptFailure>(input.clone()) {
                Ok(f) => Outcome::ok(json!({
                    "failure": f,
                    "display": f.to_string(),
                    "response_status": failure::response_status_for(&f),
                })),
                Err(_) => serde_refused(),
            },
        ),
        "failure.UpstreamAttempt" => Some(round_trip::<UpstreamAttempt>(input)),
        "failure.GatewayError" => Some(round_trip::<GatewayError>(input)),
        "failure.GatewayKind" => Some(round_trip::<GatewayKind>(input)),
        "failure.AttemptFailure::from_llm_error" => {
            let error = super::error::build(&input["error"], ctx, &case.id);
            let f = AttemptFailure::from_llm_error(
                text(op, case, "task"),
                text(op, case, "model"),
                &error,
            );
            let mut written = json!(f);
            if matches!(error, LlmError::TomlDecode(_)) {
                // The message holds toml's own wording, which is free text.
                written
                    .as_object_mut()
                    .expect("an object")
                    .remove("message");
            }
            Some(Outcome::ok(written))
        }
        "failure.AttemptFailure::should_record" => {
            let error = super::error::build(input, ctx, &case.id);
            Some(Outcome::ok(json!(AttemptFailure::should_record(&error))))
        }
        _ => None,
    }
}

fn status(op: &str, case: &Case) -> u16 {
    case.input
        .as_u64()
        .and_then(|n| u16::try_from(n).ok())
        .unwrap_or_else(|| panic!("case {}: {op} takes a u16", case.id))
}

fn text<'a>(op: &str, case: &'a Case, field: &str) -> &'a str {
    case.input[field]
        .as_str()
        .unwrap_or_else(|| panic!("case {}: {op} takes `{field}`", case.id))
}

fn attempt_failure(case: &Case) -> AttemptFailure {
    serde_json::from_value(case.input.clone())
        .unwrap_or_else(|e| panic!("case {}: not an AttemptFailure: {e}", case.id))
}

fn serde_refused() -> Outcome {
    Outcome::err("Serde", None, None)
}

/// The input read as a `T`, written back as serde writes it.
fn round_trip<T: DeserializeOwned + Serialize>(input: &Value) -> Outcome {
    match serde_json::from_value::<T>(input.clone()) {
        Ok(value) => Outcome::ok(json!(value)),
        Err(_) => serde_refused(),
    }
}
