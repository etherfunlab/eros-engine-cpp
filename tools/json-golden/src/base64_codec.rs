// SPDX-License-Identifier: MIT
//! `base64`: the base64 0.22.1 engines upstream uses.
//!
//! The first lines are `{"bytes", "standard", "url_safe"}`: bytes in hex and their text in
//! `STANDARD` and in `URL_SAFE_NO_PAD`. The rest are `{"text", "standard", "url_safe",
//! "either_padding"}`: a text and what `STANDARD`, `URL_SAFE_NO_PAD` and upstream's BYOC engine
//! (URL-safe, padding optional) decode it to, each `{"ok": <hex>}` or `{"err": <the error's
//! Display>}`.

use std::collections::BTreeSet;

use base64::Engine;
use base64::alphabet;
use base64::engine::general_purpose::{STANDARD, URL_SAFE_NO_PAD};
use base64::engine::{DecodePaddingMode, GeneralPurpose, GeneralPurposeConfig};
use serde_json::{Value, json};

use crate::digest::hex;

const EITHER_PADDING: GeneralPurpose = GeneralPurpose::new(
    &alphabet::URL_SAFE,
    GeneralPurposeConfig::new()
        .with_encode_padding(false)
        .with_decode_padding_mode(DecodePaddingMode::Indifferent),
);

const TEXTS: &[&str] = &[
    "",
    "=",
    "==",
    "===",
    "====",
    "A",
    "A=",
    "A==",
    "A===",
    "AA",
    "AA=",
    "AA==",
    "AA===",
    "AAA",
    "AAA=",
    "AAA==",
    "AAAA",
    "AAAA=",
    "AAAA====",
    "AB",
    "AB==",
    "AAB",
    "AAB=",
    "/w==",
    "_w==",
    "_w",
    "_x",
    "+/+/",
    "-_-_",
    "a+b_",
    "=AAA",
    "A=AA",
    "AA=A",
    "AAA=AAAA",
    "AA==AAAA",
    "AAAAA",
    "AAAAAA",
    "AAAAAA==",
    "AAAAAAA",
    "AAAAAAA=",
    "AAAAAAAA",
    "AAAAAAAA\n",
    "AA\n",
    "AA AA",
    " AAAA",
    "AAAA!",
    "AAAA=!",
    "!!!not-base64!!!",
    "\u{e9}AAA",
    "AAAA\u{e9}",
    "AAAAAAAAAAAA\u{e9}=",
    "aGVsbG8",
    "aGVsbG8=",
    "aGVsbG9=",
    "aGVsbG8==",
];

/// Texts of eight symbols and more, tried with one symbol replaced and with their ends cut.
const MUTATED: &[&str] = &["AAAAAAAA", "aGVsbG8gd29ybGQ=", "aGVsbG8gd29ybA=="];

const REPLACEMENTS: &[&str] = &["=", "!", "+", "_", "B", "\u{e9}"];

fn texts() -> Vec<String> {
    let mut seen = BTreeSet::new();
    let mut texts = Vec::new();
    let mut add = |text: String| {
        if seen.insert(text.clone()) {
            texts.push(text);
        }
    };
    for text in TEXTS {
        add((*text).to_owned());
    }
    for text in MUTATED {
        for at in 0..text.len() {
            add(text[..at].to_owned());
            for replacement in REPLACEMENTS {
                add(format!("{}{replacement}{}", &text[..at], &text[at + 1..]));
            }
        }
    }
    texts
}

fn decoded(engine: &GeneralPurpose, text: &str) -> Value {
    match engine.decode(text) {
        Ok(bytes) => json!({"ok": hex(&bytes)}),
        Err(e) => json!({"err": e.to_string()}),
    }
}

pub fn golden() -> Result<String, String> {
    let mut text = String::new();
    // Every byte value, at each place of a group of three.
    let all: Vec<u8> = (0..=255).collect();
    let runs = (0..8).map(|n| all[250..].iter().copied().cycle().take(n).collect());
    let whole = (0..3).map(|skip| all[skip..].to_vec());
    for bytes in runs.chain(whole) {
        let bytes: Vec<u8> = bytes;
        let line = json!({
            "bytes": hex(&bytes),
            "standard": STANDARD.encode(&bytes),
            "url_safe": URL_SAFE_NO_PAD.encode(&bytes),
        });
        text.push_str(&line.to_string());
        text.push('\n');
    }
    for input in texts() {
        let line = json!({
            "text": input,
            "standard": decoded(&STANDARD, &input),
            "url_safe": decoded(&URL_SAFE_NO_PAD, &input),
            "either_padding": decoded(&EITHER_PADDING, &input),
        });
        text.push_str(&line.to_string());
        text.push('\n');
    }
    Ok(text)
}
