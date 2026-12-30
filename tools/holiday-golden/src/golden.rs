// SPDX-License-Identifier: MIT
//! The goldens in `server/tests/goldens/holiday/`, one JSON value per line, taken from the crates
//! and not from the table.
//!
//! - `public.jsonl`: `{"country", "region", "days", "digest"}` for every country and region
//!   py-holidays-rs has a map for (`National` is the whole country): how many days have a public
//!   holiday, and FNV-1a over `date`, then each name `holidays_on` gives with a tab before it, then
//!   a new line, for those days in ascending order.
//! - `festivals.jsonl`: `{"year", "days"}` for every year the table has festivals for: each day
//!   with a name where no country is known, as `[date, [name...]]`.
//! - `days.jsonl`: `{"country", "region", "date", "names"}`, `holidays_on` written out: every day
//!   of the shown years with a name, for a few countries and regions, and a few days by themselves.
//! - `zones.jsonl`: `{"zone", "country"}`, what `UserLocale::resolve` gives for each zone chrono-tz
//!   knows and no country.
//! - `codes.jsonl`: `{"countries"}`, then `{"regions"}`: every name that parses.
//! - `resolve.jsonl`: `{"given", "timezone", "country", "region"}`, `UserLocale::resolve` for the
//!   time zone, country and region given.
//! - `upcoming.jsonl`: `{"given", "now", "upcoming"}`, `upcoming` at the Unix second `now` as
//!   `[days ahead, [name...]]`.

use chrono::{DateTime, NaiveDate, Utc};
use chrono_tz::TZ_VARIANTS;
use py_holidays_rs::{CountryCode, SubDivision};
use serde_json::{Value, json};

use crate::digest::Fnv1a;
use crate::holidays::{Calendar, Locale};
use crate::names::{names, parse};
use crate::table::{FESTIVAL_YEARS, days_of};

type Given = (
    Option<&'static str>,
    Option<&'static str>,
    Option<&'static str>,
);

/// Year, month, day.
type Ymd = (i32, u32, u32);

const SHOWN_YEARS: (i32, i32) = (2026, 2027);

/// The countries and regions `days.jsonl` writes the shown years of.
const SHOWN: &[(&str, Option<&str>)] = &[
    ("AU", Some("NT")),
    ("CA", None),
    ("CL", None),
    ("CN", None),
    ("DE", Some("BY")),
    ("ES", Some("CT")),
    ("GB", Some("ENG")),
    ("GR", None),
    ("HK", None),
    ("IN", Some("MH")),
    ("JP", None),
    ("KR", None),
    ("MY", None),
    ("SG", None),
    ("TH", None),
    ("TR", None),
    ("TW", None),
    ("US", None),
    // A region the country lacks: the whole country's days.
    ("US", Some("ENG")),
    ("US", Some("CA")),
];

/// Days `days.jsonl` writes by themselves: the ends of the years the crates and the table have, a
/// joined entry, and labels that are filtered in one country only.
const SINGLE: &[(Option<&str>, Option<&str>, Ymd)] = &[
    (Some("US"), None, (1999, 12, 25)),
    (Some("US"), None, (1999, 12, 31)),
    (Some("US"), None, (2000, 1, 1)),
    (Some("US"), None, (2050, 12, 25)),
    (Some("US"), None, (2050, 12, 31)),
    (Some("US"), None, (2051, 1, 1)),
    (Some("US"), None, (2051, 12, 25)),
    (None, None, (1970, 1, 1)),
    (None, None, (2100, 12, 25)),
    (Some("AU"), Some("NT"), (2033, 12, 26)),
    (Some("JP"), None, (2026, 9, 22)),
    (Some("CL"), None, (2024, 9, 20)),
    (Some("KR"), None, (2025, 1, 27)),
    (Some("MH"), None, (2022, 12, 26)),
    (Some("MH"), None, (2024, 11, 18)),
    (Some("CN"), None, (2015, 9, 3)),
];

/// What `resolve.jsonl` resolves.
const RESOLVED: &[Given] = &[
    (None, None, None),
    (Some(""), Some(" "), Some("")),
    (Some("Asia/Taipei"), None, None),
    (Some(" Asia/Taipei\n"), Some(" TW "), None),
    (Some("\u{3000}Asia/Taipei\u{a0}"), Some(""), None),
    (Some("Asia/Taipei"), Some("XX"), None),
    (Some("Asia/Taipei"), Some("XX"), Some("CA")),
    (Some("Asia/Taipei"), Some("US"), Some("CA")),
    (Some("Asia/Calcutta"), None, None),
    (Some("Asia/Kolkata"), None, None),
    (Some("asia/taipei"), None, None),
    (Some("Not/AZone"), None, None),
    (Some("Not/AZone"), Some("CN"), None),
    (Some("UTC"), None, None),
    (Some("Etc/GMT+8"), Some("us"), None),
    (Some("America/Los_Angeles"), None, Some("CA")),
    (None, Some("US"), Some("CA")),
    (None, Some("US"), Some(" CA ")),
    (None, Some("US"), Some("ca")),
    (None, Some("US"), Some("ZZZ")),
    (None, Some("US"), Some("")),
    (None, Some("US"), Some("National")),
    (None, Some("USA"), None),
    (None, Some("AT"), Some("9")),
    (None, Some("AT"), Some("_9")),
    (None, Some("AD"), Some("07")),
    (None, Some("AD"), Some(" 7")),
    (None, Some("FR"), Some("971")),
    (None, Some("CH"), Some("ZH")),
    (None, Some("IT"), Some("Urbino")),
];

