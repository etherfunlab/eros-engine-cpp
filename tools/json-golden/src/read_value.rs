// SPDX-License-Identifier: MIT
//! `read.value`: arbitrary bytes read as a `serde_json::Value`.
//!
//! Each case line is `{"id", "text" | "hex", "str", "slice", "plain_str", "plain_slice"}`: the input
//! (as text when it is UTF-8, else as hex), then the result of `from_str` (null when the input is
//! not UTF-8) and `from_slice`, first as upstream's executable builds serde_json (`raw_value` on),
//! then as its library crates build it alone (`plain`, off). A result is `{"ok": <compact text>}`
//! or `{"err": <Display>, "category": "syntax" | "eof" | "data"}`.
//!
//! Then the seeded sweep: a `{"sweep": {...}}` line naming the seed, the number of cases, the
//! chunk size, the seed documents and the byte alphabet, and one `{"chunk", "digest"}` line per
//! chunk. Case `i` takes a seed document and applies one to three mutations (see `mutate`); its
//! output is `from_slice`'s result (`raw_value` on) as `ok <text>\n` or
//! `err <category> <Display>\n`, and a chunk's digest is FNV-1a over its cases' outputs.

use serde_json::{Value, json};

use crate::digest::{Fnv1a, SplitMix64, hex};
use crate::plain;

pub const SWEEP_SEED: u64 = 0x05EE_D0F1_50AD_0C55;
pub const SWEEP_CASES: u64 = 100_000;
pub const SWEEP_CHUNK: u64 = 1_000;

const RAW: &str = "$serde_json::private::RawValue";

