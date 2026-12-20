// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `anniversary.rs`: the anniversary lines under `[now]`, the relationship's recurring
// journal rows that fall on the user's local day. States facts only; one line each, after the
// birthday line.

#include "eros/core/time.hpp"
#include "eros/store/repo/journal.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace eros::server::anniversary {

// Lines one turn may carry.
inline constexpr std::size_t ANNIVERSARY_MAX_LINES = 2;

// The lines for `today`, the user's local date (nullopt without a request time zone: no lines, like
// the holiday line). `rows` are the relationship's real-world recurring rows. The first meeting's
// lines come first, then the rest by date, at most `ANNIVERSARY_MAX_LINES`.
std::vector<std::string> anniversary_lines(std::span<const store::repo::journal::JournalRow> rows,
                                           std::optional<core::NaiveDate> today);

} // namespace eros::server::anniversary
