// SPDX-License-Identifier: MIT
//! `dep.sse.parse`: eventsource-stream 0.2.3, which upstream drives with `.eventsource()` on
//! reqwest's byte stream, run over a stream of the case's chunks.
//!
//! The input is `{"chunks": [...], "transport_error_after": n}`. A chunk is a string (its UTF-8) or
//! `{"b64": ...}` (raw bytes, invalid UTF-8 included). `transport_error_after` is optional: the
//! stream delivers its first `n` chunks, then an error item (`TRANSPORT_ERROR`), then the others.
//!
//! The answer is every item the stream yields, in order, until it ends or panics:
//! `{"event": {"event", "data", "id", "retry"}}` (`retry` is a Duration or `null`),
//! `{"error": <the EventStreamError's Display>}`, and last, when the stream panics (a first chunk
//! that starts with a BOM does: the crate cuts the BOM off by byte index 1),
//! `{"panic": <the panic message>}`.

use std::any::Any;
use std::panic::{self, AssertUnwindSafe};

use base64::Engine as _;
use base64::engine::general_purpose::STANDARD;
use eventsource_stream::{Event, Eventsource};
use futures_util::{StreamExt, stream};
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};
use crate::golden::duration_json;

/// The text of the transport error the op injects; the C++ op holds the same.
const TRANSPORT_ERROR: &str = "connection reset by peer";

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "dep.sse.parse" => Some(Outcome::ok(parse(case, ctx))),
        _ => None,
    }
}

fn chunk_bytes(case: &Case, chunk: &Value) -> Vec<u8> {
    if let Some(text) = chunk.as_str() {
        return text.as_bytes().to_vec();
    }
    let b64 = chunk["b64"]
        .as_str()
        .unwrap_or_else(|| panic!("case {}: a chunk is a string or {{\"b64\": ...}}", case.id));
    STANDARD
        .decode(b64)
        .unwrap_or_else(|e| panic!("case {}: bad base64 in a chunk: {e}", case.id))
}

fn event_json(event: &Event) -> Value {
    json!({
        "event": event.event,
        "data": event.data,
        "id": event.id,
        "retry": event.retry.map(duration_json),
    })
}

fn panic_message(payload: Box<dyn Any + Send>) -> String {
    match payload.downcast::<String>() {
        Ok(text) => *text,
        Err(payload) => match payload.downcast::<&str>() {
            Ok(text) => (*text).to_owned(),
            Err(_) => "(a panic with no text)".to_owned(),
        },
    }
}

fn parse(case: &Case, ctx: &Ctx) -> Value {
    let chunks = case.input["chunks"]
        .as_array()
        .unwrap_or_else(|| panic!("case {}: dep.sse.parse takes `chunks`", case.id));
    let error_after = case.input["transport_error_after"]
        .as_u64()
        .map(|n| usize::try_from(n).expect("a chunk count"));
    let mut items: Vec<Result<Vec<u8>, String>> = Vec::new();
    for (index, chunk) in chunks.iter().enumerate() {
        if error_after == Some(index) {
            items.push(Err(TRANSPORT_ERROR.to_owned()));
        }
        items.push(Ok(chunk_bytes(case, chunk)));
    }
    if error_after == Some(chunks.len()) {
        items.push(Err(TRANSPORT_ERROR.to_owned()));
    }

    let mut events = stream::iter(items).eventsource();
    let mut answer: Vec<Value> = Vec::new();
    // The default hook would print each panic the stream is meant to have.
    let hook = panic::take_hook();
    panic::set_hook(Box::new(|_| {}));
    let outcome = panic::catch_unwind(AssertUnwindSafe(|| {
        ctx.block_on(async {
            while let Some(item) = events.next().await {
                answer.push(match item {
                    Ok(event) => json!({"event": event_json(&event)}),
                    Err(e) => json!({"error": e.to_string()}),
                });
            }
        });
    }));
    panic::set_hook(hook);
    if let Err(payload) = outcome {
        answer.push(json!({"panic": panic_message(payload)}));
    }
    Value::Array(answer)
}
