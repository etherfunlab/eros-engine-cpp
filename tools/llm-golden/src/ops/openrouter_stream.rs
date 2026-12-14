// SPDX-License-Identifier: MIT
//! `openrouter.OpenRouterClient::execute_stream*`: the client's streaming calls over a fake
//! provider, for the areas `openrouter_stream` and `openrouter_stream_slow`.
//!
//! The input is `{"client": <client>, "request": <request>, "items"?: n}` for `execute_stream`,
//! with `"model"` for `execute_stream_as`, or for `::stream_calls`
//! `{"client": <client>, "calls": [{"method", "request", "model"?, "items"?}, …],
//! "mask_minted"?: true}`, which runs the calls in order on one client. Clients and requests are
//! read as `openrouter_execute` reads them.
//!
//! A call answers `{"Err": {"kind", "text"}}` when the stream does not open, else
//! `{"Ok": [<item>, …]}`: the items the stream yields until it ends, or until `items` of them
//! have been read. An item is `{"Ok": <DeltaChunk>}`, `{"Err": {"kind", "text"}}`, or last
//! `{"panic": <message>}` when polling the stream panics (the consumer runs as a tokio task, so
//! the panic ends that task). A `DeltaChunk` is `{"content", "reasoning", "finish_reason",
//! "usage", "generation_id", "model"}`, `usage` as serde writes a `UsageBlock`, `null` for an
//! absent field.
//!
//! With `mask_minted` every generation id of the form `byok-` and 32 lower-case hex digits
//! reads `byok-<minted>`, and the answer is `{"calls": [...], "minted": <how many distinct such
//! ids the calls yielded>}`: a structure case over BYOK's random ids.

use std::any::Any;
use std::collections::BTreeSet;
use std::panic;
use std::sync::{Arc, Mutex};

use eros_engine_llm::LlmError;
use eros_engine_llm::openrouter::{DeltaChunk, OpenRouterClient};
use futures_util::StreamExt;
use serde_json::{Value, json};

use super::error::kind_name;
use super::openrouter_execute::{chat_request, client_of};
use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "openrouter.OpenRouterClient::execute_stream" => Some(Outcome::ok(silenced(|| {
            call(
                ctx,
                &client_of(case),
                "execute_stream",
                &case.input,
                &case.id,
            )
        }))),
        "openrouter.OpenRouterClient::execute_stream_as" => Some(Outcome::ok(silenced(|| {
            call(
                ctx,
                &client_of(case),
                "execute_stream_as",
                &case.input,
                &case.id,
            )
        }))),
        "openrouter.OpenRouterClient::stream_calls" => {
            Some(Outcome::ok(silenced(|| stream_calls(case, ctx))))
        }
        _ => None,
    }
}

/// `f` with the panic hook silenced: the default hook would print each panic a case is meant to
/// have.
fn silenced<T>(f: impl FnOnce() -> T) -> T {
    let hook = panic::take_hook();
    panic::set_hook(Box::new(|_| {}));
    let out = f();
    panic::set_hook(hook);
    out
}

fn stream_calls(case: &Case, ctx: &Ctx) -> Value {
    let client = client_of(case);
    let list = case.input["calls"]
        .as_array()
        .unwrap_or_else(|| panic!("case {}: the input takes `calls`", case.id));
    let mut answers: Vec<Value> = list
        .iter()
        .map(|c| {
            let method = c["method"]
                .as_str()
                .unwrap_or_else(|| panic!("case {}: a call names its method", case.id));
            call(ctx, &client, method, c, &case.id)
        })
        .collect();
    if case.input["mask_minted"].as_bool() != Some(true) {
        return Value::Array(answers);
    }
    let mut minted = BTreeSet::new();
    let items = answers
        .iter_mut()
        .filter_map(|answer| answer.get_mut("Ok").and_then(Value::as_array_mut))
        .flatten();
    for chunk in items.filter_map(|item| item.get_mut("Ok")) {
        let Some(id) = chunk.get_mut("generation_id") else {
            continue;
        };
        if let Some(text) = id.as_str().filter(|t| is_minted(t)) {
            minted.insert(text.to_owned());
            *id = json!("byok-<minted>");
        }
    }
    json!({"calls": answers, "minted": minted.len()})
}

/// `byok-` and 32 lower-case hex digits.
fn is_minted(id: &str) -> bool {
    id.strip_prefix("byok-").is_some_and(|hex| {
        hex.len() == 32
            && hex
                .bytes()
                .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
    })
}

fn call(ctx: &Ctx, client: &OpenRouterClient, method: &str, input: &Value, id: &str) -> Value {
    let request = chat_request(&input["request"]);
    let model = input["model"].as_str().map(str::to_owned);
    let limit = input["items"].as_u64();
    let client = client.clone();
    let streaming_as = match method {
        "execute_stream" => false,
        "execute_stream_as" => true,
        other => panic!("case {id}: no method {other:?}"),
    };
    let items: Arc<Mutex<Vec<Value>>> = Arc::default();
    let sink = Arc::clone(&items);
    // The consumer is a task of its own, as the server's pipeline is: a panic while polling the
    // stream ends that task, and the items it read so far stay in `items`.
    let task = async move {
        let opened = if streaming_as {
            let model = model.unwrap_or_default();
            client.execute_stream_as(&request, &model).await
        } else {
            client.execute_stream(request).await
        };
        let mut stream = match opened {
            Ok(stream) => stream,
            Err(e) => return Some(json!({"Err": error_json(&e)})),
        };
        loop {
            let read = sink.lock().expect("the item list").len() as u64;
            if limit.is_some_and(|n| read >= n) {
                break;
            }
            let item = match stream.next().await {
                None => break,
                Some(Ok(chunk)) => json!({"Ok": chunk_json(&chunk)}),
                Some(Err(e)) => json!({"Err": error_json(&e)}),
            };
            sink.lock().expect("the item list").push(item);
        }
        None
    };
    let joined = ctx.block_on(async move { tokio::spawn(task).await });
    let mut list = std::mem::take(&mut *items.lock().expect("the item list"));
    match joined {
        Ok(Some(err)) => err,
        Ok(None) => json!({"Ok": list}),
        Err(e) if e.is_panic() => {
            list.push(json!({"panic": panic_message(e.into_panic())}));
            json!({"Ok": list})
        }
        Err(e) => panic!("case {id}: the consumer task failed: {e}"),
    }
}

fn panic_message(payload: Box<dyn Any + Send>) -> String {
    match payload.downcast::<String>() {
        Ok(text) => *text,
        Err(payload) => match payload.downcast::<&'static str>() {
            Ok(text) => (*text).to_owned(),
            Err(_) => "(a panic with no text)".to_owned(),
        },
    }
}

fn error_json(e: &LlmError) -> Value {
    json!({"kind": kind_name(e), "text": e.to_string()})
}

fn chunk_json(chunk: &DeltaChunk) -> Value {
    json!({
        "content": chunk.content,
        "reasoning": chunk.reasoning,
        "finish_reason": chunk.finish_reason,
        "usage": chunk.usage,
        "generation_id": chunk.generation_id,
        "model": chunk.model,
    })
}
