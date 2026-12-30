// SPDX-License-Identifier: MIT
//! The goldens in `core/tests/goldens/tz/`, one JSON value per line.
//!
//! A sample is what chrono gives for the Unix second `t` in a zone, `utc.with_timezone(&tz)`, as
//! the array `[t, year, month, day, hour, minute, second, weekday, offset, abbreviation, date]`:
//! the local fields as chrono's `Datelike` and `Timelike` read them, the weekday as
//! `num_days_from_monday`, the offset as `local_minus_utc`, the abbreviation as the offset's
//! Display, and the date as `date_naive()`'s Display, or null where `date_naive` panics (a local
//! date beyond chrono's range). A digest is FNV-1a over the samples' text, each followed by a new
//! line.
//!
//! - `zones.jsonl`: first `{"instants": [t...]}`, the instants sampled in every zone (fixed ones,
//!   chrono's range ends among them, then seeded random ones within the scanned years); then one
//!   line per zone chrono-tz knows, in byte order of the name, `{"zone", "transitions",
//!   "transitions_digest", "instants_digest", "locals_digest"}`: how many transitions the zone
//!   has, the digest of the samples one second before, at and one second after each transition in
//!   ascending order, the digest of the samples at the instants, and the digest of the local
//!   samples around each transition.
//!   A local sample is what `tz.from_local_datetime` gives for the local time `l` seconds after
//!   1970-01-01T00:00:00, `[l, earliest, latest]` with the instants in Unix seconds, or null for
//!   none. Around a transition they are taken at the first and the last second it skips or repeats,
//!   one second outside of each, and half-way.
//! - `samples.jsonl`: `{"zone", "sample"}`, the samples behind the digests written out for a few
//!   zones with unusual rules, at the instants and around their transitions from 2025 to 2027.
//! - `names.jsonl`: `{"name", "parsed"}` with the parsed zone's name, or `{"name", "error"}` with
//!   the parse error's Display, for names chrono-tz accepts and refuses.

use std::fmt::Write as _;
use std::panic;

use chrono::{DateTime, Datelike, NaiveDate, Offset, TimeZone, Timelike, Utc};
use chrono_tz::Tz;

use crate::digest::{Fnv1a, SplitMix64};
use crate::scan::{SCAN_FROM, SCAN_TO, Zone};

const RANDOM_SEED: u64 = 0x7A00_0000_0000_0010;
const RANDOM_INSTANTS: usize = 8;

/// The zones whose samples `samples.jsonl` writes out.
const SHOWN: [&str; 14] = [
    "America/Chicago",
    "America/St_Johns",
    "Asia/Singapore",
    "Asia/Taipei",
    "Asia/Kathmandu",
    "Australia/Lord_Howe",
    "Africa/Casablanca",
    "Europe/Dublin",
    "Antarctica/Troll",
    "Pacific/Apia",
    "Pacific/Kiritimati",
    "Etc/GMT+12",
    "America/Los_Angeles",
    "UTC",
];

/// Names to parse: zones, aliases, and names chrono-tz refuses.
const NAMES: [&str; 30] = [
    "Mars/Olympus",
    "",
    "UTC",
    "utc",
    "Etc/UTC",
    "Z",
    "GMT",
    "GMT+8",
    "Etc/GMT+8",
    "Etc/GMT-14",
    "Etc/GMT-15",
    "Asia/Singapore",
    "Singapore",
    "Asia/Taipei",
    " Asia/Taipei",
    "Asia/Taipei ",
    "asia/taipei",
    "ASIA/TAIPEI",
    "Asia/Taipei\0",
    "Asia/",
    "Asia",
    "America/Chicago/",
    "US/Central",
    "US/Pacific-New",
    "Asia/Calcutta",
    "Europe/Kiev",
    "Europe/Kyiv",
    "EST5EDT",
    "localtime",
    "+08:00",
];

