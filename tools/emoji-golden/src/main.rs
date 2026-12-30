// SPDX-License-Identifier: MIT
//! Reads every string emojis 0.9.0 looks up, through the crate's public API, and writes the C++
//! server's emoji table, `server/src/emoji_table.inc`.
//!
//!     emoji-golden [--check-twice]
//!
//! `--check-twice` generates the table two times and fails when the two differ.
//!
//! `emojis::get` looks a string up in a private map. Its keys are each emoji's text and forms of
//! it: with some of its U+FE0F (variation selector 16) or U+20E3 (combining keycap) removed, or
//! with U+FE0F appended. The generator offers `get` every such form of every emoji and keeps those
//! it resolves; the test `every_key_of_the_map_is_found` holds the count to the map's.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use emojis::{Emoji, SkinTone};

const OUTPUT: &str = "server/src/emoji_table.inc";
const LINE_WIDTH: usize = 100;

fn parse_args(args: impl Iterator<Item = String>) -> Result<bool, String> {
    let mut check_twice = false;
    for arg in args {
        match arg.as_str() {
            "--check-twice" => check_twice = true,
            other => return Err(format!("unknown argument {other:?}")),
        }
    }
    Ok(check_twice)
}

fn repository_root() -> Result<PathBuf, String> {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../..")
        .canonicalize()
        .map_err(|e| format!("cannot find the repository root: {e}"))
}

/// Every emoji, skin-tone variants included, by the bytes of its text.
fn all_emojis() -> Vec<&'static Emoji> {
    let mut all: Vec<&'static Emoji> = emojis::iter()
        .flat_map(|e| match e.skin_tones() {
            Some(tones) => tones.collect::<Vec<_>>(),
            None => vec![e],
        })
        .collect();
    all.sort_by_key(|e| e.as_str());
    all.dedup_by_key(|e| e.as_str());
    all
}

/// The forms of `text` the map may hold: every subset of its U+FE0F and U+20E3 removed, and the
/// text with U+FE0F appended.
fn forms(text: &str) -> Vec<String> {
    let chars: Vec<char> = text.chars().collect();
    let optional: Vec<usize> = (0..chars.len())
        .filter(|&i| chars[i] == '\u{FE0F}' || chars[i] == '\u{20E3}')
        .collect();
    let mut out = Vec::new();
    for mask in 0u32..(1 << optional.len()) {
        let removed = |i: usize| {
            optional
                .iter()
                .position(|&at| at == i)
                .is_some_and(|bit| mask & (1 << bit) != 0)
        };
        out.push(
            (0..chars.len())
                .filter(|&i| !removed(i))
                .map(|i| chars[i])
                .collect(),
        );
    }
    out.push(format!("{text}\u{FE0F}"));
    out
}

