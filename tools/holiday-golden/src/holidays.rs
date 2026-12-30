// SPDX-License-Identifier: MIT
//! What upstream's `holiday.rs` asks of the crates and does with the answers.

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap};
use std::sync::OnceLock;

use chrono::{DateTime, Datelike, Days, NaiveDate, Utc};
use chrono_tz::Tz;
use py_holidays_rs::{CountryCode, SubDivision};
use tyme4rs::tyme::Culture;
use tyme4rs::tyme::solar::SolarDay;

use crate::names::{names, parse};

/// Fragments that mark a label as a political day.
const POLITICAL: &[&str] = &[
    "National Day",
    "Independence",
    "Republic",
    "Founding",
    "Foundation Day",
    "Constitution",
    "Unity",
    "Unification",
    "Statehood",
    "Revolution",
    "Liberation",
    "Victory",
    "Restoration",
    "Memorial",
    "Remembrance",
    "Mourning",
    "Armistice",
    "Martyrs",
    "Heroes",
    "Defender",
    "Armed Forces",
    "Proclamation",
    "Establishment",
    "Sovereignty",
    "Election",
    "Flag",
    "Canada Day",
    "Australia Day",
    "Russia Day",
    "Waitangi Day",
    "Malaysia Day",
    "Day of Portugal",
];

/// Fragments that mark a label as a day off in place of a holiday, or a bridge to one.
const IN_LIEU: &[&str] = &[
    "(observed",
    "(in lieu)",
    "In Lieu",
    "Substitute Holiday",
    "Alternative holiday for",
    "Replacement Holiday",
    "Bridge Public Holiday",
    "Day off",
    "day off",
];

/// Labels that mark such a day in one country only, each a whole label.
const IN_LIEU_BY_COUNTRY: &[(CountryCode, &str)] = &[
    (CountryCode::JP, "National Holiday"),
    (CountryCode::CL, "National Holiday"),
    (CountryCode::KR, "Temporary Public Holiday"),
    (CountryCode::MH, "Christmas Day Holiday"),
    (CountryCode::MH, "New Year's Day Holiday"),
    (CountryCode::MH, "President's Day Holiday"),
];

/// Days with a name each year: month, day, name, and the text that, in a name the day already
/// has, leaves the row out.
const FIXED: &[(u32, u32, &str, Option<&str>)] = &[
    (1, 1, "新年快乐", Some("New Year")),
    (2, 14, "情人节", None),
    (12, 24, "平安夜", None),
    (12, 25, "Season's Greetings", Some("Christmas")),
];

/// The public holidays of one map: each date's names, in order, the filtered ones left out.
pub type Public = BTreeMap<NaiveDate, Vec<String>>;

fn kept(country: CountryCode, name: &str) -> bool {
    let has = |fragments: &[&str]| fragments.iter().any(|f| name.contains(f));
    !has(IN_LIEU) && !IN_LIEU_BY_COUNTRY.contains(&(country, name)) && !has(POLITICAL)
}

fn push(names: &mut Vec<String>, name: &str) {
    if !names.iter().any(|n| n == name) {
        names.push(name.to_owned());
    }
}

/// The names py-holidays-rs joined with "; " that upstream keeps, each once.
fn split(country: CountryCode, joined: &str) -> Vec<String> {
    let mut names = Vec::new();
    for name in joined.split("; ").filter(|name| kept(country, name)) {
        push(&mut names, name);
    }
    names
}

/// The country iso-rs lists `tz` under, where py-holidays-rs knows it.
pub fn country_of(tz: Tz) -> Option<CountryCode> {
    static BY_ZONE: OnceLock<HashMap<&'static str, &'static str>> = OnceLock::new();
    let by_zone = BY_ZONE.get_or_init(|| {
        iso_rs::NAMES
            .values()
            .flat_map(|c| c.timezones.iter().map(|t| (t.iana_identifier, c.alpha_2)))
            .collect()
    });
    by_zone.get(tz.name()).and_then(|alpha_2| parse(alpha_2))
}

/// A request's locale, parsed.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Locale {
    pub timezone: Option<Tz>,
    pub country: Option<CountryCode>,
    pub region: Option<SubDivision>,
}

fn parse_region(code: &str) -> Option<SubDivision> {
    let code = code.trim();
    if code.starts_with(|c: char| c.is_ascii_digit()) {
        parse(&format!("_{code}"))
    } else {
        parse(code)
    }
}

impl Locale {
    /// `UserLocale::resolve`, without its warning.
    pub fn resolve(timezone: Option<&str>, country: Option<&str>, region: Option<&str>) -> Self {
        let given = |text: Option<&'_ str>| {
            text.map(str::trim)
                .filter(|s| !s.is_empty())
                .map(str::to_owned)
        };
        let timezone = given(timezone).and_then(|s| s.parse::<Tz>().ok());
        let (country, region) = match given(country) {
            Some(code) => {
                let country = parse::<CountryCode>(&code);
                (country, country.and(region).and_then(parse_region))
            }
            None => (timezone.and_then(country_of), None),
        };
        Self {
            timezone,
            country,
            region,
        }
    }
}

