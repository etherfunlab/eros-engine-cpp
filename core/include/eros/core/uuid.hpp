// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/json.hpp"

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::core {

class Uuid {
public:
  // The forms the uuid crate's `Uuid::parse_str` takes: 32 hex digits, the same with hyphens
  // after the 8th, 12th, 16th and 20th, that in braces, or that after `urn:uuid:`. Hex digits
  // are of either case; the `urn:uuid:` prefix is lower case.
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
