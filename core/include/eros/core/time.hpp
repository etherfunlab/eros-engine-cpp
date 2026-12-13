// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/json.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace eros::core {

using Duration = std::chrono::nanoseconds;
using Timestamp = std::chrono::sys_time<Duration>;

// The current instant: chrono's `Utc::now()`.
Timestamp utc_now();

// UTC, with a `Z` offset and a fraction of 3, 6 or 9 digits when the nanoseconds are not zero:
// the shortest of those that is exact. chrono's `SecondsFormat::AutoSi`.
std::string format_rfc3339(Timestamp value);

// Reads the relaxed RFC 3339 form chrono's `DateTime<FixedOffset>::from_str` reads, and converts
// the offset to UTC. Returns nullopt for text chrono rejects and for an instant outside the
// nanosecond clock's span, 1677-09-21 to 2262-04-11.
std::optional<Timestamp> parse_rfc3339(std::string_view text);

// A timestamp travels as its RFC 3339 string.
void to_json(Json& j, const Timestamp& value);
void from_json(const Json& j, Timestamp& value);

} // namespace eros::core

// Timestamp is a standard alias, so argument-dependent lookup cannot find the functions above.
namespace nlohmann {

template <> struct adl_serializer<eros::core::Timestamp> {
  static void to_json(eros::core::Json& j, const eros::core::Timestamp& value) {
    eros::core::to_json(j, value);
  }
  static void from_json(const eros::core::Json& j, eros::core::Timestamp& value) {
    eros::core::from_json(j, value);
  }
};

} // namespace nlohmann