/// Every country's public holidays, and the festivals asked for so far, which tyme4rs is slow to
/// work out.
pub struct Calendar {
    festivals: RefCell<HashMap<NaiveDate, Option<String>>>,
    by_country: BTreeMap<CountryCode, BTreeMap<SubDivision, Public>>,
}

impl Calendar {
    /// Loads every country py-holidays-rs names. Each must load and have a map for the whole
    /// country, which is the one a missing region falls back to.
    pub fn load() -> Result<Self, String> {
        let mut by_country = BTreeMap::new();
        for name in names::<CountryCode>()? {
            let country: CountryCode = parse(name).expect("a listed name parses");
            let maps = py_holidays_rs::get_holidays_by_country(country)
                .map_err(|e| format!("cannot load {name}: {e}"))?;
            if !maps.contains_key(&SubDivision::National) {
                return Err(format!("{name} has no National map"));
            }
            let kept: BTreeMap<SubDivision, Public> = maps
                .iter()
                .map(|(region, days)| {
                    let public = days
                        .iter()
                        .map(|(date, joined)| (*date, split(country, joined)))
                        .filter(|(_, names)| !names.is_empty())
                        .collect();
                    (*region, public)
                })
                .collect();
            by_country.insert(country, kept);
        }
        Ok(Self {
            festivals: RefCell::default(),
            by_country,
        })
    }

    /// The traditional festival tyme4rs has on `date`.
    pub fn festival(&self, date: NaiveDate) -> Option<String> {
        let ask = || {
            SolarDay::from_ymd(
                isize::try_from(date.year()).expect("a year within isize"),
                date.month() as usize,
                date.day() as usize,
            )
            .get_lunar_day()
            .get_festival()
            .map(|f| f.get_name())
        };
        self.festivals
            .borrow_mut()
            .entry(date)
            .or_insert_with(ask)
            .clone()
    }

    /// The map of every country and region that has one, by their names.
    pub fn maps(&self) -> BTreeMap<(String, String), &Public> {
        self.by_country
            .iter()
            .flat_map(|(country, regions)| {
                regions.iter().map(move |(region, public)| {
                    ((format!("{country:?}"), format!("{region:?}")), public)
                })
            })
            .collect()
    }

    /// `holidays_on`: the festival, the public holidays, then the fixed days, each name once.
    pub fn on(
        &self,
        date: NaiveDate,
        country: Option<CountryCode>,
        region: Option<SubDivision>,
    ) -> Vec<String> {
        let mut names: Vec<String> = self.festival(date).into_iter().collect();
        if let Some(regions) = country.and_then(|c| self.by_country.get(&c)) {
            let public = region
                .and_then(|r| regions.get(&r))
                .or_else(|| regions.get(&SubDivision::National));
            for name in public.and_then(|p| p.get(&date)).into_iter().flatten() {
                push(&mut names, name);
            }
        }
        for (month, day, name, unless) in FIXED {
            if (date.month(), date.day()) == (*month, *day)
                && !unless.is_some_and(|text| names.iter().any(|n| n.contains(text)))
            {
                push(&mut names, name);
            }
        }
        names
    }

    /// `upcoming`: the user's days from today to six days on that have a name.
    pub fn upcoming(&self, locale: &Locale, now: DateTime<Utc>) -> Vec<(u64, Vec<String>)> {
        let Some(today) = locale
            .timezone
            .map(|tz| now.with_timezone(&tz).date_naive())
        else {
            return Vec::new();
        };
        (0..=6)
            .filter_map(|ahead| {
                let date = today.checked_add_days(Days::new(ahead))?;
                let names = self.on(date, locale.country, locale.region);
                (!names.is_empty()).then_some((ahead, names))
            })
            .collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_joined_entry_keeps_what_is_not_filtered() {
        assert_eq!(
            split(CountryCode::AU, "Boxing Day; Christmas Day (observed)"),
            ["Boxing Day"]
        );
        assert_eq!(split(CountryCode::US, "A; B; A"), ["A", "B"]);
        assert!(split(CountryCode::JP, "National Holiday").is_empty());
        assert_eq!(
            split(CountryCode::FR, "National Holiday"),
            ["National Holiday"]
        );
    }

    #[test]
    fn a_region_with_a_digit_in_front_parses() {
        assert_eq!(parse_region(" 1 "), Some(SubDivision::_1));
        assert_eq!(parse_region("_1"), Some(SubDivision::_1));
        assert_eq!(parse_region("ZZZ"), None);
    }

    #[test]
    fn a_legacy_alias_has_no_country() {
        assert_eq!(country_of(Tz::Asia__Taipei), Some(CountryCode::TW));
        assert_eq!(country_of(Tz::Asia__Calcutta), None);
    }
}
