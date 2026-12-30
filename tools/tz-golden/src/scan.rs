// SPDX-License-Identifier: MIT
//! Reads each zone's offsets through chrono-tz's public API: the zone's first span and every
//! instant at which the offset or its abbreviation changes.
//!
//! chrono-tz 0.10.4 keeps its transitions private, so they are found by stepping through the
//! scanned years an hour at a time and bisecting each step whose two ends differ. A span shorter
//! than the step that ends where it began would go unseen; the shortest span chrono-tz holds lasts
//! about a week. A step whose ends differ by more than one change, and a zone whose offset outside
//! the scanned years differs from the offset at their ends, stop the generator.

use std::thread;

use chrono::{DateTime, Offset, TimeZone};
use chrono_tz::{Tz, TzOffset};

/// 1800-01-01T00:00:00Z: before chrono-tz's first transition (1845).
pub const SCAN_FROM: i64 = -5_364_662_400;
/// 2200-01-01T00:00:00Z: after chrono-tz's last transition (2099).
pub const SCAN_TO: i64 = 7_258_118_400;
const STEP: i64 = 3_600;

/// What chrono-tz gives for an instant: the offset from UTC in seconds (`local_minus_utc`), and
/// the offset's Display, its abbreviation or, where the database has none, `+08` or `-0330`.
#[derive(Clone, PartialEq, Eq, PartialOrd, Ord, Hash, Debug)]
pub struct Span {
    pub offset: i32,
    pub abbreviation: String,
}

/// A zone as chrono-tz answers for it: the span before its first transition, then each
/// transition's instant (the first second of the new span) and span.
#[derive(Clone, PartialEq, Eq, Hash, Debug)]
pub struct Zone {
    pub first: Span,
    pub transitions: Vec<(i64, Span)>,
}

/// `tz.offset_from_utc_datetime` at the Unix second `t`.
pub fn offset_at(tz: Tz, t: i64) -> TzOffset {
    let utc = DateTime::from_timestamp(t, 0).expect("the instant is within chrono's range");
    tz.offset_from_utc_datetime(&utc.naive_utc())
}

pub fn span_of(offset: &TzOffset) -> Span {
    Span {
        offset: offset.fix().local_minus_utc(),
        abbreviation: offset.to_string(),
    }
}

/// The zone's spans between `SCAN_FROM` and `SCAN_TO`. Transitions that change neither the offset
/// nor its Display (only the split between base offset and daylight saving) are left out: nothing
/// the port shows tells them apart.
pub fn scan(tz: Tz) -> Result<Zone, String> {
    let name = tz.name();
    let min = DateTime::<chrono::Utc>::MIN_UTC.timestamp();
    let max = DateTime::<chrono::Utc>::MAX_UTC.timestamp();
    if offset_at(tz, min) != offset_at(tz, SCAN_FROM) {
        return Err(format!(
            "{name}: the offset changes before the scanned years"
        ));
    }
    if offset_at(tz, max) != offset_at(tz, SCAN_TO) {
        return Err(format!(
            "{name}: the offset changes after the scanned years"
        ));
    }

    let mut previous = offset_at(tz, SCAN_FROM);
    let mut zone = Zone {
        first: span_of(&previous),
        transitions: Vec::new(),
    };
    let mut t = SCAN_FROM;
    while t < SCAN_TO {
        let next = (t + STEP).min(SCAN_TO);
        let current = offset_at(tz, next);
        if current != previous {
            let (mut same, mut changed) = (t, next);
            while changed - same > 1 {
                let middle = same + (changed - same) / 2;
                if offset_at(tz, middle) == previous {
                    same = middle;
                } else {
                    changed = middle;
                }
            }
            if offset_at(tz, changed) != current {
                return Err(format!(
                    "{name}: more than one change between {t} and {next}"
                ));
            }
            let span = span_of(&current);
            let last = zone.transitions.last().map_or(&zone.first, |(_, s)| s);
            if *last != span {
                zone.transitions.push((changed, span));
            }
            previous = current;
        }
        t = next;
    }
    Ok(zone)
}

/// Every zone of `zones`, scanned on as many threads as the machine has, in the order given.
pub fn scan_all(zones: &[Tz]) -> Result<Vec<Zone>, String> {
    let threads = thread::available_parallelism().map_or(1, |n| n.get());
    let chunk = zones.len().div_ceil(threads).max(1);
    thread::scope(|scope| {
        let workers: Vec<_> = zones
            .chunks(chunk)
            .map(|part| scope.spawn(move || part.iter().map(|&tz| scan(tz)).collect::<Vec<_>>()))
            .collect();
        let mut scanned = Vec::with_capacity(zones.len());
        for worker in workers {
            for zone in worker
                .join()
                .map_err(|_| "a scanning thread panicked".to_owned())?
            {
                scanned.push(zone?);
            }
        }
        Ok(scanned)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn chicago_springs_forward_at_eight_utc_in_2026() {
        let zone = scan(chrono_tz::America::Chicago).unwrap();
        // 2026-03-08T08:00:00Z
        let at = 1_772_956_800;
        let index = zone.transitions.iter().position(|(t, _)| *t == at).unwrap();
        assert_eq!(zone.transitions[index].1.abbreviation, "CDT");
        assert_eq!(zone.transitions[index].1.offset, -18_000);
        assert_eq!(zone.transitions[index - 1].1.abbreviation, "CST");
    }

    #[test]
    fn a_zone_without_transitions_has_its_one_span() {
        let zone = scan(chrono_tz::Etc::GMTMinus8).unwrap();
        assert!(zone.transitions.is_empty());
        assert_eq!(
            zone.first,
            Span {
                offset: 28_800,
                abbreviation: "+08".to_owned()
            }
        );
    }
}
