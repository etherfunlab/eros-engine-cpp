// SPDX-License-Identifier: MIT
//! `openrouter.OpenRouterClient::*`: the client's non-streaming calls, `execute` and
//! `execute_vision`, over a fake provider.
//!
//! The input is `{"client": <client>, "request": <request>}`, or for `::calls`
//! `{"client": <client>, "calls": [{"method": "execute" | "execute_vision", "request": <request>},
//! …]}`, which runs the calls in order on one client.
//!
//! A client is built as `OpenRouterClient::new(api_key)` when it has no `base_url`, as
//! `with_base_url(api_key, base_url)` when it has one, or as `byok(build_http(true), providers)`
//! when `byok` is true; then the builders it names, in this order: `headers` (a list of
//! `[name, value]`, `with_openrouter_headers`), `chat_url` (a string or `null`,
//! `with_openrouter_chat_url`), `providers` (`{name: {"base_url", "api_key", "headers"?, "body_rules"?}}`,
//! `with_providers`) and `body_rules` (`with_openrouter_body_rules`). A body rule is `{"tasks": [..] | null, "params": {..}}`.
//!
//! A chat request is `{"model", "fallback_model"?, "messages"?: [{"role", "content"}], "temperature"?,
//! "sampling"?, "max_tokens"?, "user"?, "session_id"?, "metadata"?, "response_format"?, "task"?}` and
//! a vision request `{"model", "fallback_model"?, "system_prompt", "image_url", "caption"?,
//! "temperature"?, "max_tokens"?, "sampling"?, "task"?}`; a number is read as the `f32` it is
//! given for, a missing field is the type's default.
//!
//! An answer is `{"Ok": <ChatResponse>}` or `{"Err": {"kind", "text", "failures"?}}`, `failures`
//! (the hops a `Chain` holds) as serde writes them. A `ChatResponse` is `{"reply", "generation_id",
//! "model", "served_hop", "usage", "finish_reason", "failures"}`, `null` for an absent field.
//!
//! `openrouter.constants` (of `openrouter_errors`) holds `VISION_TASK` as an empty-key vision call
//! reports it.

use std::collections::HashMap;

use eros_engine_llm::LlmError;
use eros_engine_llm::byok;
use eros_engine_llm::model_config::BodyRule;
use eros_engine_llm::openrouter::{
    ChatMessage, ChatRequest, ChatResponse, OpenRouterClient, VisionRequest,
};
use eros_engine_llm::provider::ProviderEndpoint;
use reqwest::header::{HeaderMap, HeaderName, HeaderValue};
use serde_json::{Map, Value, json};

use super::error::kind_name;
use super::model_config_types::{sampling_of, str_of, strings_of, u32_of};
use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "openrouter.OpenRouterClient::execute" => Some(single(case, ctx, "execute")),
        "openrouter.OpenRouterClient::execute_vision" => Some(single(case, ctx, "execute_vision")),
        "openrouter.OpenRouterClient::calls" => Some(calls(case, ctx)),
        _ => None,
    }
}

/// The task a vision request without one reports on its failures, as `execute_vision` tags them:
/// the one place the private `VISION_TASK` shows. A client with no key fails every candidate
/// before the network.
pub fn vision_task(ctx: &Ctx) -> String {
    let client = OpenRouterClient::with_base_url(String::new(), "http://unused".into());
    let err = ctx
        .block_on(client.execute_vision(VisionRequest {
            model: "m".into(),
            ..Default::default()
        }))
        .expect_err("a client without a key fails");
    let LlmError::Chain { failures } = err else {
        panic!("a chain error");
    };
    match failures.first() {
        Some(eros_engine_llm::failure::AttemptFailure::Gateway(g)) => g.task.clone(),
        other => panic!("a gateway failure: {other:?}"),
    }
}

fn single(case: &Case, ctx: &Ctx, method: &str) -> Outcome {
    let client = client_of(case);
    Outcome::ok(answer(
        ctx,
        &client,
        method,
        &case.input["request"],
        &case.id,
    ))
}

fn calls(case: &Case, ctx: &Ctx) -> Outcome {
    let client = client_of(case);
    let list = case.input["calls"]
        .as_array()
        .unwrap_or_else(|| panic!("case {}: the input takes `calls`", case.id));
    Outcome::ok(Value::Array(
        list.iter()
            .map(|call| {
                let method = call["method"]
                    .as_str()
                    .unwrap_or_else(|| panic!("case {}: a call names its method", case.id));
                answer(ctx, &client, method, &call["request"], &case.id)
            })
            .collect(),
    ))
}

fn answer(ctx: &Ctx, client: &OpenRouterClient, method: &str, request: &Value, id: &str) -> Value {
    let result = match method {
        "execute" => ctx.block_on(client.execute(chat_request(request))),
        "execute_vision" => ctx.block_on(client.execute_vision(vision_request(request))),
        other => panic!("case {id}: no method {other:?}"),
    };
    match result {
        Ok(response) => json!({"Ok": response_json(&response)}),
        Err(e) => json!({"Err": error_json(&e)}),
    }
}

