// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/json.hpp"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace eros::core {

// Why uuid 1.26.1's `Uuid::parse_str` refused a text, as its `Error` tells it.
struct UuidParseError {
  enum class Kind : std::uint8_t {
    // `character`, at byte `index`, is not a hex digit (or a hyphen where one may be).
    Char,
    // The text, without braces or `urn:uuid:`, splits into `count` groups at its hyphens.
    GroupCount,
    // Group `group` (0 to 4) has `length` hex digits.
    GroupLength,
    // The text is not UTF-8.
    InvalidUtf8,
    // The text has `length` bytes and no hyphen.
    Length,
  };
  Kind kind = Kind::Length;
  char32_t character = 0;
  std::size_t index = 0;
  std::size_t count = 0;
  std::size_t group = 0;
  std::size_t length = 0;

  // uuid's Display, such as `invalid length: found 3`.
  [[nodiscard]] std::string to_string() const;

  bool operator==(const UuidParseError&) const = default;
};

class Uuid {
public:
  // The forms the uuid crate's `Uuid::parse_str` takes: 32 hex digits, the same with hyphens
  // after the 8th, 12th, 16th and 20th, that in braces, or that after `urn:uuid:`. Hex digits
  // are of either case; the `urn:uuid:` prefix is lower case.
  static std::expected<Uuid, UuidParseError> parse_str(std::string_view text);
  // `parse_str`, without why it refused.
  static std::optional<Uuid> parse(std::string_view text);

  static Uuid nil();
  // `Uuid::from_bytes`: the UUID whose big-endian bytes are `bytes`.
  static Uuid from_bytes(const std::array<std::uint8_t, 16>& bytes);

  // `Uuid::as_bytes`: its 16 bytes, most significant first.
  [[nodiscard]] const std::array<std::uint8_t, 16>& as_bytes() const { return bytes_; }

  // Hyphenated, lower case.
  [[nodiscard]] std::string to_string() const;

  bool operator==(const Uuid&) const = default;
  auto operator<=>(const Uuid&) const = default;

private:
  std::array<std::uint8_t, 16> bytes_{};
};

// A Uuid travels as its hyphenated lower-case string.
void to_json(Json& j, const Uuid& value);
void from_json(const Json& j, Uuid& value);

} // namespace eros::core
