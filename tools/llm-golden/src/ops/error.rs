// SPDX-License-Identifier: MIT
//! `error.LlmError`: an `LlmError` built from a recipe, answered as the error outcome its variant
//! name and Display text make. Other areas build their `LlmError` inputs with `build`.
//!
//! A recipe is a one-key object, the key naming the variant:
//!
//! - `{"Status": {"status": u16, "body": <body>, "retry_after": u32 | null}}`, `{"Provider":
//!   <body>}`, with `<body>` a `ParsedErrorBody` as `{"code"?, "error_type"?, "provider_code"?,
//!   "message"}`;
//! - `{"Decode": text}`: the `serde_json::Error` of reading `text` as a `u32`;
//! - `{"Http": {"kind": "Request" | "Builder" | "Decode", "url"?: text}}`: the `reqwest::Error` of
//!   a real request. `Request` is a GET to `url` that cannot connect (`{{dead}}`), `Builder` a GET
//!   to `url`, which does not parse, and `Decode` a GET to a one-shot server of the op's own whose
//!   non-JSON body is read as JSON;
//! - `{"TomlDecode": text}`: the `toml::de::Error` of reading `text`, which is not TOML, as a
//!   table; `{"Io": text}`, `{"Config": text}`, `{"StreamParse": text}`, `{"Stream": text}`;
//! - `{"Garbled": {"model", "raw", "finish_reason"}}`;
//! - `{"Chain": [<AttemptFailure as serde writes it>, ...]}`.

use std::io::{Read, Write};
use std::net::TcpListener;
use std::thread;

use eros_engine_llm::LlmError;
use eros_engine_llm::failure::AttemptFailure;
use eros_engine_llm::openrouter::ParsedErrorBody;
use serde_json::Value;

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "error.LlmError" => Some(outcome(&build(&case.input, ctx, &case.id))),
        _ => None,
    }
}

/// The error outcome of `error`: its variant, and the text the golden holds (all of it, or for
/// `TomlDecode` the part before the TOML message).
fn outcome(error: &LlmError) -> Outcome {
    let text = error.to_string();
    let kind = kind_name(error);
    match error {
        LlmError::TomlDecode(_) => Outcome::err(kind, None, Some("toml parse error: ")),
        _ => Outcome::err(kind, Some(&text), None),
    }
}

pub fn kind_name(error: &LlmError) -> &'static str {
    match error {
        LlmError::Http(_) => "Http",
        LlmError::Status(..) => "Status",
        LlmError::Decode(_) => "Decode",
        LlmError::TomlDecode(_) => "TomlDecode",
        LlmError::Io(_) => "Io",
        LlmError::Config(_) => "Config",
        LlmError::Provider(_) => "Provider",
        LlmError::StreamParse(_) => "StreamParse",
        LlmError::Stream(_) => "Stream",
        LlmError::Garbled { .. } => "Garbled",
        LlmError::Chain { .. } => "Chain",
    }
}

fn string(case_id: &str, value: &Value) -> String {
    value
        .as_str()
        .unwrap_or_else(|| panic!("case {case_id}: {value} is no string"))
        .to_owned()
}

fn optional_string(case_id: &str, value: &Value) -> Option<String> {
    (!value.is_null()).then(|| string(case_id, value))
}

/// A `ParsedErrorBody` from `{"code"?, "error_type"?, "provider_code"?, "message"}`.
pub fn parsed_body(case_id: &str, body: &Value) -> ParsedErrorBody {
    ParsedErrorBody {
        code: optional_string(case_id, &body["code"]),
        error_type: optional_string(case_id, &body["error_type"]),
        provider_code: optional_string(case_id, &body["provider_code"]),
        message: string(case_id, &body["message"]),
    }
}

/// The URL of a server that answers its first request with a 200 whose body is not JSON.
fn serve_not_json_once() -> String {
    const BODY: &str = "not json at all";
    let listener = TcpListener::bind("127.0.0.1:0").expect("bind a port");
    let url = format!(
        "http://{}/",
        listener.local_addr().expect("a local address")
    );
    thread::spawn(move || {
        let Ok((mut stream, _)) = listener.accept() else {
            return;
        };
        let mut head = Vec::new();
        let mut byte = [0u8; 1];
        while !head.ends_with(b"\r\n\r\n") && stream.read(&mut byte).is_ok_and(|n| n == 1) {
            head.push(byte[0]);
        }
        let response = format!(
            "HTTP/1.1 200 OK\r\ncontent-type: text/plain\r\ncontent-length: {}\r\nconnection: close\r\n\r\n{BODY}",
            BODY.len()
        );
        let _ = stream.write_all(response.as_bytes());
    });
    url
}

fn http_error(kind: &str, url: Option<&str>, ctx: &Ctx, case_id: &str) -> reqwest::Error {
    let client = reqwest::Client::new();
    let failed = ctx.block_on(async {
        match (kind, url) {
            ("Request" | "Builder", Some(url)) => client.get(url).send().await.map(|_| ()),
            ("Decode", _) => {
                let response = client.get(serve_not_json_once()).send().await?;
                response.json::<Value>().await.map(|_| ())
            }
            _ => panic!("case {case_id}: no Http recipe of kind {kind:?} with url {url:?}"),
        }
    });
    failed.expect_err("the request was meant to fail")
}

/// The `LlmError` a recipe names.
pub fn build(recipe: &Value, ctx: &Ctx, case_id: &str) -> LlmError {
    let (variant, payload) = recipe
        .as_object()
        .and_then(|object| object.iter().next())
        .unwrap_or_else(|| panic!("case {case_id}: {recipe} is no one-key recipe"));
    match variant.as_str() {
        "Status" => {
            let status = payload["status"]
                .as_u64()
                .and_then(|n| u16::try_from(n).ok())
                .and_then(|n| reqwest::StatusCode::from_u16(n).ok())
                .unwrap_or_else(|| panic!("case {case_id}: no valid status in {payload}"));
            let retry_after = payload["retry_after"]
                .as_u64()
                .map(|n| u32::try_from(n).expect("a u32"));
            LlmError::Status(status, parsed_body(case_id, &payload["body"]), retry_after)
        }
        "Provider" => LlmError::Provider(parsed_body(case_id, payload)),
        "Decode" => LlmError::Decode(
            serde_json::from_str::<u32>(&string(case_id, payload))
                .expect_err("the text was meant not to be a u32"),
        ),
        "Http" => LlmError::Http(http_error(
            &string(case_id, &payload["kind"]),
            optional_string(case_id, &payload["url"]).as_deref(),
            ctx,
            case_id,
        )),
        "TomlDecode" => LlmError::TomlDecode(
            string(case_id, payload)
                .parse::<toml::Table>()
                .expect_err("the text was meant not to be TOML"),
        ),
        "Io" => LlmError::Io(std::io::Error::other(string(case_id, payload))),
        "Config" => LlmError::Config(string(case_id, payload)),
        "StreamParse" => LlmError::StreamParse(string(case_id, payload)),
        "Stream" => LlmError::Stream(string(case_id, payload)),
        "Garbled" => LlmError::Garbled {
            model: string(case_id, &payload["model"]),
            raw: string(case_id, &payload["raw"]),
            finish_reason: optional_string(case_id, &payload["finish_reason"]),
        },
        "Chain" => LlmError::Chain {
            failures: serde_json::from_value::<Vec<AttemptFailure>>(payload.clone())
                .unwrap_or_else(|e| panic!("case {case_id}: bad failures: {e}")),
        },
        other => panic!("case {case_id}: unknown LlmError recipe {other:?}"),
    }
}
