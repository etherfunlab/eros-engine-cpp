// SPDX-License-Identifier: MIT
//! `stream_clean.*`: `StreamCleaner` fed with chunks. A feed is `{"stable": [...], "full_clean":
//! ...}`: `stable()` before the first push and after each push, then `full_clean()` at the end.

use eros_engine_llm::stream_clean::StreamCleaner;
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let input = &case.input;
    match op {
        // `input.chunks`, pushed in order.
        "stream_clean.feed" => {
            let chunks: Vec<&str> = input["chunks"]
                .as_array()
                .unwrap_or_else(|| panic!("case {}: {op} takes `chunks`", case.id))
                .iter()
                .map(|chunk| chunk.as_str().expect("a chunk is a string"))
                .collect();
            Some(Outcome::ok(feed(&chunks)))
        }
        // `input.text` cut in two at each char boundary, from the start to the end, one feed each.
        "stream_clean.feed_every_split" => {
            let text = text(op, case);
            let feeds = (0..=text.len())
                .filter(|cut| text.is_char_boundary(*cut))
                .map(|cut| feed(&[&text[..cut], &text[cut..]]))
                .collect();
            Some(Outcome::ok(Value::Array(feeds)))
        }
        // `input.text` pushed one char at a time.
        "stream_clean.feed_by_char" => {
            let chunks: Vec<String> = text(op, case).chars().map(String::from).collect();
            let chunks: Vec<&str> = chunks.iter().map(String::as_str).collect();
            Some(Outcome::ok(feed(&chunks)))
        }
        _ => None,
    }
}

fn text<'a>(op: &str, case: &'a Case) -> &'a str {
    case.input["text"]
        .as_str()
        .unwrap_or_else(|| panic!("case {}: {op} takes `text`", case.id))
}

fn feed(chunks: &[&str]) -> Value {
    let mut cleaner = StreamCleaner::new();
    let mut stable = vec![cleaner.stable()];
    for chunk in chunks {
        cleaner.push(chunk);
        stable.push(cleaner.stable());
    }
    json!({"stable": stable, "full_clean": cleaner.full_clean()})
}
