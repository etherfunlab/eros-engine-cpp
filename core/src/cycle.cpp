// SPDX-License-Identifier: MIT
#include "eros/core/cycle.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/numeric.hpp"
#include "eros/core/time.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>

namespace eros::core {

namespace {

constexpr std::int64_t CYCLE_MICROS = CYCLE_DAYS * 24 * 3600 * 1'000'000;

// chrono's `timestamp_micros`: whole microseconds since the epoch, rounded toward the past.
std::int64_t timestamp_micros(Timestamp at) {
  const std::int64_t nanos = at.time_since_epoch().count();
  std::int64_t micros = nanos / 1000;
  if (nanos % 1000 < 0) {
    --micros;
  }
  return micros;
}

// Rust's `div_euclid` for a positive divisor: the quotient rounded toward the past.
std::int64_t div_euclid(std::int64_t dividend, std::int64_t divisor) {
  std::int64_t quotient = dividend / divisor;
  if (dividend % divisor < 0) {
    --quotient;
  }
  return quotient;
}

// Whole cycles from the anchor to `at`, rounded down: negative before the anchor.
std::int64_t cycles_since(Timestamp anchor, Timestamp at) {
  return div_euclid(timestamp_micros(at) - timestamp_micros(anchor), CYCLE_MICROS);
}

// `due(n)`: the anchor plus `n` cycles.
Timestamp due(Timestamp anchor, std::int64_t n) {
  return anchor + std::chrono::days(CYCLE_DAYS * n);
}

// When period `n` (n ≥ 1) starts: its due moment, or the end of the scare
// that started in the window before it, whichever is later.
Timestamp start_of(const CycleRows& rows, Timestamp anchor, std::int64_t n) {
  const Timestamp due_n = due(anchor, n);
  const auto window = std::chrono::days(SCARE_WINDOW_DAYS);
  if (rows.scare) {
    const PastEvent& s = *rows.scare;
    if (s.started_at >= due_n - window && s.started_at < due_n) {
      return std::max(due_n, s.ends_at);
    }
  }
  return due_n;
}

// Period `n` (n ≥ 1) as a span.
PastEvent period_n(const CycleRows& rows, Timestamp anchor, Health health, std::int64_t n) {
  const Timestamp started_at = start_of(rows, anchor, n);
  return PastEvent{
      .kind = EventKind::Period,
      .started_at = started_at,
      .ends_at = started_at + std::chrono::days(period_days(health)),
  };
}

} // namespace

std::int64_t period_days(Health health) {
  switch (health) {
  case Health::Strong:
    return 1;
  case Health::Normal:
    return 3;
  case Health::Weak:
    return 5;
  }
  throw std::logic_error("enumerator out of range");
}

Timestamp next_due(Timestamp anchor_started_at, Timestamp at) {
  return due(anchor_started_at, std::max<std::int64_t>(cycles_since(anchor_started_at, at), 0) + 1);
}

std::optional<PastEvent> state(const CycleRows& rows, Health health, Timestamp at) {
  if (!rows.period) {
    return std::nullopt;
  }
  const PastEvent anchor = *rows.period;
  const auto under_way = [at](const PastEvent& e) { return e.started_at <= at && at < e.ends_at; };
  if (under_way(anchor)) {
    return anchor;
  }
  if (rows.scare && under_way(*rows.scare)) {
    return rows.scare;
  }
  const std::int64_t n = cycles_since(anchor.started_at, at);
  if (n >= 1) {
    const PastEvent derived = period_n(rows, anchor.started_at, health, n);
    if (under_way(derived)) {
      return derived;
    }
  }
  return std::nullopt;
}

std::optional<PastEvent> latest_period(const CycleRows& rows, Health health, Timestamp at) {
  if (!rows.period) {
    return std::nullopt;
  }
  const PastEvent anchor = *rows.period;
  const std::int64_t n = cycles_since(anchor.started_at, at);
  if (n < 0) {
    return std::nullopt;
  }
  if (n == 0) {
    return anchor;
  }
  const PastEvent derived = period_n(rows, anchor.started_at, health, n);
  if (derived.started_at <= at) {
    return derived;
  }
  return std::nullopt;
}

std::optional<Timestamp> next_period_start(const CycleRows& rows, Timestamp at) {
  if (!rows.period) {
    return std::nullopt;
  }
  const Timestamp anchor = rows.period->started_at;
  const std::int64_t n = std::max<std::int64_t>(cycles_since(anchor, at), 1);
  const Timestamp start = start_of(rows, anchor, n);
  return start > at ? start : start_of(rows, anchor, n + 1);
}

Timestamp scare_ends(Timestamp due, double roll) {
  const std::int64_t days =
      saturating_cast<std::int64_t>(roll * static_cast<double>(SCARE_MAX_LATE_DAYS)) + 1;
  return due + std::chrono::days(std::clamp<std::int64_t>(days, 1, SCARE_MAX_LATE_DAYS));
}

} // namespace eros::core
