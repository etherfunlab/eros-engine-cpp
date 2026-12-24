// SPDX-License-Identifier: MIT
//! The writing areas.
//!
//! `write.float`: `serde_json::to_string` of floats (zmij 1.0.23's text, `null` when not finite).
//! `{"f64": <16 hex digits of the bits>, "text"}` and `{"f32": <8 hex digits>, "text"}` lines for
//! an edge set; then the f64 sweep, a `{"f64_sweep": {"seed", "cases", "chunk"}}` line and
//! `{"f64_chunk", "digest"}` lines, where case `i` is the next random bit pattern when `i` is even
//! and, when odd, the double nearest `<m>e<e>` (`m` below 10 to a power from 1 to 17, `e` from -20
//! to 20, drawn in that order); then every f32, one `{"f32_chunk", "digest"}` line per sign and
//! biased exponent (chunk `256 * sign + exponent`, its 2^23 mantissas in order). A case's output
//! is its text and a new line; a digest is FNV-1a over a chunk's outputs.
//!
//! `write.value` and `write.pretty`: `{"id", "input", "text"}`, the JSON text `input` read as a
//! `Value` and written by `to_string` and by `to_string_pretty`.
//!
//! `write.struct`: `{"id", "text"}`, `to_string` of the probe value the id names (`struct_cases`);
//! the C++ test builds the same values.

use serde::Serialize;
use serde_json::{Value, json};

use crate::digest::{Fnv1a, SplitMix64};

pub const F64_SWEEP_SEED: u64 = 0xF10A_7000_0000_0064;
pub const F64_SWEEP_CASES: u64 = 1_000_000;
pub const F64_SWEEP_CHUNK: u64 = 10_000;

fn f64_edges() -> Vec<f64> {
    let mut edges = vec![
        0.0,
        -0.0,
        1.0,
        -1.0,
        0.1,
        0.2,
        0.3,
        2.0 / 3.0,
        1.5,
        100.0,
        1234.5,
        1e-5,
        1.5e-5,
        1e-6,
        1e-7,
        1.234e-7,
        1e15,
        1e16,
        1e20,
        1e100,
        1e-100,
        9_007_199_254_740_992.0,
        9_007_199_254_740_993.0,
        123_456_789_012_345_680.0,
        f64::MAX,
        f64::MIN,
        f64::MIN_POSITIVE,
        f64::EPSILON,
        5e-324,
        -5e-324,
        2.225_073_858_507_201e-308,
        0.699_999_988_079_071,
        f64::NAN,
        -f64::NAN,
        f64::INFINITY,
        f64::NEG_INFINITY,
    ];
    for p in -22..=22 {
        let x: f64 = format!("1e{p}").parse().expect("a power of ten");
        edges.extend([x, x.next_up(), x.next_down()]);
    }
    edges
}

fn f32_edges() -> Vec<f32> {
    let mut edges = vec![
        0.0,
        -0.0,
        0.7,
        0.1,
        1.0,
        100.0,
        1e-6,
        1e-7,
        1.5e-7,
        1e12,
        1e13,
        16_777_216.0,
        f32::MAX,
        f32::MIN_POSITIVE,
        1e-45,
        f32::NAN,
        f32::INFINITY,
        f32::NEG_INFINITY,
    ];
    for p in -12..=14 {
        let x: f32 = format!("1e{p}").parse().expect("a power of ten");
        edges.extend([x, x.next_up(), x.next_down()]);
    }
    edges
}

pub fn f64_sweep_value(rng: &mut SplitMix64, i: u64) -> f64 {
    if i.is_multiple_of(2) {
        return f64::from_bits(rng.next());
    }
    let digits = 1 + rng.below(17);
    let m = rng.below(10u64.pow(digits as u32));
    let e = rng.below(41) as i64 - 20;
    format!("{m}e{e}").parse().expect("a decimal")
}

fn text_of<T: Serialize>(x: &T) -> String {
    serde_json::to_string(x).expect("a float is written")
}

/// The digest of every f32 of one sign and biased exponent.
fn f32_chunk_digest(chunk: u32) -> String {
    let base = ((chunk / 256) << 31) | ((chunk % 256) << 23);
    let mut digest = Fnv1a::new();
    let mut buffer = Vec::with_capacity(32);
    for mantissa in 0..(1u32 << 23) {
        buffer.clear();
        serde_json::to_writer(&mut buffer, &f32::from_bits(base | mantissa)).expect("written");
        buffer.push(b'\n');
        digest.feed(&buffer);
    }
    digest.hex()
}