fn error_json(e: &LlmError) -> Value {
    let mut out = json!({"kind": kind_name(e), "text": e.to_string()});
    if let LlmError::Chain { failures } = e {
        out["failures"] = json!(failures);
    }
    out
}

fn response_json(response: &ChatResponse) -> Value {
    json!({
        "reply": response.reply,
        "generation_id": response.generation_id,
        "model": response.model,
        "served_hop": response.served_hop,
        "usage": response.usage,
        "finish_reason": response.finish_reason,
        "failures": response.failures,
    })
}

fn headers_of(list: &Value, id: &str) -> HeaderMap {
    let mut headers = HeaderMap::new();
    for pair in list.as_array().into_iter().flatten() {
        let field = |i: usize| {
            pair[i]
                .as_str()
                .unwrap_or_else(|| panic!("case {id}: a header is [name, value]"))
        };
        headers.append(
            HeaderName::from_bytes(field(0).as_bytes())
                .unwrap_or_else(|e| panic!("case {id}: bad header name: {e}")),
            HeaderValue::from_str(field(1))
                .unwrap_or_else(|e| panic!("case {id}: bad header value: {e}")),
        );
    }
    headers
}

fn body_rules_of(list: &Value) -> Vec<BodyRule> {
    list.as_array()
        .into_iter()
        .flatten()
        .map(|rule| BodyRule {
            tasks: rule["tasks"].as_array().map(|tasks| {
                tasks
                    .iter()
                    .filter_map(|t| t.as_str().map(str::to_owned))
                    .collect()
            }),
            params: rule["params"].as_object().cloned().unwrap_or_default(),
        })
        .collect()
}

fn providers_of(value: &Value, id: &str) -> HashMap<String, ProviderEndpoint> {
    value
        .as_object()
        .into_iter()
        .flatten()
        .map(|(name, entry)| {
            (
                name.clone(),
                ProviderEndpoint {
                    base_url: str_of(entry, "base_url"),
                    api_key: str_of(entry, "api_key"),
                    headers: headers_of(&entry["headers"], id),
                    body_rules: body_rules_of(&entry["body_rules"]),
                },
            )
        })
        .collect()
}

pub(super) fn client_of(case: &Case) -> OpenRouterClient {
    let spec = &case.input["client"];
    let id = &case.id;
    let providers = providers_of(&spec["providers"], id);
    let mut client = if spec["byok"].as_bool() == Some(true) {
        OpenRouterClient::byok(byok::build_http(true), providers.clone())
    } else if spec["base_url"].is_string() {
        OpenRouterClient::with_base_url(str_of(spec, "api_key"), str_of(spec, "base_url"))
    } else {
        OpenRouterClient::new(str_of(spec, "api_key"))
    };
    if spec.get("headers").is_some() {
        client = client.with_openrouter_headers(headers_of(&spec["headers"], id));
    }
    if let Some(chat_url) = spec.get("chat_url") {
        client = client.with_openrouter_chat_url(chat_url.as_str().map(str::to_owned));
    }
    if spec["byok"].as_bool() != Some(true) && spec.get("providers").is_some() {
        client = client.with_providers(providers);
    }
    if spec.get("body_rules").is_some() {
        client = client.with_openrouter_body_rules(body_rules_of(&spec["body_rules"]));
    }
    client
}

#[allow(
    clippy::cast_possible_truncation,
    reason = "a temperature is read as the f32 it is for"
)]
fn temperature_of(value: &Value) -> f32 {
    value["temperature"].as_f64().unwrap_or_default() as f32
}

fn optional_string(value: &Value, name: &str) -> Option<String> {
    value[name].as_str().map(str::to_owned)
}

pub(super) fn chat_request(value: &Value) -> ChatRequest {
    let metadata: Option<Map<String, Value>> = value["metadata"].as_object().cloned();
    ChatRequest {
        model: str_of(value, "model"),
        fallback_model: strings_of(&value["fallback_model"]),
        messages: value["messages"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|m| ChatMessage {
                role: str_of(m, "role"),
                content: str_of(m, "content"),
            })
            .collect(),
        temperature: temperature_of(value),
        sampling: sampling_of(&value["sampling"]),
        max_tokens: u32_of(value, "max_tokens"),
        user: optional_string(value, "user"),
        session_id: optional_string(value, "session_id"),
        metadata,
        response_format: Some(value["response_format"].clone()).filter(|v| !v.is_null()),
        task: optional_string(value, "task"),
    }
}

fn vision_request(value: &Value) -> VisionRequest {
    VisionRequest {
        model: str_of(value, "model"),
        fallback_model: strings_of(&value["fallback_model"]),
        system_prompt: str_of(value, "system_prompt"),
        image_url: str_of(value, "image_url"),
        caption: optional_string(value, "caption"),
        temperature: temperature_of(value),
        max_tokens: u32_of(value, "max_tokens"),
        sampling: sampling_of(&value["sampling"]),
        task: optional_string(value, "task"),
    }
}
