// SPDX-License-Identifier: MIT
//! `openrouter.*` ops over provider error bodies: `parse_error_body` and `ParsedErrorBody::
//! message_only` (the input is the raw body, or the prose, as a string), `retry_after_secs` (the
//! input is the response's headers as `[[name, value], ...]`, each appended in order) and
//! `constants`. A `ParsedErrorBody` is `{"code", "error_type", "provider_code", "message"}`, `null`
//! for a part that is absent.
//!
//! `constants` holds the public `STREAM_IDLE_TIMEOUT_MSG` and the private `VISION_TASK`, which the
//! crate shows as the task a vision request without one reports its failures under (see
//! `openrouter_execute`).
//!
//! The crate-private `body_preview` is checked through `parse_error_body` on a body that is no
//! error envelope, which previews it.

use eros_engine_llm::openrouter::{
    self, ParsedErrorBody, STREAM_IDLE_TIMEOUT_MSG, parse_error_body,
};
use http::{HeaderMap, HeaderName, HeaderValue};
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "openrouter.parse_error_body" => Some(Outcome::ok(body_json(&parse_error_body(
            super::input_text(op, case),
        )))),
        "openrouter.ParsedErrorBody::message_only" => Some(Outcome::ok(body_json(
            &ParsedErrorBody::message_only(super::input_text(op, case)),
        ))),
        "openrouter.retry_after_secs" => Some(Outcome::ok(json!(openrouter::retry_after_secs(
            &headers(op, case)
        )))),
        "openrouter.constants" => Some(Outcome::ok(json!({
            "STREAM_IDLE_TIMEOUT_MSG": STREAM_IDLE_TIMEOUT_MSG,
            "VISION_TASK": super::openrouter_execute::vision_task(ctx),
        }))),
        _ => None,
    }
}

/// A `ParsedErrorBody` in golden form.
pub fn body_json(body: &ParsedErrorBody) -> Value {
    json!({
        "code": body.code,
        "error_type": body.error_type,
        "provider_code": body.provider_code,
        "message": body.message,
    })
}

fn headers(op: &str, case: &Case) -> HeaderMap {
    let pairs = case
        .input
        .as_array()
        .unwrap_or_else(|| panic!("case {}: {op} takes [[name, value], ...]", case.id));
    let mut map = HeaderMap::new();
    for pair in pairs {
        let (Some(name), Some(value)) = (pair[0].as_str(), pair[1].as_str()) else {
            panic!("case {}: {op}: {pair} is no [name, value]", case.id);
        };
        map.append(
            HeaderName::from_bytes(name.as_bytes()).expect("a valid name"),
            HeaderValue::from_bytes(value.as_bytes()).expect("a valid value"),
        );
    }
    map
}