pub fn float_golden() -> Result<String, String> {
    let mut text = String::new();
    let mut line = |value: Value| {
        text.push_str(&value.to_string());
        text.push('\n');
    };
    for x in f64_edges() {
        line(json!({"f64": format!("{:016x}", x.to_bits()), "text": text_of(&x)}));
    }
    for x in f32_edges() {
        line(json!({"f32": format!("{:08x}", x.to_bits()), "text": text_of(&x)}));
    }

    line(json!({"f64_sweep": {
        "seed": F64_SWEEP_SEED, "cases": F64_SWEEP_CASES, "chunk": F64_SWEEP_CHUNK,
    }}));
    let mut rng = SplitMix64(F64_SWEEP_SEED);
    for chunk in 0..F64_SWEEP_CASES / F64_SWEEP_CHUNK {
        let mut digest = Fnv1a::new();
        for k in 0..F64_SWEEP_CHUNK {
            let x = f64_sweep_value(&mut rng, chunk * F64_SWEEP_CHUNK + k);
            digest.feed(text_of(&x).as_bytes());
            digest.feed(b"\n");
        }
        line(json!({"f64_chunk": chunk, "digest": digest.hex()}));
    }

    // Every f32: 512 chunks, spread over the machine's threads.
    let threads = std::thread::available_parallelism().map_or(4, |n| n.get());
    let mut digests = vec![String::new(); 512];
    std::thread::scope(|scope| {
        for (t, slots) in digests.chunks_mut(512usize.div_ceil(threads)).enumerate() {
            let first = t * 512usize.div_ceil(threads);
            scope.spawn(move || {
                for (k, slot) in slots.iter_mut().enumerate() {
                    *slot = f32_chunk_digest((first + k) as u32);
                }
            });
        }
    });
    for (chunk, digest) in digests.into_iter().enumerate() {
        line(json!({"f32_chunk": chunk, "digest": digest}));
    }
    Ok(text)
}

fn value_inputs() -> Vec<(&'static str, String)> {
    let mut control = String::from("\"");
    for c in 0u8..0x20 {
        control.push_str(&format!("\\u{c:04x}"));
    }
    control.push('"');
    vec![
        ("null", "null".to_owned()),
        ("scalars", "[true,false,null,0,-1,18446744073709551615,-9223372036854775808]".to_owned()),
        ("key_order", "{\"b\":1,\"a\":{\"d\":2,\"c\":[1,2.5,-0.0]},\"B\":null,\"é\":true,\"aa\":\"x\",\"\":0}".to_owned()),
        ("floats", "[0.1,1e-7,1e16,1e15,0.00001,1.5e-5,123456789012345680,2.5,-1.25e300,5e-324,1.7976931348623157e308,-0.0,0.0,100]".to_owned()),
        ("control_characters", control),
        ("escapes", "\"\\\"\\\\/\\b\\f\\n\\r\\t\\u007f\\u0080\\u2028\\u2029\\ud83d\\ude00é中\"".to_owned()),
        ("empty_containers", "[[],{},[[]],{\"a\":{}},[{}]]".to_owned()),
        ("nested", "{\"a\":[1,[2,[3,{\"b\":[]}]]],\"c\":{\"d\":{\"e\":null}}}".to_owned()),
        ("string_alone", "\"x\"".to_owned()),
        ("empty_object", "{}".to_owned()),
        ("empty_array", "[]".to_owned()),
    ]
}

pub fn value_golden(pretty: bool) -> Result<String, String> {
    let mut text = String::new();
    for (id, input) in value_inputs() {
        let value: Value = serde_json::from_str(&input).map_err(|e| format!("{id}: {e}"))?;
        let written = if pretty {
            serde_json::to_string_pretty(&value)
        } else {
            serde_json::to_string(&value)
        }
        .map_err(|e| e.to_string())?;
        text.push_str(&json!({"id": id, "input": input, "text": written}).to_string());
        text.push('\n');
    }
    Ok(text)
}

fn is_false(b: &bool) -> bool {
    !*b
}

/// Field order, `Option` as `null`, the `skip_serializing_if` forms upstream uses, floats of both
/// widths (not finite: `null`), and a `Value` field (keys in byte order).
#[derive(Serialize)]
struct Frame {
    kind: String,
    n: u32,
    ratio: f64,
    small: f32,
    note: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    skipped: Option<String>,
    #[serde(skip_serializing_if = "Vec::is_empty")]
    list: Vec<i64>,
    #[serde(skip_serializing_if = "is_false")]
    flag: bool,
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    shown: bool,
    meta: Value,
}

/// External tagging.
#[derive(Serialize)]
#[serde(rename_all = "snake_case")]
enum Clothing {
    FullNaked,
    Custom(String),
}

/// Internal tagging, as upstream's SSE frames.
#[derive(Serialize)]
#[serde(tag = "type", rename_all = "snake_case")]
enum Proto {
    Meta {
        session_id: String,
        n: u64,
    },
    Delta {
        text: String,
    },
    #[serde(rename = "done")]
    Done,
    Final {
        #[serde(skip_serializing_if = "Option::is_none")]
        error: Option<String>,
        clothing: Clothing,
    },
}