fn text_cases() -> Vec<(String, Vec<u8>)> {
    let raw =
        |id: &str, value: &str| (id.to_owned(), format!("{{\"{RAW}\":{value}}}").into_bytes());
    let mut cases: Vec<(String, Vec<u8>)> = [
        ("null", "null"),
        ("true_false", "[true,false]"),
        ("empty", ""),
        ("spaces", "   "),
        ("whitespace_around", " \t\r\n {\"a\" : [ 1 , 2 ] } \n\t"),
        ("vertical_tab_is_not_whitespace", "\u{b}1"),
        ("form_feed_is_not_whitespace", "\u{c}1"),
        ("bom", "\u{feff}1"),
        ("nul_after_value", "1\u{0}"),
        ("nul_in_string", "\"a\u{0}b\""),
        ("trailing_value", "1 2"),
        ("trailing_hex", "0x10"),
        ("trailing_garbage_after_object", "{\"a\":1}x"),
        ("ident_short", "nul"),
        ("ident_wrong", "nulx"),
        ("ident_true_short", "tru"),
        ("ident_false_wrong", "fals3"),
        ("unknown_start", "@"),
        ("key_order", "{\"b\":1,\"a\":{\"d\":2,\"c\":[1,2.5,-0.0]},\"B\":null,\"é\":true,\"aa\":\"x\"}"),
        ("duplicate_key_last_wins", "{\"a\":1,\"a\":2}"),
        ("empty_containers", "[[], {}, [[]], {\"\": {}}]"),
        ("trailing_comma_array", "[1,]"),
        ("trailing_comma_object", "{\"a\":1,}"),
        ("missing_comma_array", "[1 2]"),
        ("missing_comma_object", "{\"a\":1 \"b\":2}"),
        ("missing_colon", "{\"a\" 1}"),
        ("key_not_string", "{1:2}"),
        ("key_not_string_after_comma", "{\"a\":1,2:3}"),
        ("comma_first_in_array", "[,1]"),
        ("comma_first_in_object", "{,\"a\":1}"),
        ("eof_in_array", "[1"),
        ("eof_after_comma_array", "[1,"),
        ("eof_in_object", "{\"a\":1"),
        ("eof_after_key", "{\"a\""),
        ("eof_after_colon", "{\"a\":"),
        ("eof_after_comma_object", "{\"a\":1,"),
        ("eof_in_string", "\"abc"),
        ("eof_in_key", "{\"ab"),
        ("integer_zero", "0"),
        ("leading_zero", "01"),
        ("leading_zero_negative", "-01"),
        ("minus_alone", "-"),
        ("minus_letter", "-a"),
        ("dot_no_digits", "1."),
        ("dot_letter", "1.x"),
        ("leading_dot", ".5"),
        ("plus", "+1"),
        ("exponent_eof", "1e"),
        ("exponent_sign_eof", "1e+"),
        ("exponent_letter", "1ex"),
        ("negative_infinity", "-Infinity"),
        ("nan", "NaN"),
        ("negative_zero", "-0"),
        ("negative_zero_float", "-0.0"),
        ("i64_min", "-9223372036854775808"),
        ("below_i64_min", "-9223372036854775809"),
        ("u64_max", "18446744073709551615"),
        ("above_u64_max", "18446744073709551616"),
        ("long_integer", "123456789012345678901234567890"),
        ("long_integer_fraction", "123456789012345678901234567890.5e-3"),
        ("long_fraction", "0.123456789012345678901234567890123"),
        ("not_correctly_rounded", "9007199254740993.0"),
        ("smallest_subnormal_text", "2.4703282292062328e-324"),
        ("max_rounds_out", "1.7976931348623158e308"),
        ("max_f64", "1.7976931348623157e308"),
        ("out_of_range", "1e400"),
        ("negative_out_of_range", "-1e400"),
        ("huge_exponent", "1e999999999999"),
        ("tiny", "1e-400"),
        ("negative_tiny", "-1e-400"),
        ("zero_huge_exponent", "0e999999999999"),
        ("exponent_wraps", "1e2147483648"),
        ("negative_exponent_overflow", "1e-2147483649"),
        ("floats", "[0.1,1e-7,1e16,1e15,0.00001,1.5e-5,123456789012345680,2.5,-1.25e300]"),
        ("escapes", "\"\\\"\\\\\\/\\b\\f\\n\\r\\t\""),
        ("unicode_escapes", "\"\\u00e9\\u4E2D\\u0041\""),
        ("surrogate_pair", "\"\\uD83D\\uDE00\""),
        ("lone_trailing_surrogate", "\"\\udc00\""),
        ("leading_surrogate_then_end", "\"\\ud800\""),
        ("leading_surrogate_then_char", "\"\\ud800x\""),
        ("leading_surrogate_then_other_escape", "\"\\ud800\\u0041\""),
        ("leading_surrogate_then_backslash_n", "\"\\ud800\\n\""),
        ("short_hex_escape", "\"\\u12\""),
        ("bad_hex_escape", "\"\\u12G4\""),
        ("invalid_escape", "\"\\x\""),
        ("escape_at_eof", "\"\\"),
        ("control_character", "\"a\u{1}b\""),
        ("tab_in_string", "\"a\tb\""),
        ("del_and_c1_raw", "\"\u{7f}\u{80}\u{2028}\""),
        ("multibyte_column", "\"é\" x"),
        ("line_and_column", "[\n1,\n2,\n@]"),
        ("crlf_lines", "[\r\n1,\r\n@]"),
        ("raw_utf8", "[\"中文\", \"é\", \"😀\"]"),
        ("nested_response", "{\"id\":\"gen-1\",\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"hi\"}}],\"usage\":{\"cost\":0.00012}}"),
    ]
    .into_iter()
    .map(|(id, text)| (id.to_owned(), text.as_bytes().to_vec()))
    .collect();

    // The recursion limit: 127 nested containers are read, the 128th is refused.
    for (id, depth) in [("depth_127", 127), ("depth_128", 128)] {
        cases.push((
            format!("array_{id}"),
            format!("{}{}", "[".repeat(depth), "]".repeat(depth)).into_bytes(),
        ));
        cases.push((
            format!("object_{id}"),
            format!("{}null{}", "{\"a\":".repeat(depth), "}".repeat(depth)).into_bytes(),
        ));
    }

    // serde_json's `raw_value` key: only the first key of an object, after its escapes.
    cases.extend([
        raw("raw_array", "\"[1, 2]\""),
        raw("raw_string", "\"\\\"x\\\"\""),
        raw("raw_empty", "\"\""),
        raw("raw_inner_syntax_error", "\"[1,\""),
        raw("raw_inner_trailing", "\"1 2\""),
        raw("raw_inner_second_line", "\"[\\n1,\\n@]\""),
        raw(
            "raw_inner_raw",
            &format!("\"{{\\\"{RAW}\\\":\\\"[3]\\\"}}\""),
        ),
        raw("raw_not_a_string", "5"),
        raw("raw_null", "null"),
        raw("raw_object", "{}"),
        raw("raw_bad_string", "\"\\x\""),
        (
            "raw_then_key".to_owned(),
            format!("{{\"{RAW}\":\"1\",\"a\":2}}").into_bytes(),
        ),
        (
            "raw_then_garbage".to_owned(),
            format!("{{\"{RAW}\":\"1\" x}}").into_bytes(),
        ),
        (
            "raw_then_eof".to_owned(),
            format!("{{\"{RAW}\":\"1\"").into_bytes(),
        ),
        (
            "raw_missing_colon".to_owned(),
            format!("{{\"{RAW}\" \"1\"}}").into_bytes(),
        ),
        (
            "raw_second_key".to_owned(),
            format!("{{\"a\":1,\"{RAW}\":\"2\"}}").into_bytes(),
        ),
        (
            "raw_nested".to_owned(),
            format!("[{{\"{RAW}\":\"{{\\\"b\\\":1}}\"}},{{\"c\":{{\"{RAW}\":\"[1,]\"}}}}]")
                .into_bytes(),
        ),
        (
            "raw_escaped_key".to_owned(),
            b"{\"$serde_json::private::RawValu\\u0065\":\"7\"}".to_vec(),
        ),
    ]);
    cases
}