/// The fixed instants: chrono's range ends, signed and far-future years, and a few dates around
/// the scanned years.
fn fixed_instants() -> Vec<i64> {
    let at = |y, m, d, h, mi, s| {
        NaiveDate::from_ymd_opt(y, m, d)
            .and_then(|date| date.and_hms_opt(h, mi, s))
            .expect("a valid date and time")
            .and_utc()
            .timestamp()
    };
    vec![
        DateTime::<Utc>::MIN_UTC.timestamp(),
        at(-1, 6, 15, 12, 0, 0),
        at(0, 6, 15, 12, 0, 0),
        at(1, 1, 1, 0, 0, 0),
        at(1000, 6, 15, 12, 0, 0),
        SCAN_FROM,
        at(1900, 1, 1, 0, 0, 0),
        at(1970, 1, 1, 0, 0, 0),
        at(2000, 2, 29, 12, 0, 0),
        at(2026, 12, 15, 12, 0, 0),
        at(2099, 12, 31, 23, 59, 59),
        at(2100, 7, 1, 0, 0, 0),
        SCAN_TO,
        at(2500, 1, 1, 0, 0, 0),
        at(9999, 12, 31, 23, 59, 59),
        at(10000, 1, 1, 0, 0, 0),
        at(262_000, 6, 15, 12, 0, 0),
        DateTime::<Utc>::MAX_UTC.timestamp(),
    ]
}

pub fn instants() -> Vec<i64> {
    let mut all = fixed_instants();
    let mut rng = SplitMix64(RANDOM_SEED);
    let width = u64::try_from(SCAN_TO - SCAN_FROM).expect("SCAN_TO is after SCAN_FROM");
    for _ in 0..RANDOM_INSTANTS {
        all.push(SCAN_FROM + i64::try_from(rng.below(width)).expect("below the width"));
    }
    all
}

/// `date_naive()`'s Display, or None where it panics.
fn local_date(local: &DateTime<Tz>) -> Option<String> {
    let hook = panic::take_hook();
    panic::set_hook(Box::new(|_| {}));
    let date = panic::catch_unwind(|| local.date_naive().to_string()).ok();
    panic::set_hook(hook);
    date
}

pub fn sample(tz: Tz, t: i64) -> String {
    let utc = DateTime::from_timestamp(t, 0).expect("the instant is within chrono's range");
    let local = utc.with_timezone(&tz);
    let date = local_date(&local).map_or_else(|| "null".to_owned(), |d| format!("\"{d}\""));
    format!(
        "[{t},{},{},{},{},{},{},{},{},\"{}\",{date}]",
        local.year(),
        local.month(),
        local.day(),
        local.hour(),
        local.minute(),
        local.second(),
        local.weekday().num_days_from_monday(),
        local.offset().fix().local_minus_utc(),
        local.offset(),
    )
}

/// The instants around each transition: one second before, at, one second after.
fn around(zone: &Zone) -> impl Iterator<Item = i64> + '_ {
    zone.transitions
        .iter()
        .flat_map(|(t, _)| [t - 1, *t, t + 1])
}

fn digest(tz: Tz, instants: impl Iterator<Item = i64>) -> String {
    let mut digest = Fnv1a::new();
    for t in instants {
        digest.feed(sample(tz, t).as_bytes());
        digest.feed(b"\n");
    }
    digest.hex()
}

fn local_sample(tz: Tz, l: i64) -> String {
    let local = DateTime::from_timestamp(l, 0)
        .expect("the local time is within chrono's range")
        .naive_utc();
    let result = tz.from_local_datetime(&local);
    let secs = |t: Option<DateTime<Tz>>| {
        t.map_or_else(|| "null".to_owned(), |t| t.timestamp().to_string())
    };
    format!(
        "[{l},{},{}]",
        secs(result.earliest()),
        secs(result.latest())
    )
}

/// The local times around each transition, those it skips or repeats among them.
fn locals_around(tz: Tz, zone: &Zone) -> impl Iterator<Item = i64> + '_ {
    let offset = move |t: i64| {
        let utc = DateTime::from_timestamp(t, 0).expect("the instant is within chrono's range");
        i64::from(utc.with_timezone(&tz).offset().fix().local_minus_utc())
    };
    zone.transitions.iter().flat_map(move |(t, _)| {
        let (before, after) = (t + offset(t - 1), t + offset(*t));
        let (first, end) = (before.min(after), before.max(after));
        [first - 1, first, first + (end - first) / 2, end - 1, end]
    })
}