#[derive(Serialize)]
struct Sides {
    #[serde(skip_serializing_if = "Option::is_none")]
    active: Option<Clothing>,
    #[serde(skip_serializing_if = "Option::is_none")]
    passive: Option<Clothing>,
}

/// Untagged.
#[derive(Serialize)]
#[serde(untagged)]
enum Remain {
    Flag(bool),
    Sides(Sides),
}

#[derive(Serialize)]
struct Action {
    #[serde(rename = "type")]
    kind: String,
    name: Option<String>,
}

/// `flatten` of a struct.
#[derive(Serialize)]
struct View {
    #[serde(flatten)]
    action: Action,
    #[serde(skip_serializing_if = "Option::is_none")]
    response: Option<String>,
}

#[derive(Serialize)]
struct Batch {
    frames: Vec<Proto>,
    empty: Vec<u32>,
    remains: Vec<Remain>,
}

fn struct_cases() -> Vec<(&'static str, String)> {
    fn text<T: Serialize>(value: &T) -> String {
        serde_json::to_string(value).expect("a probe is written")
    }
    let frame = |ratio: f64, small: f32| Frame {
        kind: "k".to_owned(),
        n: 1,
        ratio,
        small,
        note: None,
        skipped: None,
        list: Vec::new(),
        flag: false,
        shown: false,
        meta: json!({"b": 1, "a": [true, null]}),
    };
    vec![
        ("frame.skipped", text(&frame(0.5, 0.7))),
        (
            "frame.full",
            text(&Frame {
                kind: "a\"b\\c\n\u{1}\u{7f}é".to_owned(),
                n: 4_294_967_295,
                ratio: -0.0,
                small: 1e-7,
                note: Some("n".to_owned()),
                skipped: Some(String::new()),
                list: vec![1, -2],
                flag: true,
                shown: true,
                meta: Value::Null,
            }),
        ),
        ("frame.not_finite", text(&frame(f64::NAN, f32::INFINITY))),
        ("frame.large_floats", text(&frame(1e16, 1e13))),
        ("clothing.unit", text(&Clothing::FullNaked)),
        (
            "clothing.newtype",
            text(&Clothing::Custom("jeans".to_owned())),
        ),
        (
            "proto.meta",
            text(&Proto::Meta {
                session_id: "s".to_owned(),
                n: 18_446_744_073_709_551_615,
            }),
        ),
        (
            "proto.delta",
            text(&Proto::Delta {
                text: "line\nnext\u{2028}".to_owned(),
            }),
        ),
        ("proto.done", text(&Proto::Done)),
        (
            "proto.final_without_error",
            text(&Proto::Final {
                error: None,
                clothing: Clothing::FullNaked,
            }),
        ),
        (
            "proto.final_with_error",
            text(&Proto::Final {
                error: Some("e".to_owned()),
                clothing: Clothing::Custom("c".to_owned()),
            }),
        ),
        ("remain.flag", text(&Remain::Flag(true))),
        (
            "remain.sides",
            text(&Remain::Sides(Sides {
                active: None,
                passive: Some(Clothing::FullNaked),
            })),
        ),
        (
            "view.flatten",
            text(&View {
                action: Action {
                    kind: "give".to_owned(),
                    name: None,
                },
                response: Some("accepted".to_owned()),
            }),
        ),
        (
            "batch",
            text(&Batch {
                frames: vec![
                    Proto::Done,
                    Proto::Delta {
                        text: "d".to_owned(),
                    },
                ],
                empty: Vec::new(),
                remains: vec![
                    Remain::Flag(false),
                    Remain::Sides(Sides {
                        active: None,
                        passive: None,
                    }),
                ],
            }),
        ),
    ]
}

pub fn struct_golden() -> Result<String, String> {
    let mut text = String::new();
    for (id, written) in struct_cases() {
        text.push_str(&json!({"id": id, "text": written}).to_string());
        text.push('\n');
    }
    Ok(text)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn zmij_layout_of_the_research_note() {
        assert_eq!(text_of(&1e-7f64), "1e-7");
        assert_eq!(text_of(&1e16f64), "1e+16");
        assert_eq!(text_of(&1e15f64), "1000000000000000.0");
        assert_eq!(text_of(&f64::NAN), "null");
        assert_eq!(text_of(&0.7f32), "0.7");
    }

    #[test]
    fn the_sweep_draws_both_kinds() {
        let mut rng = SplitMix64(F64_SWEEP_SEED);
        let first = f64_sweep_value(&mut rng, 0);
        let second = f64_sweep_value(&mut rng, 1);
        assert!(first.is_nan() || first.to_bits() != 0);
        assert!(second.is_finite());
    }
}
