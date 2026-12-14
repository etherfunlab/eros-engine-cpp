// SPDX-License-Identifier: MIT
//! `dep.regex_syntax.parse`: what `regex_syntax::parse` 0.8.11 makes of a pattern, which llm reads
//! in `stream_scrub::classify` and `byok::replacement_is_non_growing`. The input is the pattern;
//! the result is the HIR's properties and the HIR itself (`hir_json`), or the error's Display text
//! under the kind `Syntax`.

use regex_syntax::hir::{Class, Hir, HirKind, LookSet};
use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    match op {
        "dep.regex_syntax.parse" => Some(match regex_syntax::parse(super::input_text(op, case)) {
            Ok(hir) => {
                let props = hir.properties();
                Outcome::ok(json!({
                    "minimum_len": props.minimum_len(),
                    "maximum_len": props.maximum_len(),
                    "look_set": look_set_json(props.look_set()),
                    "look_set_prefix": look_set_json(props.look_set_prefix()),
                    "look_set_suffix": look_set_json(props.look_set_suffix()),
                    "explicit_captures_len": props.explicit_captures_len(),
                    "hir": hir_json(&hir),
                }))
            }
            Err(e) => Outcome::err("Syntax", Some(&e.to_string()), None),
        }),
        _ => None,
    }
}

/// The looks of the set by their names, in the order of their bits.
fn look_set_json(set: LookSet) -> Value {
    Value::Array(set.iter().map(|look| json!(format!("{look:?}"))).collect())
}

/// Class ranges as `[[start, end], …]` (code points) when there are at most eight; a larger
/// class as `{"len", "first", "last", "count"}`, `count` summing `end - start + 1` over the ranges.
fn ranges_json(ranges: impl ExactSizeIterator<Item = (u32, u32)> + Clone) -> Value {
    if ranges.len() <= 8 {
        return Value::Array(ranges.map(|(start, end)| json!([start, end])).collect());
    }
    let count: u64 = ranges
        .clone()
        .map(|(start, end)| u64::from(end - start) + 1)
        .sum();
    let all: Vec<(u32, u32)> = ranges.collect();
    json!({
        "len": all.len(),
        "first": [all[0].0, all[0].1],
        "last": [all[all.len() - 1].0, all[all.len() - 1].1],
        "count": count,
    })
}

/// The HIR as `"Empty"`, `{"Literal": text}`, `{"Class": ranges}` (`{"ClassBytes": ranges}` for a
/// byte class other than the empty one `Hir::fail` makes), `{"Look": name}`,
/// `{"Repetition": {min, max, greedy, sub}}`, `{"Capture": {index, name, sub}}`, `{"Concat": […]}`
/// and `{"Alternation": […]}`.
fn hir_json(hir: &Hir) -> Value {
    match hir.kind() {
        HirKind::Empty => json!("Empty"),
        HirKind::Literal(lit) => json!({"Literal": String::from_utf8_lossy(&lit.0)}),
        HirKind::Class(Class::Unicode(cls)) => json!({"Class": ranges_json(
            cls.ranges().iter().map(|r| (u32::from(r.start()), u32::from(r.end())))
        )}),
        HirKind::Class(Class::Bytes(cls)) if cls.ranges().is_empty() => json!({"Class": []}),
        HirKind::Class(Class::Bytes(cls)) => json!({"ClassBytes": ranges_json(
            cls.ranges().iter().map(|r| (u32::from(r.start()), u32::from(r.end())))
        )}),
        HirKind::Look(look) => json!({"Look": format!("{look:?}")}),
        HirKind::Repetition(rep) => json!({"Repetition": {
            "min": rep.min,
            "max": rep.max,
            "greedy": rep.greedy,
            "sub": hir_json(&rep.sub),
        }}),
        HirKind::Capture(cap) => json!({"Capture": {
            "index": cap.index,
            "name": cap.name.as_deref(),
            "sub": hir_json(&cap.sub),
        }}),
        HirKind::Concat(subs) => json!({"Concat": subs.iter().map(hir_json).collect::<Vec<_>>()}),
        HirKind::Alternation(subs) => {
            json!({"Alternation": subs.iter().map(hir_json).collect::<Vec<_>>()})
        }
    }
}