fn locals_digest(tz: Tz, zone: &Zone) -> String {
    let mut digest = Fnv1a::new();
    for l in locals_around(tz, zone) {
        digest.feed(local_sample(tz, l).as_bytes());
        digest.feed(b"\n");
    }
    digest.hex()
}

/// A JSON string: `"` and `\` escaped, control characters as `\u00XX`.
pub fn json_string(text: &str) -> String {
    let mut out = String::from("\"");
    for c in text.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            c if u32::from(c) < 0x20 => write!(out, "\\u{:04x}", u32::from(c)).unwrap(),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

fn list(values: &[i64]) -> String {
    let items: Vec<String> = values.iter().map(ToString::to_string).collect();
    format!("[{}]", items.join(","))
}

/// `zones.jsonl` for `zones`, given as (zone, scan) in byte order of the name.
pub fn zones_golden(zones: &[(Tz, &Zone)]) -> String {
    let instants = instants();
    let mut out = format!("{{\"instants\":{}}}\n", list(&instants));
    for (tz, zone) in zones {
        writeln!(
            out,
            "{{\"zone\":{},\"transitions\":{},\"transitions_digest\":\"{}\",\"instants_digest\":\"{}\",\"locals_digest\":\"{}\"}}",
            json_string(tz.name()),
            zone.transitions.len(),
            digest(*tz, around(zone)),
            digest(*tz, instants.iter().copied()),
            locals_digest(*tz, zone),
        )
        .unwrap();
    }
    out
}

/// `samples.jsonl` for the zones of `SHOWN`, out of `zones` as `zones_golden` takes them.
pub fn samples_golden(zones: &[(Tz, &Zone)]) -> Result<String, String> {
    // 2025-01-01T00:00:00Z and 2028-01-01T00:00:00Z.
    const FROM: i64 = 1_735_689_600;
    const TO: i64 = 1_830_297_600;
    let instants = instants();
    let mut out = String::new();
    for name in SHOWN {
        let (tz, zone) = zones
            .iter()
            .find(|(tz, _)| tz.name() == name)
            .ok_or_else(|| format!("no zone {name}"))?;
        let tz = *tz;
        let near = around(zone).filter(|t| (FROM..TO).contains(t));
        for t in instants.iter().copied().chain(near) {
            writeln!(
                out,
                "{{\"zone\":{},\"sample\":{}}}",
                json_string(name),
                sample(tz, t)
            )
            .unwrap();
        }
    }
    Ok(out)
}

pub fn names_golden() -> String {
    let mut out = String::new();
    for name in NAMES {
        match name.parse::<Tz>() {
            Ok(tz) => writeln!(
                out,
                "{{\"name\":{},\"parsed\":{}}}",
                json_string(name),
                json_string(tz.name())
            ),
            Err(e) => writeln!(
                out,
                "{{\"name\":{},\"error\":{}}}",
                json_string(name),
                json_string(&e.to_string())
            ),
        }
        .unwrap();
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_sample_is_chronos_local_reading() {
        // 2026-03-08T07:59:59Z, a second before Chicago springs forward.
        assert_eq!(
            sample(chrono_tz::America::Chicago, 1_772_956_799),
            "[1772956799,2026,3,8,1,59,59,6,-21600,\"CST\",\"2026-03-08\"]"
        );
    }

    #[test]
    fn a_local_date_beyond_chronos_range_is_null() {
        let min = DateTime::<Utc>::MIN_UTC.timestamp();
        assert!(sample(chrono_tz::America::Chicago, min).ends_with(",null]"));
        assert!(sample(chrono_tz::UTC, min).ends_with(",\"-262143-01-01\"]"));
    }

    #[test]
    fn a_local_sample_is_what_the_local_time_names() {
        // Chicago, 2026: 02:30 on 8 March is skipped, 01:30 on 1 November comes twice.
        let chicago = chrono_tz::America::Chicago;
        assert_eq!(
            local_sample(chicago, 1_772_937_000),
            "[1772937000,null,null]"
        );
        assert_eq!(
            local_sample(chicago, 1_793_496_600),
            "[1793496600,1793514600,1793518200]"
        );
    }

    #[test]
    fn json_strings_escape_quotes_backslashes_and_controls() {
        assert_eq!(json_string("a\"b\\c\0"), "\"a\\\"b\\\\c\\u0000\"");
    }
}
