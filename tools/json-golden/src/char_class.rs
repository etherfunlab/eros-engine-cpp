// SPDX-License-Identifier: MIT
//! `char.alphanumeric`: the code points Rust 1.98.1's `char::is_alphanumeric` accepts, the class
//! that ends a `$NAME` substitution in dotenvy 0.15.7's parser. One line, `{"ranges": [[first,
//! last], …]}`, in ascending order.

use serde_json::json;

pub fn golden() -> Result<String, String> {
    let mut ranges: Vec<(u32, u32)> = Vec::new();
    for c in (0..=0x10_FFFF).filter_map(char::from_u32) {
        if !c.is_alphanumeric() {
            continue;
        }
        let code = u32::from(c);
        match ranges.last_mut() {
            Some(last) if last.1 + 1 == code => last.1 = code,
            _ => ranges.push((code, code)),
        }
    }
    let ranges: Vec<_> = ranges
        .into_iter()
        .map(|(first, last)| json!([first, last]))
        .collect();
    Ok(format!("{}\n", json!({ "ranges": ranges })))
}
