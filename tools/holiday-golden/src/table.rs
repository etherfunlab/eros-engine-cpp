// SPDX-License-Identifier: MIT
//! Writes `server/src/prompt/holiday_table.inc`.
//!
//! A day is counted from 1970-01-01, as a `std::uint16_t`. The arrays, in order: `FESTIVAL_NAMES`
//! and `FESTIVALS`, the traditional festivals as (day, name index) by day; `LABELS`, the names of
//! public holidays; `SERIES_DAYS` and `SERIES`, the distinct sets of days a name falls on, one
//! after another, each ascending, `SERIES[i]` to `SERIES[i + 1]` being set `i`; `ITEMS` and
//! `CALENDARS`, the distinct calendars, laid out the same way, each a list of (label index, series
//! index); `COUNTRIES` and `REGIONS`, every name a request may give, in byte order; `REGION_CALENDARS`,
//! (country, region, calendar) indices by country and region; `ZONE_COUNTRIES`, the country of a
//! time zone, in byte order of the zone. The names of one day are those of the calendar's items
//! whose series holds it, in the order of the items. The including file declares `Festival`,
//! `Item`, `RegionCalendar` and `ZoneCountry`.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::{Display, Write as _};
use std::hash::Hash;

use chrono::NaiveDate;
use chrono_tz::TZ_VARIANTS;
use py_holidays_rs::{CountryCode, SubDivision};

use crate::holidays::{Calendar, Public, country_of};
use crate::names::names;

/// The years whose public holidays the table holds: all that py-holidays-rs has.
pub const PUBLIC_YEARS: (i32, i32) = (2000, 2050);
/// The years whose festivals the table holds, from the clock's epoch on.
pub const FESTIVAL_YEARS: (i32, i32) = (1970, 2100);

const LINE_WIDTH: usize = 100;

/// The days of `years`, both ends included.
pub fn days_of(years: (i32, i32)) -> impl Iterator<Item = NaiveDate> {
    NaiveDate::from_ymd_opt(years.0, 1, 1)
        .expect("a valid year")
        .iter_days()
        .take_while(move |d| chrono::Datelike::year(d) <= years.1)
}

fn day_number(date: NaiveDate) -> Result<u16, String> {
    u16::try_from((date - NaiveDate::default()).num_days())
        .map_err(|_| format!("{date} does not fit the table"))
}

/// Gives each distinct value the next index.
struct Pool<T> {
    values: Vec<T>,
    index: std::collections::HashMap<T, usize>,
}

impl<T: Clone + Eq + Hash> Pool<T> {
    fn new() -> Self {
        Self {
            values: Vec::new(),
            index: std::collections::HashMap::new(),
        }
    }

    fn add(&mut self, value: T) -> usize {
        *self.index.entry(value.clone()).or_insert_with(|| {
            self.values.push(value);
            self.values.len() - 1
        })
    }
}

/// The names of `public`, in an order that every one of its days keeps. Of the names free to come
/// next it takes the first in byte order.
fn ordered(public: &Public) -> Result<Vec<&str>, String> {
    let mut before: BTreeMap<&str, BTreeSet<&str>> = BTreeMap::new();
    for names in public.values() {
        for (i, name) in names.iter().enumerate() {
            let earlier = names[..i].iter().map(String::as_str);
            before.entry(name).or_default().extend(earlier);
        }
    }
    let mut order = Vec::with_capacity(before.len());
    while !before.is_empty() {
        let next = before
            .iter()
            .find(|(_, earlier)| earlier.is_empty())
            .map(|(name, _)| *name)
            .ok_or("two days give the same names in different orders")?;
        before.remove(next);
        for earlier in before.values_mut() {
            earlier.remove(next);
        }
        order.push(next);
    }
    Ok(order)
}

fn string_literal(text: &str) -> Result<String, String> {
    if text.chars().any(char::is_control) {
        return Err(format!("control character in {text:?}"));
    }
    Ok(format!(
        "\"{}\"",
        text.replace('\\', "\\\\").replace('"', "\\\"")
    ))
}

fn write_array(out: &mut String, ty: &str, name: &str, values: &[impl Display]) {
    write!(
        out,
        "\ninline constexpr std::array<{ty}, {}> {name} = {{\n",
        values.len()
    )
    .unwrap();
    let mut line = String::new();
    for value in values {
        let value = value.to_string();
        if !line.is_empty() && 4 + line.len() + 1 + value.len() + 1 > LINE_WIDTH {
            writeln!(out, "    {line}").unwrap();
            line.clear();
        }
        if !line.is_empty() {
            line.push(' ');
        }
        line.push_str(&value);
        line.push(',');
    }
    writeln!(out, "    {line}\n}};").unwrap();
}

fn position(names: &[&str], name: &str) -> usize {
    names.binary_search(&name).expect("a listed name")
}

