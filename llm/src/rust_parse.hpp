// SPDX-License-Identifier: MIT
#pragma once

// Rust's `FromStr` for the integers and for `f64`, where upstream parses text with it, and the C
// `strtod` the floating-point parsers build on.

#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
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

// `i64::from_str`: an optional `+` or `-`, then decimal digits whose value fits in 64 bits.
inline std::optional<std::int64_t> parse_i64(std::string_view text) {
  const bool negative = text.starts_with('-');
  if (negative || text.starts_with('+')) {
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  // Accumulated as a negative number, which reaches the minimum.
  std::int64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    const std::int64_t digit = c - '0';
    if (value < (std::numeric_limits<std::int64_t>::min() + digit) / 10) {
      return std::nullopt;
    }
    value = (value * 10) - digit;
  }
  if (!negative) {
    if (value == std::numeric_limits<std::int64_t>::min()) {
      return std::nullopt;
    }
    return -value;
  }
  return value;
}

// `f64::from_str`: an optional sign, then `inf`, `infinity` or `nan` in any case, or decimal digits
// with an optional point (`5`, `5.`, `.5`, at least one digit) and an optional exponent (`e` or
// `E`, an optional sign, at least one digit), correctly rounded. A number too large is infinite.
inline std::optional<double> parse_f64(std::string_view text) {
  std::string_view body = text;
  if (body.starts_with('+') || body.starts_with('-')) {
    body.remove_prefix(1);
  }
  const auto equals_ignoring_case = [](std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
      return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
      const char lower = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
      if (lower != b[i]) {
        return false;
      }
    }
    return true;
  };
  const bool special = equals_ignoring_case(body, "inf") ||
                       equals_ignoring_case(body, "infinity") || equals_ignoring_case(body, "nan");
  if (!special) {
    const auto digits = [&body] {
      std::size_t count = 0;
      while (count < body.size() && body[count] >= '0' && body[count] <= '9') {
        ++count;
      }
      body.remove_prefix(count);
      return count;
    };
    std::size_t mantissa = digits();
    if (body.starts_with('.')) {
      body.remove_prefix(1);
      mantissa += digits();
    }
    if (mantissa == 0) {
      return std::nullopt;
    }
    if (body.starts_with('e') || body.starts_with('E')) {
      body.remove_prefix(1);
      if (body.starts_with('+') || body.starts_with('-')) {
        body.remove_prefix(1);
      }
      if (digits() == 0) {
        return std::nullopt;
      }
    }
    if (!body.empty()) {
      return std::nullopt;
    }
  }
  // `strtod_c` needs a terminated text, and reads every form the checks above let through.
  const std::string terminated{text};
  return strtod_c(terminated.c_str(), nullptr);
}

} // namespace eros::llm::detail