/// Inputs that are not UTF-8, for `from_slice`.
fn byte_cases() -> Vec<(String, Vec<u8>)> {
    [
        ("invalid_utf8_in_string", b"\"\xff\"".to_vec()),
        ("truncated_utf8_in_array", b"[\"\xc3\"]".to_vec()),
        ("invalid_utf8_in_key", b"{\"\xff\":1}".to_vec()),
        ("invalid_utf8_after_escape", b"\"\\n\xe0\x80\"".to_vec()),
        ("invalid_utf8_outside_string", b"\xff".to_vec()),
        ("invalid_utf8_after_value", b"1 \xff".to_vec()),
        ("overlong_encoding", b"\"\xc0\xaf\"".to_vec()),
        ("surrogate_encoded", b"\"\xed\xa0\x80\"".to_vec()),
        (
            "invalid_utf8_in_raw_value",
            [
                format!("{{\"{RAW}\":\"\\\"").as_bytes(),
                b"\xff",
                b"\\\"\"}",
            ]
            .concat(),
        ),
    ]
    .into_iter()
    .map(|(id, bytes)| (id.to_owned(), bytes))
    .collect()
}

/// A result as the golden writes it.
pub fn result(decoded: serde_json::Result<Value>) -> Value {
    match decoded {
        Ok(value) => json!({ "ok": value.to_string() }),
        Err(e) => json!({ "err": e.to_string(), "category": category(&e) }),
    }
}

pub fn category(e: &serde_json::Error) -> &'static str {
    match e.classify() {
        serde_json::error::Category::Syntax => "syntax",
        serde_json::error::Category::Eof => "eof",
        serde_json::error::Category::Data => "data",
        serde_json::error::Category::Io => "io",
    }
}

/// The input field of a case line: the text when it is UTF-8, else hex.
fn input_fields(line: &mut serde_json::Map<String, Value>, bytes: &[u8]) {
    match std::str::from_utf8(bytes) {
        Ok(text) => line.insert("text".to_owned(), json!(text)),
        Err(_) => line.insert("hex".to_owned(), json!(hex(bytes))),
    };
}

/// The seed documents of the sweep: each reading hazard at least once.
fn sweep_docs() -> Vec<Vec<u8>> {
    [
        "{\"a\":[1,2.5,-0,1e400,\"x\\u00e9\\ud83d\\ude00\"],\"b\":{\"c\":null,\"d\":true}}"
            .as_bytes(),
        "[0.1,1e-7,123456789012345678901234,-9223372036854775808,18446744073709551616]".as_bytes(),
        "{\"k\\n\":\"\\\"\\\\\\/\\b\\f\\n\\r\\t\",\"k\":false,\"k\":[[],{}]}".as_bytes(),
        "  [\"中文\", {\"é\": \"\\u4E2D\"}, -0.0, 7]\n".as_bytes(),
        "{\"$serde_json::private::RawValue\":\"[1, {\\\"a\\\": 2}]\"}".as_bytes(),
        "\"plain string with \\u0041 escape\"".as_bytes(),
        "[[[[[[[[{\"deep\":[1,[2,[3]]]}]]]]]]]]".as_bytes(),
    ]
    .iter()
    .map(|d| d.to_vec())
    .collect()
}

