// SPDX-License-Identifier: MIT
//! `query`: request targets whose query axum 0.8.9's `Query<T>` reads (serde_urlencoded 0.7.1 over
//! form_urlencoded 1.2.2, under serde_path_to_error), into a struct with one optional field of each
//! kind upstream's queries have.
//!
//! Each line is `{"target", "ok" | "err"}`: the target as sent, then what
//! `Query::<Probe>::try_from_uri` gives, either the fields (null where none; the timestamp as
//! chrono writes it with a `Z`) or the rejection's `{"status", "body"}`.

use axum::extract::Query;
use axum::http::Uri;
use chrono::{DateTime, SecondsFormat, Utc};
use serde::Deserialize;
use serde_json::json;
use uuid::Uuid;

#[derive(Deserialize)]
struct Probe {
    cursor: Option<String>,
    limit: Option<i64>,
    wait: Option<u64>,
    after: Option<Uuid>,
    before: Option<DateTime<Utc>>,
}

const QUERIES: &[&str] = &[
    // Nothing, and pieces without a name or a value.
    "",
    "&",
    "&&limit=5&&",
    "=",
    "=5",
    "limit",
    "cursor",
    "cursor=",
    "limit=",
    "wait=",
    "after=",
    "before=",
    "&=&cursor=a",
    // Splitting.
    "cursor=a&limit=2&wait=3",
    "cursor=a=b=c",
    "cursor=a;limit=2",
    "cursor=a%26limit=2",
    "cursor=a?b",
    "cursor%3Da",
    "?limit=1",
    "limit=1#limit=x",
    "cursor=a%23b",
    // Keys: unknown, other case, percent-encoded, with a plus.
    "limits=x&nope=1&nope=2",
    "Limit=x",
    "%6Cimit=5",
    "li%6dit=5",
    "%6Cimit=x",
    "%6Cimit=5&limit=6",
    "+limit=5",
    "limit+=5",
    "%FF=1&limit=2",
    "limit%00=1",
    // Percent-decoding, `+` and UTF-8.
    "cursor=a+b%20c%2Bd",
    "cursor=%e4%bd%a0%E5%A5%BD",
    "cursor=\u{e9}",
    "cursor=%",
    "cursor=%4",
    "cursor=%zz%4",
    "cursor=%%41",
    "cursor=%2541",
    "cursor=%2",
    "cursor=100%+",
    "cursor=%FF",
    "cursor=a%80b",
    "cursor=%F0%9F%98",
    "cursor=%F0%9F%98%F0%9F%98%80",
    "cursor=%ED%A0%80",
    "cursor=%C0%AF",
    "cursor=%E4%BD",
    "cursor=%EF%BB%BFx",
    "cursor=%00",
    // Repeated keys, also with a bad value before or after.
    "limit=1&limit=2",
    "limit=1&limit=x",
    "limit=x&limit=1",
    "cursor=&cursor=",
    "after=x&after=x",
    "limit=1&wait=x&limit=2",
    "limit=1&limit=2&wait=x",
    // The first error in query order.
    "wait=x&limit=y",
    "limit=y&wait=x",
    "before=x&after=y",
    // `i64`.
    "limit=0",
    "limit=-0",
    "limit=007",
    "limit=-5",
    "limit=+5",
    "limit=%2B5",
    "limit=%2B",
    "limit=-",
    "limit=--5",
    "limit=%2B-5",
    "limit=5+",
    "limit=%205",
    "limit=5.0",
    "limit=1e3",
    "limit=0x10",
    "limit=1_0",
    "limit=null",
    "limit=%D9%A1",
    "limit=%FF",
    "limit=9223372036854775807",
    "limit=9223372036854775808",
    "limit=9223372036854775810",
    "limit=-9223372036854775808",
    "limit=-9223372036854775809",
    "limit=-9223372036854775810",
    "limit=99999999999999999999999",
    "limit=-99999999999999999999999",
    "limit=9223372036854775808x",
    "limit=922337203685477580x",
    "limit=99999999999999999999x",
    "limit=99999999999999999999999x",
    "limit=000000000000000000000000000001",
    // `u64`.
    "wait=0",
    "wait=-1",
    "wait=-0",
    "wait=-",
    "wait=%2B",
    "wait=%2B7",
    "wait=+7",
    "wait=18446744073709551615",
    "wait=18446744073709551616",
    "wait=18446744073709551620",
    "wait=18446744073709551616x",
    "wait=184467440737095516150",
    "wait=abc",
    // `Uuid`.
    "after=67e55044-10b1-426f-9247-bb680e5fe0c8",
    "after=67E5504410B1426F9247BB680E5FE0C8",
    "after=%7B67e55044-10b1-426f-9247-bb680e5fe0c8%7D",
    "after=urn:uuid:67e55044-10b1-426f-9247-bb680e5fe0c8",
    "after=67e55044-10b1-426f-9247-bb680e5fe0c8+",
    "after=abc",
    "after=xyz",
    "after=1-2-3",
    "after=%FF",
    "after=null",
    // `DateTime<Utc>`.
    "before=2026-12-13T06:35:31Z",
    "before=2026-12-13T06:35:31.123456Z",
    "before=2026-12-13T06:35:31.5%2B08:00",
    "before=2026-12-13T06:35:31+08:00",
    "before=2026-12-13T06:35:31+00:00",
    "before=2026-12-13T06:35:31-08:00",
    "before=2026-12-13T06%3A35%3A31Z",
    "before=2026-12-13+06:35:31+Z",
    "before=2026-12-13T06:35:31",
    "before=2026-12-13T06:35:31Zx",
    "before=2026-12-13",
    "before=2026-13-13T06:35:31Z",
    "before=%2B262142-12-31T23:59:59-01:00",
    "before=now",
    "before=1765607731",
    "before=null",
];

const TARGETS: &[&str] = &[
    "/x",
    "/x#limit=5",
    "/x#?limit=5",
    "/x?limit=5#",
    "/x?#limit=5",
    "/x/?limit=5",
    "http://localhost/x?limit=5",
    "http://localhost?limit=5",
    "http://localhost",
    "*",
];

pub fn golden() -> Result<String, String> {
    let targets = TARGETS.iter().map(|t| (*t).to_owned());
    let queries = QUERIES.iter().map(|q| format!("/x?{q}"));
    let mut text = String::new();
    for target in targets.chain(queries) {
        // From bytes, as hyper parses it.
        let uri = Uri::try_from(target.as_bytes()).map_err(|e| format!("{target}: {e}"))?;
        let line = match Query::<Probe>::try_from_uri(&uri) {
            Ok(Query(probe)) => json!({"target": target, "ok": {
                "cursor": probe.cursor,
                "limit": probe.limit,
                "wait": probe.wait,
                "after": probe.after,
                "before": probe
                    .before
                    .map(|t| t.to_rfc3339_opts(SecondsFormat::AutoSi, true)),
            }}),
            Err(e) => json!({"target": target, "err": {
                "status": e.status().as_u16(),
                "body": e.body_text(),
            }}),
        };
        text.push_str(&line.to_string());
        text.push('\n');
    }
    Ok(text)
}
