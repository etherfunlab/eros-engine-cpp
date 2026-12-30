// SPDX-License-Identifier: MIT
#include "http/query.hpp"

#include "http/extract.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::server::http {

namespace {

// form_urlencoded's `decode`.
std::string decoded(std::string_view text) {
  std::string spaced{text};
  std::ranges::replace(spaced, '+', ' ');
  return core::from_utf8_lossy(percent_decode(spaced));
}

// Rust's `from_str` of `Int`, with the Display of its `ParseIntError`. The characters are taken in
// turn, each checked to be a digit before it can overflow the number.
template <class Int>
std::optional<std::string> read_integer(std::string_view text, std::optional<Int>& out) {
  constexpr std::string_view kInvalidDigit = "invalid digit found in string";
  if (text.empty()) {
    return "cannot parse integer from empty string";
  }
  const bool negative = std::is_signed_v<Int> && text.starts_with('-');
  if (negative || text.starts_with('+')) {
    text.remove_prefix(1);
    if (text.empty()) {
      return std::string{kInvalidDigit};
    }
  }
  Int value = 0;
  for (const char c : text) {
    const bool overflows = __builtin_mul_overflow(value, Int{10}, &value);
    if (c < '0' || c > '9') {
      return std::string{kInvalidDigit};
    }
    const Int digit = static_cast<Int>(c - '0');
    if (overflows || (negative ? __builtin_sub_overflow(value, digit, &value)
                               : __builtin_add_overflow(value, digit, &value))) {
      return negative ? "number too small to fit in target type"
                      : "number too large to fit in target type";
    }
  }
  out = value;
  return std::nullopt;
}

} // namespace

std::vector<std::pair<std::string, std::string>> query_pairs(std::string_view target) {
  target = target.substr(0, target.find('#'));
  const std::size_t mark = target.find('?');
  std::vector<std::pair<std::string, std::string>> pairs;
  if (mark == std::string_view::npos) {
    return pairs;
  }
  std::string_view rest = target.substr(mark + 1);
  while (!rest.empty()) {
    const std::size_t end = std::min(rest.find('&'), rest.size());
    const std::string_view piece = rest.substr(0, end);
    rest.remove_prefix(std::min(end + 1, rest.size()));
    if (piece.empty()) {
      continue;
    }
    const std::size_t equals = std::min(piece.find('='), piece.size());
    pairs.emplace_back(decoded(piece.substr(0, equals)),
                       decoded(piece.substr(std::min(equals + 1, piece.size()))));
  }
  return pairs;
}

std::optional<std::string> read_query_value(std::string_view text,
                                            std::optional<std::string>& out) {
  out = text;
  return std::nullopt;
}

std::optional<std::string> read_query_value(std::string_view text,
                                            std::optional<std::int64_t>& out) {
  return read_integer(text, out);
}

std::optional<std::string> read_query_value(std::string_view text,
                                            std::optional<std::uint64_t>& out) {
  return read_integer(text, out);
}

std::optional<std::string> read_query_value(std::string_view text, std::optional<core::Uuid>& out) {
  const auto id = core::Uuid::parse_str(text);
  if (!id) {
    return "UUID parsing failed: " + id.error().to_string();
  }
  out = *id;
  return std::nullopt;
}

std::optional<std::string> read_query_value(std::string_view text,
                                            std::optional<core::Timestamp>& out) {
  const auto at = core::try_parse_rfc3339(text);
  if (!at) {
    return std::string{core::to_string(at.error())};
  }
  out = *at;
  return std::nullopt;
}

} // namespace eros::server::http