/// The bytes a mutation inserts or writes.
fn sweep_alphabet() -> Vec<u8> {
    let mut alphabet = b"{}[]:,\"\\ \t\n\r0123456789-+.eEtrufalsnu".to_vec();
    alphabet.extend_from_slice(&[0x00, 0x01, 0x1f, 0x7f, 0x80, 0xbf, 0xc3, 0xe2, 0xed, 0xff]);
    alphabet
}

/// Case `rng`'s next mutation of a seed document: one to three times, insert a byte of the
/// alphabet at a position, delete the byte at a position, or write a byte of the alphabet over it.
pub fn mutate(rng: &mut SplitMix64, docs: &[Vec<u8>], alphabet: &[u8]) -> Vec<u8> {
    let mut doc = docs[rng.below(docs.len() as u64) as usize].clone();
    let count = 1 + rng.below(3);
    for _ in 0..count {
        let op = rng.below(3);
        if op == 0 || doc.is_empty() {
            let at = rng.below(doc.len() as u64 + 1) as usize;
            let byte = alphabet[rng.below(alphabet.len() as u64) as usize];
            doc.insert(at, byte);
        } else if op == 1 {
            let at = rng.below(doc.len() as u64) as usize;
            doc.remove(at);
        } else {
            let at = rng.below(doc.len() as u64) as usize;
            doc[at] = alphabet[rng.below(alphabet.len() as u64) as usize];
        }
    }
    doc
}

/// A sweep case's output.
pub fn sweep_output(bytes: &[u8]) -> String {
    match serde_json::from_slice::<Value>(bytes) {
        Ok(value) => format!("ok {value}\n"),
        Err(e) => format!("err {} {e}\n", category(&e)),
    }
}

pub fn golden() -> Result<String, String> {
    let mut cases = text_cases();
    cases.extend(byte_cases());
    let inputs: Vec<Vec<u8>> = cases.iter().map(|(_, bytes)| bytes.clone()).collect();
    let plain = plain::run(&inputs)?;

    let mut text = String::new();
    for ((id, bytes), plain) in cases.iter().zip(plain) {
        let mut line = serde_json::Map::new();
        line.insert("id".to_owned(), json!(id));
        input_fields(&mut line, bytes);
        let from_str = std::str::from_utf8(bytes)
            .map_or(Value::Null, |text| result(serde_json::from_str(text)));
        line.insert("str".to_owned(), from_str);
        line.insert("slice".to_owned(), result(serde_json::from_slice(bytes)));
        line.insert("plain_str".to_owned(), plain["str"].clone());
        line.insert("plain_slice".to_owned(), plain["slice"].clone());
        text.push_str(&Value::Object(line).to_string());
        text.push('\n');
    }

    let docs = sweep_docs();
    let alphabet = sweep_alphabet();
    let header = json!({"sweep": {
        "seed": SWEEP_SEED,
        "cases": SWEEP_CASES,
        "chunk": SWEEP_CHUNK,
        "docs": docs.iter().map(|d| hex(d)).collect::<Vec<_>>(),
        "alphabet": hex(&alphabet),
    }});
    text.push_str(&header.to_string());
    text.push('\n');
    let mut rng = SplitMix64(SWEEP_SEED);
    for chunk in 0..SWEEP_CASES / SWEEP_CHUNK {
        let mut digest = Fnv1a::new();
        for _ in 0..SWEEP_CHUNK {
            let doc = mutate(&mut rng, &docs, &alphabet);
            digest.feed(sweep_output(&doc).as_bytes());
        }
        text.push_str(&json!({"chunk": chunk, "digest": digest.hex()}).to_string());
        text.push('\n');
    }
    Ok(text)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn this_build_has_raw_value_on() {
        let value: Value = serde_json::from_str(&format!("{{\"{RAW}\":\"[1, 2]\"}}")).unwrap();
        assert_eq!(value.to_string(), "[1,2]");
    }

    #[test]
    fn case_ids_are_unique() {
        let mut cases = text_cases();
        cases.extend(byte_cases());
        let mut ids: Vec<_> = cases.iter().map(|(id, _)| id.clone()).collect();
        ids.sort();
        let before = ids.len();
        ids.dedup();
        assert_eq!(ids.len(), before);
    }

    #[test]
    fn mutations_are_repeatable() {
        let docs = sweep_docs();
        let alphabet = sweep_alphabet();
        let mut first = SplitMix64(1);
        let mut second = SplitMix64(1);
        for _ in 0..100 {
            assert_eq!(
                mutate(&mut first, &docs, &alphabet),
                mutate(&mut second, &docs, &alphabet)
            );
        }
    }
}
