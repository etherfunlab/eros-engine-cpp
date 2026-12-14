// SPDX-License-Identifier: MIT
#include "eros/core/uuid.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::core {

namespace {

constexpr std::size_t kHyphenatedSize = 36;
constexpr std::string_view kHexDigits = "0123456789abcdef";

std::optional<std::uint8_t> hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return static_cast<std::uint8_t>(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return static_cast<std::uint8_t>(c - 'a' + 10);
  }
  if (c >= 'A' && c <= 'F') {
    return static_cast<std::uint8_t>(c - 'A' + 10);
  }
  return std::nullopt;
}

// The 16 bytes behind 32 hex digits, which `hyphenated` text has split 8-4-4-4-12.
std::optional<std::array<std::uint8_t, 16>> decode(std::string_view text, bool hyphenated) {
  std::array<std::uint8_t, 16> bytes{};
  std::size_t position = 0;
  for (std::uint8_t& byte : bytes) {
    if (hyphenated && (position == 8 || position == 13 || position == 18 || position == 23)) {
      if (text[position] != '-') {
        return std::nullopt;
      }
      ++position;
    }
    const auto high = hex_value(text[position]);
    const auto low = hex_value(text[position + 1]);
    if (!high || !low) {
      return std::nullopt;
    }
    byte = static_cast<std::uint8_t>((*high * 16U) + *low);
    position += 2;
  }
  return bytes;
}

} // namespace

std::optional<Uuid> Uuid::parse(std::string_view text) {
  constexpr std::string_view kUrnPrefix = "urn:uuid:";
  std::optional<std::array<std::uint8_t, 16>> bytes;
  if (text.size() == 32) {
    bytes = decode(text, false);
  } else if (text.size() == kHyphenatedSize) {
    bytes = decode(text, true);
  } else if (text.size() == kHyphenatedSize + 2 && text.front() == '{' && text.back() == '}') {
    bytes = decode(text.substr(1, kHyphenatedSize), true);
  } else if (text.size() == kHyphenatedSize + kUrnPrefix.size() && text.starts_with(kUrnPrefix)) {
    bytes = decode(text.substr(kUrnPrefix.size()), true);
  }
  if (!bytes) {
    return std::nullopt;
  }
  Uuid id;
  id.bytes_ = *bytes;
  return id;
}

Uuid Uuid::nil() { return Uuid{}; }

Uuid Uuid::from_bytes(const std::array<std::uint8_t, 16>& bytes) {
  Uuid id;
  id.bytes_ = bytes;
  return id;
}

std::string Uuid::to_string() const {
  std::string text;
  text.reserve(kHyphenatedSize);
  for (std::size_t i = 0; i < bytes_.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      text += '-';
    }
    text += kHexDigits[bytes_[i] / 16U];
    text += kHexDigits[bytes_[i] % 16U];
  }
  return text;
}

void to_json(Json& j, const Uuid& value) { j = value.to_string(); }

void from_json(const Json& j, Uuid& value) {
  const std::string& text = detail::string_value(j);
  const auto parsed = Uuid::parse(text);
  if (!parsed) {
    detail::bad_value(j, "invalid UUID `" + text + "`");
  }
  value = *parsed;
}

} // namespace eros::core