/// The text of the table.
pub fn table(calendar: &Calendar) -> Result<String, String> {
    let mut festival_names: Pool<String> = Pool::new();
    let mut festivals = Vec::new();
    for date in days_of(FESTIVAL_YEARS) {
        if let Some(name) = calendar.festival(date) {
            let name = festival_names.add(name);
            festivals.push(format!("Festival{{{}, {name}}}", day_number(date)?));
        }
    }

    let mut labels: Pool<String> = Pool::new();
    let mut series: Pool<Vec<u16>> = Pool::new();
    let mut calendars: Pool<Vec<(usize, usize)>> = Pool::new();
    let countries = names::<CountryCode>()?;
    let regions = names::<SubDivision>()?;
    let mut region_calendars = Vec::new();
    for ((country, region), public) in calendar.maps() {
        let mut days: BTreeMap<&str, Vec<u16>> = BTreeMap::new();
        for (date, names) in public {
            let year = chrono::Datelike::year(date);
            if !(PUBLIC_YEARS.0..=PUBLIC_YEARS.1).contains(&year) {
                return Err(format!("{country} {region} has {date}"));
            }
            for name in names {
                days.entry(name).or_default().push(day_number(*date)?);
            }
        }
        let items = ordered(public)
            .map_err(|e| format!("{country} {region}: {e}"))?
            .into_iter()
            .map(|name| (labels.add(name.to_owned()), series.add(days[name].clone())))
            .collect();
        region_calendars.push((
            position(&countries, &country),
            position(&regions, &region),
            calendars.add(items),
        ));
    }
    region_calendars.sort_unstable();

    let mut zones: Vec<(&str, usize)> = TZ_VARIANTS
        .iter()
        .filter_map(|tz| {
            let country = format!("{:?}", country_of(*tz)?);
            Some((tz.name(), position(&countries, &country)))
        })
        .collect();
    zones.sort_unstable();

    let mut out = format!(
        "// SPDX-License-Identifier: MIT\n\
         // Generated by `holiday-golden` (tools/holiday-golden/src/table.rs) from tyme4rs 1.5.0,\n\
         // py-holidays-rs 0.1.3 and iso-rs 0.2.0; do not edit. The layout is described there.\n\
         // Public holidays: {} to {}, every year py-holidays-rs has. Traditional festivals: {} to\n\
         // {}. A day outside those years is not in the table.\n",
        PUBLIC_YEARS.0, PUBLIC_YEARS.1, FESTIVAL_YEARS.0, FESTIVAL_YEARS.1
    );
    let quoted = |names: &[String]| -> Result<Vec<String>, String> {
        names.iter().map(|n| string_literal(n)).collect()
    };
    let plain =
        |names: &[&str]| -> Vec<String> { names.iter().map(|n| format!("\"{n}\"")).collect() };
    let text = "std::string_view";
    write_array(
        &mut out,
        text,
        "FESTIVAL_NAMES",
        &quoted(&festival_names.values)?,
    );
    write_array(&mut out, "Festival", "FESTIVALS", &festivals);
    write_array(&mut out, text, "LABELS", &quoted(&labels.values)?);
    write_runs(
        &mut out,
        "std::uint16_t",
        "SERIES_DAYS",
        "SERIES",
        &series.values,
    );
    let items: Vec<Vec<String>> = calendars
        .values
        .iter()
        .map(|items| {
            items
                .iter()
                .map(|(l, s)| format!("Item{{{l}, {s}}}"))
                .collect()
        })
        .collect();
    write_runs(&mut out, "Item", "ITEMS", "CALENDARS", &items);
    write_array(&mut out, text, "COUNTRIES", &plain(&countries));
    write_array(&mut out, text, "REGIONS", &plain(&regions));
    let rows: Vec<String> = region_calendars
        .iter()
        .map(|(c, r, m)| format!("RegionCalendar{{{c}, {r}, {m}}}"))
        .collect();
    write_array(&mut out, "RegionCalendar", "REGION_CALENDARS", &rows);
    let rows: Vec<String> = zones
        .iter()
        .map(|(zone, country)| format!("ZoneCountry{{\"{zone}\", {country}}}"))
        .collect();
    write_array(&mut out, "ZoneCountry", "ZONE_COUNTRIES", &rows);
    Ok(out)
}

/// `runs` one after another as `values_name`, and where each begins, with the end of the last, as
/// `starts_name`.
fn write_runs<T: Display + Clone>(
    out: &mut String,
    ty: &str,
    values_name: &str,
    starts_name: &str,
    runs: &[Vec<T>],
) {
    let mut starts = vec![0];
    for run in runs {
        starts.push(starts.last().expect("never empty") + run.len());
    }
    write_array(out, ty, values_name, &runs.concat());
    write_array(out, "std::uint16_t", starts_name, &starts);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn public(days: &[&[&str]]) -> Public {
        days_of((2026, 2026))
            .zip(days)
            .map(|(date, names)| (date, names.iter().map(|n| (*n).to_owned()).collect()))
            .collect()
    }

    #[test]
    fn the_order_keeps_every_days_order() {
        let days = public(&[&["C", "A"], &["B"], &["D", "C"]]);
        assert_eq!(ordered(&days).unwrap(), ["B", "D", "C", "A"]);
        assert!(ordered(&public(&[&["A", "B"], &["B", "A"]])).is_err());
    }

    #[test]
    fn a_literal_is_escaped() {
        assert_eq!(string_literal(r#"a"b\c"#).unwrap(), r#""a\"b\\c""#);
        assert!(string_literal("a\nb").is_err());
    }

    #[test]
    fn arrays_keep_the_line_width() {
        let mut out = String::new();
        let values: Vec<u32> = (10_000..10_100).collect();
        write_array(&mut out, "int", "X", &values);
        assert!(out.lines().all(|line| line.len() <= LINE_WIDTH));
        assert_eq!(out.matches(',').count(), 101);
    }
}
