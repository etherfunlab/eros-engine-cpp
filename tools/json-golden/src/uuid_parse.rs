// SPDX-License-Identifier: MIT
//! `uuid.parse`: `Uuid::parse_str` of uuid 1.26.1, and axum's answer to a `Path<Uuid>` parameter.
//!
//! Each line is `{"input", "ok" | "err", "status", "body"}`: the text parsed, then the UUID
//! hyphenated in lower case or the error's Display, then the status and plain-text body axum
//! 0.8.9 answers a request whose `{session_id}` segment is the input (percent-encoded on the
//! wire), or null for both when the input is not a path segment (empty, or holding `/`).

use axum::Router;
use axum::body::Body;
use axum::extract::Path;
use axum::http::Request;
use axum::routing::get;
use http_body_util::BodyExt;
use serde_json::{Value, json};
use tower::ServiceExt;
use uuid::Uuid;

fn inputs() -> Vec<String> {
    let mut inputs: Vec<String> = [
        "",
        "!",
        "abc",
        "{}",
        "{",
        "67e55044-10b1-426f-9247-bb680e5fe0c8",
        "67E55044-10B1-426F-9247-BB680E5FE0C8",
        "67e5504410b1426f9247bb680e5fe0c8",
        "{67e55044-10b1-426f-9247-bb680e5fe0c8}",
        "urn:uuid:67e55044-10b1-426f-9247-bb680e5fe0c8",
        "URN:UUID:67e55044-10b1-426f-9247-bb680e5fe0c8",
        "urn:uuid:67e5504410b1426f9247bb680e5fe0c8",
        "67e55044-10b1-426f-9247-bb680e5fe0c",
        "67e55044-10b1-426f-9247-bb680e5fe0c8a",
        "67e5504-410b1-426f-9247-bb680e5fe0c8",
        "67e55044-10b1-426f-9247bb680e5fe0c8-",
        "67e55044-10b1-426f-9247-bb680e5fe0cg",
        "67e55044-10b1-426f-9247-bb680e5fe0c-8",
        "67e55044x10b1-426f-9247-bb680e5fe0c8",
        "67e5504410b1426f9247bb680e5fe0-8",
        "67e5504410b1426f9247bb680e5fe0c",
        "67e5504410b1426f9247bb680e5fe0c8a",
        "67e5504410b1426f9247bb680e5fe0cZ",
        "{67e55044-10b1-426f-9247-bb680e5fe0cZ}",
        "{67e55044-10b1-426f-9247-bb680e5fe0c8",
        "67e55044-10b1-426f-9247-bb680e5fe0c8}",
        "urn:uuid:67e55044-10b1-426f-9247-bb680e5fe0cZ",
        "urn:uuid:67e55044-10b1-426f-9247-bb680e5fe0c88",
        "67e55044-10b1-426f-9247-bb680e5fe0c8-67e5",
        "67e55044-10b1-426f-9247-bb680e5fe0c8-67e55044",
        "é7e55044-10b1-426f-9247-bb680e5fe0c8",
        "67e55044-10b1-426f-9247-bb680e5fe0é",
        "67e55044 10b1 426f 9247 bb680e5fe0c8",
        "a/b",
        "--------------------------------",
        "------------------------------------",
        "1-2-3-4-5",
        "1-2-3-4-5-6",
        "123123-123-123123",
        "00000000-0000-0000-0000-000000000000",
    ]
    .iter()
    .map(|s| (*s).to_owned())
    .collect();
    inputs.push("x".repeat(45));
    inputs.push("x".repeat(46));
    inputs.push("a".repeat(46));
    inputs
}

fn percent_encode(text: &str) -> String {
    text.bytes()
        .map(|b| {
            if b.is_ascii_alphanumeric() || b"-._~".contains(&b) {
                (b as char).to_string()
            } else {
                format!("%{b:02X}")
            }
        })
        .collect()
}

async fn path_uuid(Path(id): Path<Uuid>) -> String {
    id.to_string()
}

pub fn golden() -> Result<String, String> {
    let runtime = tokio::runtime::Builder::new_current_thread()
        .build()
        .map_err(|e| e.to_string())?;
    let router = Router::new().route("/x/{session_id}", get(path_uuid));
    let mut text = String::new();
    for input in inputs() {
        let mut line = serde_json::Map::new();
        line.insert("input".to_owned(), json!(input));
        match Uuid::parse_str(&input) {
            Ok(id) => line.insert("ok".to_owned(), json!(id.to_string())),
            Err(e) => line.insert("err".to_owned(), json!(e.to_string())),
        };
        let (status, body) = if input.is_empty() || input.contains('/') {
            (Value::Null, Value::Null)
        } else {
            let request = Request::builder()
                .uri(format!("/x/{}", percent_encode(&input)))
                .body(Body::empty())
                .map_err(|e| e.to_string())?;
            let router = router.clone();
            runtime.block_on(async move {
                let response = router.oneshot(request).await.expect("infallible");
                let status = response.status().as_u16();
                let bytes = response
                    .into_body()
                    .collect()
                    .await
                    .expect("a body")
                    .to_bytes();
                (
                    json!(status),
                    json!(String::from_utf8(bytes.to_vec()).expect("a text body")),
                )
            })
        };
        line.insert("status".to_owned(), status);
        line.insert("body".to_owned(), body);
        text.push_str(&Value::Object(line).to_string());
        text.push('\n');
    }
    Ok(text)
}
