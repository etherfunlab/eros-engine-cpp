// SPDX-License-Identifier: MIT
//! `dep.reqwest.send`: reqwest 0.12.28 as upstream builds its clients (`connect_timeout(5 s)`,
//! `pool_idle_timeout(300 s)`, the workspace's feature set: no `charset`, so `text()` is
//! `String::from_utf8_lossy` of the body), sending one request and reading the reply with
//! `text()`. The client keeps reqwest's defaults for everything else: proxies from the
//! environment and the redirect policy of at most ten hops.
//!
//! The input is `{"url", "userinfo"?, "method"?, "headers"?: [[name, value], …], "body"?,
//! "env_rewrite"?: {name: template}}`: `userinfo` goes into the URL after its `://` (a
//! placeholder origin cannot hold it), `method` defaults to `POST`, `body` (text) to empty.
//! `env_rewrite` changes variables the case's `env` set before the client is built: each becomes
//! its template with `{authority}` replaced by what follows the `://` of its value, so a proxy
//! variable set from `{{base}}` can carry user information, another scheme, or none. The answer is
//! `{"status", "headers", "text"}` (`headers` in the response's iteration order); an error of
//! `send()` or `text()` is the error outcome with the kind reqwest reports (`Builder`, `Request`,
//! `Decode`, …) and the whole Display text.

use std::env;
use std::time::Duration;

use reqwest::Method;
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};
use crate::golden::header_map_json;

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "dep.reqwest.send" => {
            rewrite_env(case);
            let client = reqwest::Client::builder()
                .connect_timeout(Duration::from_secs(5))
                .pool_idle_timeout(Duration::from_secs(300))
                .build()
                .expect("a client with this configuration builds");
            Some(outcome(send(&client, case, ctx)))
        }
        _ => None,
    }
}

pub(super) fn kind(error: &reqwest::Error) -> &'static str {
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

fn rewrite_env(case: &Case) {
    let Some(rewrites) = case.input.get("env_rewrite").and_then(Value::as_object) else {
        return;
    };
    for (name, template) in rewrites {
        let current = env::var(name).unwrap_or_else(|_| {
            panic!(
                "case {}: env_rewrite of {name}, which env does not set",
                case.id
            )
        });
        let authority = current
            .split_once("://")
            .map_or(current.as_str(), |(_, rest)| rest);
        let template = template
            .as_str()
            .unwrap_or_else(|| panic!("case {}: an env_rewrite template is a string", case.id));
        // SAFETY: as in the runner's `EnvGuard`, which saved this variable (the case's `env`
        // names it) and puts it back after the case; no op is running on another thread.
        unsafe { env::set_var(name, template.replace("{authority}", authority)) };
    }
}

/// The request of `case.input` sent through `client`, and the reply read with `text()`.
pub(super) fn send(
    client: &reqwest::Client,
    case: &Case,
    ctx: &Ctx,
) -> Result<Value, reqwest::Error> {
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
    ctx.block_on(async {
        let response = builder.send().await?;
        let status = response.status().as_u16();
        let headers = header_map_json(response.headers());
        let text = response.text().await?;
        Ok::<_, reqwest::Error>(json!({"status": status, "headers": headers, "text": text}))
    })
}

pub(super) fn outcome(answer: Result<Value, reqwest::Error>) -> Outcome {
    match answer {
        Ok(value) => Outcome::ok(value),
        Err(e) => Outcome::err(kind(&e), Some(&e.to_string()), None),
    }
}
