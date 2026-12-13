// SPDX-License-Identifier: MIT
#pragma once

// Her 28-day cycle, derived from the event rows an instance already holds
// (spec 2026-11-24-period-cycle-design.md §5).

#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"

#include <cstdint>
#include <optional>

namespace eros::core {

// Days from one due moment to the next.
inline constexpr std::int64_t CYCLE_DAYS = 28;
// Days before a due moment in which a `period_scare` can start.
inline constexpr std::int64_t SCARE_WINDOW_DAYS = 3;
// The most whole days a `period_scare` ends after the due moment.
inline constexpr std::int64_t SCARE_MAX_LATE_DAYS = 3;

// How many days a period lasts for a body of this health.
std::int64_t period_days(Health health);

// The two rows the derivation reads: the newest `period` row (the anchor)
// and the newest `period_scare` row, both started at or before the moment
// being read.
struct CycleRows {
  std::optional<PastEvent> period = std::nullopt;
  std::optional<PastEvent> scare = std::nullopt;

  bool operator==(const CycleRows&) const = default;
};

// The smallest `anchor + n × 28 days` (n ≥ 1) strictly after `at`.
Timestamp next_due(Timestamp anchor_started_at, Timestamp at);

// The cycle state at `at` (spec §5): the anchor row under way, a
// `period_scare` under way, or a derived period under way, as a
// `Period` or `PeriodScare` with its span. nullopt without an anchor.
std::optional<PastEvent> state(const CycleRows& rows, Health health, Timestamp at);

// The period that started most recently at or before `at`, ended or not:
// the anchor row before the first due moment, period `n` once it has
// started; nullopt between a due moment and a delayed period.
std::optional<PastEvent> latest_period(const CycleRows& rows, Health health, Timestamp at);

// When her next period starts, counting a scare's delay; nullopt without an
// anchor. The first period that begins strictly after `at`.
std::optional<Timestamp> next_period_start(const CycleRows& rows, Timestamp at);

// `due` plus 1 to 3 whole days, uniform over `roll` in [0, 1); 1.0 lands on 3.
Timestamp scare_ends(Timestamp due, double roll);

} // namespace eros::core
