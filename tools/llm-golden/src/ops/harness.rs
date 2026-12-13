// SPDX-License-Identifier: MIT
//! `harness.*`: the harness's own checks. They run no upstream code.

use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "harness.echo" => Some(Outcome::ok(case.input.clone())),
        "harness.error" => Some(error(&case.input)),
        "harness.fake_chat" => Some(fake_chat(&case.input, ctx)),
        _ => None,
    }
}

fn text<'a>(op: &str, input: &'a Value, field: &str) -> &'a str {
    input[field]
        .as_str()
        .unwrap_or_else(|| panic!("{op}: input.{field} must be a string"))
}

/// `{"kind", "text"?, "text_prefix"?}` as the error outcome it names.
fn error(input: &Value) -> Outcome {
    let optional = |field: &str| {
        input
            .get(field)
            .map(|_| text("harness.error", input, field))
    };
    Outcome::err(
        text("harness.error", input, "kind"),
        optional("text"),
        optional("text_prefix"),
    )
}

/// Posts `input.body` as JSON to `input.url` with a plain reqwest client; returns the status and
/// the body text.
fn fake_chat(input: &Value, ctx: &Ctx) -> Outcome {
    let url = text("harness.fake_chat", input, "url");
    let sent = ctx.block_on(async {
        let response = reqwest::Client::new()
            .post(url)
            .json(&input["body"])
            .send()
            .await?;
        let status = response.status().as_u16();
        Ok::<_, reqwest::Error>((status, response.text().await?))
    });
    match sent {
        Ok((status, body)) => Outcome::ok(json!({"status": status, "body": body})),
        Err(e) => Outcome::err("Request", Some(&e.to_string()), None),
    }
}
