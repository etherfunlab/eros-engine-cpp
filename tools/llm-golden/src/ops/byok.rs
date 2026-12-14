// SPDX-License-Identifier: MIT
//! `byok.*` transport: the audit slug, the address guard, and requests through the client every
//! BYOK hop posts through.
//!
//! - `byok.audit_slug`: `input` is the slug.
//! - `byok.address_allowed`: `input` is an IP address as `IpAddr` parses it.
//! - `byok.build_http`: `input` is `dep.reqwest.send`'s (no `env_rewrite`) plus
//!   `"allow_private_network"`; the answer is that op's, through `build_http(allow)`.
//! - `byok.build_http.refusal`: the same request, which must fail; the answer is `{"kind", "text",
//!   "guard"}`, `guard` telling whether the error's source chain holds the address guard's
//!   refusal (`destination address not allowed`), as upstream's loopback test reads it.

use std::net::IpAddr;

use eros_engine_llm::byok;
use serde_json::json;

use super::dep_reqwest;
use super::input_text;
use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "byok.audit_slug" => Some(Outcome::ok(json!(byok::audit_slug(input_text(op, case))))),
        "byok.address_allowed" => {
            let ip: IpAddr = input_text(op, case)
                .parse()
                .unwrap_or_else(|e| panic!("case {}: not an IP address: {e}", case.id));
            Some(Outcome::ok(json!(byok::address_allowed(ip))))
        }
        "byok.build_http" => Some(dep_reqwest::outcome(dep_reqwest::send(
            &client(case),
            case,
            ctx,
        ))),
        "byok.build_http.refusal" => {
            let err = dep_reqwest::send(&client(case), case, ctx)
                .err()
                .unwrap_or_else(|| panic!("case {}: the request must fail", case.id));
            let mut chain = String::new();
            let mut cur: Option<&(dyn std::error::Error + 'static)> = Some(&err);
            while let Some(e) = cur {
                chain.push_str(&e.to_string());
                chain.push('\n');
                cur = e.source();
            }
            Some(Outcome::ok(json!({
                "kind": dep_reqwest::kind(&err),
                "text": err.to_string(),
                "guard": chain.contains("destination address not allowed"),
            })))
        }
        _ => None,
    }
}

fn client(case: &Case) -> reqwest::Client {
    let allow = case.input["allow_private_network"]
        .as_bool()
        .unwrap_or_else(|| panic!("case {}: input.allow_private_network is a bool", case.id));
    byok::build_http(allow)
}