/// Every string `get` resolves, with the text of the emoji it resolves to.
fn keys(all: &[&'static Emoji]) -> BTreeMap<String, &'static str> {
    let mut keys = BTreeMap::new();
    for e in all {
        for form in forms(e.as_str()) {
            if let Some(found) = emojis::get(&form) {
                keys.insert(form, found.as_str());
            }
        }
    }
    keys
}

/// A C++ string literal: printable ASCII as itself, everything else as a universal character name.
fn literal(text: &str) -> String {
    let mut out = String::from("\"");
    for c in text.chars() {
        match c {
            '"' | '\\' => {
                out.push('\\');
                out.push(c);
            }
            ' '..='~' => out.push(c),
            c if u32::from(c) <= 0xFFFF => write!(out, "\\u{:04X}", u32::from(c)).unwrap(),
            c => write!(out, "\\U{:08X}", u32::from(c)).unwrap(),
        }
    }
    out.push('"');
    out
}

/// `entries` as the body of a braced array, packed into lines of at most `LINE_WIDTH` columns.
fn packed(entries: &[String]) -> String {
    let mut out = String::new();
    let mut line = String::from("   ");
    for entry in entries {
        if line.len() + 1 + entry.len() + 1 > LINE_WIDTH {
            out.push_str(&line);
            out.push('\n');
            line = String::from("   ");
        }
        line.push(' ');
        line.push_str(entry);
        line.push(',');
    }
    out.push_str(&line);
    out.push('\n');
    out
}

/// `inline constexpr std::array<type, N> name = {...};` holding `entries`.
fn array(type_: &str, name: &str, entries: &[String]) -> String {
    format!(
        "inline constexpr std::array<{type_}, {}> {name} = {{\n{}}};\n",
        entries.len(),
        packed(entries)
    )
}

fn generate() -> Result<String, String> {
    let all = all_emojis();
    let index = |text: &str| {
        all.binary_search_by_key(&text, |e| e.as_str())
            .map_err(|_| format!("{text:?} is not an emoji's text"))
    };
    let keys = keys(&all);
    let (mut emoji_texts, mut emoji_bases) = (Vec::new(), Vec::new());
    for e in &all {
        if keys.get(e.as_str()) != Some(&e.as_str()) {
            return Err(format!("{:?} does not resolve to itself", e.as_str()));
        }
        let base = e.with_skin_tone(SkinTone::Default).unwrap_or(e);
        emoji_texts.push(literal(e.as_str()));
        emoji_bases.push(index(base.as_str())?.to_string());
    }
    let (mut alias_texts, mut alias_emojis) = (Vec::new(), Vec::new());
    for (key, found) in &keys {
        if key != found {
            alias_texts.push(literal(key));
            alias_emojis.push(index(found)?.to_string());
        }
    }
    Ok(format!(
        "// SPDX-License-Identifier: MIT\n\
         // Generated by `emoji-golden` (tools/emoji-golden/src/main.rs) from emojis 0.9.0; do not\n\
         // edit. EMOJI_TEXTS holds every emoji's text, by its bytes; EMOJI_BASES the index of each\n\
         // one's base: the emoji with the default skin tone, or itself when it has no skin tones.\n\
         // ALIAS_TEXTS holds every other string `emojis::get` resolves, by its bytes; ALIAS_EMOJIS\n\
         // the index of the emoji each resolves to.\n\
         \n{}\n{}\n{}\n{}",
        array("std::string_view", "EMOJI_TEXTS", &emoji_texts),
        array("std::uint16_t", "EMOJI_BASES", &emoji_bases),
        array("std::string_view", "ALIAS_TEXTS", &alias_texts),
        array("std::uint16_t", "ALIAS_EMOJIS", &alias_emojis),
    ))
}

fn run() -> Result<(), String> {
    let check_twice = parse_args(std::env::args().skip(1))?;
    let root = repository_root()?;
    let text = generate()?;
    if check_twice && generate()? != text {
        return Err("two runs differ".to_owned());
    }
    let path = root.join(OUTPUT);
    fs::write(&path, &text).map_err(|e| format!("cannot write {}: {e}", path.display()))?;
    println!("{OUTPUT}: {} lines", text.lines().count());
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(why) => {
            eprintln!("error: {why}");
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_only_argument_is_check_twice() {
        assert_eq!(parse_args(std::iter::empty()), Ok(false));
        assert_eq!(
            parse_args(["--check-twice".to_owned()].into_iter()),
            Ok(true)
        );
        assert!(parse_args(["--other".to_owned()].into_iter()).is_err());
    }

    // emojis 0.9.0's `src/gen/unicode.rs` builds its map from 5380 strings.
    #[test]
    fn every_key_of_the_map_is_found() {
        assert_eq!(keys(&all_emojis()).len(), 5380);
    }

    #[test]
    fn forms_drop_selectors_and_keycaps_and_add_a_selector() {
        assert_eq!(
            forms("#\u{FE0F}\u{20E3}"),
            [
                "#\u{FE0F}\u{20E3}",
                "#\u{20E3}",
                "#\u{FE0F}",
                "#",
                "#\u{FE0F}\u{20E3}\u{FE0F}"
            ]
        );
    }

    #[test]
    fn literals_escape_everything_but_printable_ascii() {
        assert_eq!(literal("#\u{FE0F}\u{20E3}"), "\"#\\uFE0F\\u20E3\"");
        assert_eq!(literal("\u{1F44D}"), r#""\U0001F44D""#);
    }

    #[test]
    fn packing_keeps_lines_within_the_width() {
        let entries: Vec<String> = (0..100).map(|i| format!("\"x{i}\"")).collect();
        let text = packed(&entries);
        assert!(text.lines().all(|line| line.len() <= LINE_WIDTH));
        assert_eq!(text.matches(',').count(), 100);
    }
}