/// What `upcoming.jsonl` looks ahead from: the locale, the UTC date and the hour.
const AHEAD: &[(Given, Ymd, u32)] = &[
    ((Some("Asia/Shanghai"), None, None), (2026, 4, 30), 4),
    ((Some("Asia/Taipei"), Some("TW"), None), (2026, 9, 24), 15),
    ((Some("Asia/Taipei"), Some("TW"), None), (2026, 9, 24), 16),
    (
        (Some("America/Los_Angeles"), Some("US"), None),
        (2026, 9, 24),
        20,
    ),
    (
        (Some("America/Los_Angeles"), Some("US"), Some("CA")),
        (2026, 12, 25),
        7,
    ),
    ((Some("Europe/Berlin"), None, None), (2026, 12, 24), 23),
    ((Some("Europe/London"), None, None), (2050, 12, 26), 12),
    ((Some("Pacific/Kiritimati"), None, None), (2027, 12, 31), 9),
    ((Some("Asia/Kolkata"), Some("XX"), None), (2027, 1, 31), 12),
    ((Some("Asia/Tokyo"), None, None), (2026, 6, 10), 12),
    ((None, Some("CN"), None), (2026, 9, 25), 4),
    ((Some("Not/AZone"), Some("CN"), None), (2026, 9, 25), 4),
];

fn lines(values: impl IntoIterator<Item = Value>) -> String {
    values.into_iter().map(|v| format!("{v}\n")).collect()
}

fn name_of(value: Option<impl std::fmt::Debug>) -> Value {
    value.map_or(Value::Null, |v| Value::String(format!("{v:?}")))
}

fn listed<T: serde::de::DeserializeOwned>(name: Option<&str>) -> Option<T> {
    name.map(|n| parse(n).expect("a listed name"))
}

fn public(calendar: &Calendar) -> String {
    lines(calendar.maps().into_iter().map(|((country, region), days)| {
        let mut digest = Fnv1a::new();
        for date in days.keys() {
            digest.feed(date.to_string().as_bytes());
            for name in calendar.on(*date, listed(Some(&country)), listed(Some(&region))) {
                digest.feed(b"\t");
                digest.feed(name.as_bytes());
            }
            digest.feed(b"\n");
        }
        json!({"country": country, "region": region, "days": days.len(), "digest": digest.hex()})
    }))
}

fn festivals(calendar: &Calendar) -> String {
    lines((FESTIVAL_YEARS.0..=FESTIVAL_YEARS.1).map(|year| {
        let days: Vec<Value> = days_of((year, year))
            .map(|date| (date, calendar.on(date, None, None)))
            .filter(|(_, names)| !names.is_empty())
            .map(|(date, names)| json!([date.to_string(), names]))
            .collect();
        json!({"year": year, "days": days})
    }))
}

fn days(calendar: &Calendar) -> String {
    let line = |country: Option<&str>, region: Option<&str>, date: NaiveDate| {
        let names = calendar.on(
            date,
            listed::<CountryCode>(country),
            listed::<SubDivision>(region),
        );
        json!({"country": country, "region": region, "date": date.to_string(), "names": names})
    };
    let shown = SHOWN.iter().flat_map(|(country, region)| {
        days_of(SHOWN_YEARS)
            .map(move |date| line(Some(country), *region, date))
            .filter(|v| v["names"].as_array().is_some_and(|names| !names.is_empty()))
    });
    let single = SINGLE.iter().map(|(country, region, (y, m, d))| {
        let date = NaiveDate::from_ymd_opt(*y, *m, *d).expect("a valid date");
        line(*country, *region, date)
    });
    lines(shown.chain(single))
}

fn zones() -> String {
    let mut zones: Vec<&str> = TZ_VARIANTS.iter().map(|tz| tz.name()).collect();
    zones.sort_unstable();
    lines(zones.into_iter().map(|zone| {
        let locale = Locale::resolve(Some(zone), None, None);
        json!({"zone": zone, "country": name_of(locale.country)})
    }))
}

fn codes() -> Result<String, String> {
    Ok(lines([
        json!({"countries": names::<CountryCode>()?}),
        json!({"regions": names::<SubDivision>()?}),
    ]))
}

fn resolved() -> String {
    lines(RESOLVED.iter().map(|given| {
        let locale = Locale::resolve(given.0, given.1, given.2);
        json!({
            "given": given,
            "timezone": locale.timezone.map(|tz| tz.name()),
            "country": name_of(locale.country),
            "region": name_of(locale.region),
        })
    }))
}

fn upcoming(calendar: &Calendar) -> String {
    lines(AHEAD.iter().map(|(given, (y, m, d), h)| {
        let now: DateTime<Utc> = NaiveDate::from_ymd_opt(*y, *m, *d)
            .and_then(|date| date.and_hms_opt(*h, 0, 0))
            .expect("a valid instant")
            .and_utc();
        let locale = Locale::resolve(given.0, given.1, given.2);
        json!({
            "given": given,
            "now": now.timestamp(),
            "upcoming": calendar.upcoming(&locale, now),
        })
    }))
}

/// Every golden file's name and text.
pub fn goldens(calendar: &Calendar) -> Result<Vec<(&'static str, String)>, String> {
    Ok(vec![
        ("public.jsonl", public(calendar)),
        ("festivals.jsonl", festivals(calendar)),
        ("days.jsonl", days(calendar)),
        ("zones.jsonl", zones()),
        ("codes.jsonl", codes()?),
        ("resolve.jsonl", resolved()),
        ("upcoming.jsonl", upcoming(calendar)),
    ])
}
