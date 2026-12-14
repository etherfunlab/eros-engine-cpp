// SPDX-License-Identifier: MIT
//! `embedding.*`: the OpenRouter-compatible embeddings client and the read/write router.
//!
//! `embedding.constants` answers `{"OPENROUTER_EMBEDDINGS_URL": …}`.
//!
//! `embedding.EmbedHttpClient::embed_one` and `::embed_batch` take `{"base_url", "api_key",
//! "model", "headers"?: [[name, value], …], "text" | "texts"}`; a vector is answered as
//! `voyage.rs` answers it, a batch as the list of those.
//!
//! The router ops read the config of `{"toml"}` (as `model_config_resolve::config_of` does).
//! `embedding.EmbeddingRouter::from_config_with` builds the router with `{"vars": {name: value}}`
//! standing for the environment (a name it does not hold is unset); `::from_config` reads the
//! process environment, which the case's `env` sets. Both answer `"Ok"` or the `LlmError`: the
//! crate keeps the router's backends to itself, so what a built router is shows through the
//! requests it makes. `::embed_query`, `::embed_document` and `::embed_documents` build it with
//! `vars` and call it with `text` or `texts`, answering as the client ops do.

use eros_engine_llm::embedding::{EmbedHttpClient, EmbeddingRouter, OPENROUTER_EMBEDDINGS_URL};
use eros_engine_llm::model_config::ModelConfig;
use reqwest::header::{HeaderMap, HeaderName, HeaderValue};
use serde_json::{Value, json};

use super::model_config_resolve::config_of;
use super::voyage::{llm_outcome, texts_of, vector_json};
use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "embedding.constants" => Some(Outcome::ok(
            json!({ "OPENROUTER_EMBEDDINGS_URL": OPENROUTER_EMBEDDINGS_URL }),
        )),
        "embedding.EmbedHttpClient::embed_one" => Some(embed_client(case, ctx, false)),
        "embedding.EmbedHttpClient::embed_batch" => Some(embed_client(case, ctx, true)),
        "embedding.EmbeddingRouter::from_config_with" => {
            let config = config_of(case);
            let built = EmbeddingRouter::from_config_with(&config, vars_of(case));
            Some(built_outcome(built))
        }
        "embedding.EmbeddingRouter::from_config" => {
            let config = config_of(case);
            Some(built_outcome(EmbeddingRouter::from_config(&config)))
        }
        "embedding.EmbeddingRouter::embed_query" => Some(embed_router(case, ctx, Call::Query)),
        "embedding.EmbeddingRouter::embed_document" => {
            Some(embed_router(case, ctx, Call::Document))
        }
        "embedding.EmbeddingRouter::embed_documents" => {
            Some(embed_router(case, ctx, Call::Documents))
        }
        _ => None,
    }
}

fn built_outcome(built: Result<EmbeddingRouter, eros_engine_llm::LlmError>) -> Outcome {
    match built {
        Ok(_) => Outcome::ok(json!("Ok")),
        Err(e) => llm_outcome(&e),
    }
}

/// The environment of `{"vars": {name: value}}`.
fn vars_of(case: &Case) -> impl Fn(&str) -> Option<String> {
    let vars = case.input["vars"].clone();
    move |name| vars[name].as_str().map(str::to_owned)
}

fn text_of<'a>(case: &'a Case, field: &str) -> &'a str {
    case.input[field]
        .as_str()
        .unwrap_or_else(|| panic!("case {}: the input takes `{field}`", case.id))
}

fn headers_of(case: &Case) -> HeaderMap {
    let mut headers = HeaderMap::new();
    for pair in case.input["headers"].as_array().into_iter().flatten() {
        let field = |i: usize| {
            pair[i]
                .as_str()
                .unwrap_or_else(|| panic!("case {}: a header is [name, value]", case.id))
        };
        headers.append(
            HeaderName::from_bytes(field(0).as_bytes())
                .unwrap_or_else(|e| panic!("case {}: bad header name: {e}", case.id)),
            HeaderValue::from_str(field(1))
                .unwrap_or_else(|e| panic!("case {}: bad header value: {e}", case.id)),
        );
    }
    headers
}

fn embed_client(case: &Case, ctx: &Ctx, batch: bool) -> Outcome {
    let client = EmbedHttpClient::new(
        text_of(case, "base_url").to_owned(),
        text_of(case, "api_key").to_owned(),
        headers_of(case),
        text_of(case, "model").to_owned(),
    );
    let answer = ctx.block_on(async {
        if batch {
            client
                .embed_batch(&texts_of(case))
                .await
                .map(|vs| Value::Array(vs.iter().map(|v| vector_json(v)).collect()))
        } else {
            client
                .embed_one(text_of(case, "text"))
                .await
                .map(|v| vector_json(&v))
        }
    });
    match answer {
        Ok(value) => Outcome::ok(value),
        Err(e) => llm_outcome(&e),
    }
}

enum Call {
    Query,
    Document,
    Documents,
}

fn embed_router(case: &Case, ctx: &Ctx, call: Call) -> Outcome {
    let config: ModelConfig = config_of(case);
    let router = match EmbeddingRouter::from_config_with(&config, vars_of(case)) {
        Ok(router) => router,
        Err(e) => return llm_outcome(&e),
    };
    let answer = ctx.block_on(async {
        match call {
            Call::Query => router
                .embed_query(text_of(case, "text"))
                .await
                .map(|v| vector_json(&v)),
            Call::Document => router
                .embed_document(text_of(case, "text"))
                .await
                .map(|v| vector_json(&v)),
            Call::Documents => router
                .embed_documents(&texts_of(case))
                .await
                .map(|vs| Value::Array(vs.iter().map(|v| vector_json(v)).collect())),
        }
    });
    match answer {
        Ok(value) => Outcome::ok(value),
        Err(e) => llm_outcome(&e),
    }
}
