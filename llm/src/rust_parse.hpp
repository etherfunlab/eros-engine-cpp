// SPDX-License-Identifier: MIT
#pragma once

// Rust's `FromStr` for the integers, where upstream parses text with it, and the C `strtod` the
// floating-point parsers build on.

#include <clocale>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string_view>

#ifdef __APPLE__
#include <xlocale.h>
#endif

namespace eros::llm::detail {

// `strtod` in the C locale, whatever `LC_NUMERIC` the process has set: Rust's float parsing knows
// no locale, so a decimal point is always `.`. Apple's libc++ has no floating-point
// `std::from_chars`.
inline double strtod_c(const char* text, char** end) {
  static const locale_t C_LOCALE = newlocale(LC_ALL_MASK, "C", nullptr);
  return strtod_l(text, end, C_LOCALE);
}

// `usize::from_str`: an optional `+`, then decimal digits that fit in 64 bits.
inline std::optional<std::uint64_t> parse_usize(std::string_view text) {
  if (text.starts_with('+')) {
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    const auto digit = static_cast<std::uint64_t>(c - '0');
    if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10U) {
      return std::nullopt;
    }
    value = (value * 10U) + digit;
  }
  return value;
}

} // namespace eros::llm::detail
