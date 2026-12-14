// SPDX-License-Identifier: MIT
//! `dep.reqwest.send`: reqwest 0.12.28 as upstream builds its clients (`connect_timeout(5 s)`,
//! `pool_idle_timeout(300 s)`, the workspace's feature set: no `charset`, so `text()` is
//! `String::from_utf8_lossy` of the body), sending one request and reading the reply with
//! `text()`.
//!
//! The input is `{"url", "userinfo"?, "method"?, "headers"?: [[name, value], …], "body"?}`:
//! `userinfo` goes into the URL after its `://` (a placeholder origin cannot hold it), `method`
//! defaults to `POST`, `body` (text) to empty. The answer is `{"status", "headers", "text"}` (`headers` in the
//! response's iteration order); an error of `send()` or `text()` is the error outcome with the
//! kind reqwest reports (`Builder`, `Request`, `Decode`, …) and the whole Display text.

use std::time::Duration;

use reqwest::Method;
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};
use crate::golden::header_map_json;

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "dep.reqwest.send" => Some(send(case, ctx)),
        _ => None,
    }
}

fn kind(error: &reqwest::Error) -> &'static str {
    if error.is_builder() {
        "Builder"
    } else if error.is_request() {
        "Request"
    } else if error.is_redirect() {
        "Redirect"
    } else if error.is_status() {
        "Status"
    } else if error.is_body() {
        "Body"
    } else if error.is_decode() {
        "Decode"
    } else {
        "Upgrade"
    }
}

fn send(case: &Case, ctx: &Ctx) -> Outcome {
    let input = &case.input;
    let text = |field: &str| -> Option<&str> {
        input.get(field).map(|value| {
            value
                .as_str()
                .unwrap_or_else(|| panic!("case {}: input.{field} is a string", case.id))
        })
    };
    let mut url = text("url")
        .unwrap_or_else(|| panic!("case {}: input.url is missing", case.id))
        .to_owned();
    if let Some(userinfo) = text("userinfo") {
        url = url.replacen("://", &format!("://{userinfo}@"), 1);
    }
    let method = Method::from_bytes(text("method").unwrap_or("POST").as_bytes())
        .unwrap_or_else(|e| panic!("case {}: bad method: {e}", case.id));
    let client = reqwest::Client::builder()
        .connect_timeout(Duration::from_secs(5))
        .pool_idle_timeout(Duration::from_secs(300))
        .build()
        .expect("a client with this configuration builds");
    let mut builder = client
        .request(method, &url)
        .body(text("body").unwrap_or("").to_owned());
    for pair in input
        .get("headers")
        .and_then(Value::as_array)
        .into_iter()
        .flatten()
    {
        let field = |i: usize| {
            pair[i]
                .as_str()
                .unwrap_or_else(|| panic!("case {}: a header is [name, value]", case.id))
        };
        builder = builder.header(field(0), field(1));
    }
    let answer = ctx.block_on(async {
        let response = builder.send().await?;
        let status = response.status().as_u16();
        let headers = header_map_json(response.headers());
        let text = response.text().await?;
        Ok::<_, reqwest::Error>(json!({"status": status, "headers": headers, "text": text}))
    });
    match answer {
        Ok(value) => Outcome::ok(value),
        Err(e) => Outcome::err(kind(&e), Some(&e.to_string()), None),
    }
}
