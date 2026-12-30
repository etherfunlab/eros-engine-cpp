// SPDX-License-Identifier: MIT
#include "eros/core/uuid.hpp"

#include "eros/core/text.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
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

// The shape uuid's parser asked of a text it refused: any of its forms, or 36 hyphenated
// characters (a hyphenated text, or the inside of the braced or URN form of that length).
enum class Requested : std::uint8_t { Any, Hyphenated };

// uuid's `InvalidUuid::into_err`: why `text` is not a UUID of the shape asked.
UuidParseError invalid(std::string_view text, Requested requested) {
  using Kind = UuidParseError::Kind;
  constexpr std::size_t kMaxLength = 45;
  if (text.empty() || text.size() > kMaxLength) {
    return UuidParseError{.kind = Kind::Length, .length = text.size()};
  }
  if (!is_valid_utf8(text)) {
    return UuidParseError{.kind = Kind::InvalidUtf8};
  }
  std::size_t start = 0;
  std::size_t end = text.size();
  // Still of no known shape: a braced or URN form, the hyphenated shape asked, or a hyphen in the
  // text makes it hyphenated, whose groups are then checked rather than its length.
  bool any = requested == Requested::Any;
  if (any && text.size() >= 2 && text.front() == '{' && text.back() == '}') {
    start = 1;
    end = text.size() - 1;
    any = false;
  } else if (any && text.starts_with("urn:uuid:")) {
    start = std::string_view{"urn:uuid:"}.size();
    any = false;
  }

  std::size_t hyphens = 0;
  std::array<std::size_t, 4> group_ends{};
  const std::string_view inner = text.substr(start, end - start);
  for (std::size_t pos = 0; pos < inner.size();) {
    const std::size_t index = pos;
    const char32_t c = next_char(inner, pos);
    if (c < 0x80 && hex_value(static_cast<char>(c))) {
      continue;
    }
    if (c != U'-') {
      return UuidParseError{.kind = Kind::Char, .character = c, .index = index + start};
    }
    any = false;
    if (hyphens < group_ends.size()) {
      group_ends.at(hyphens) = index;
    }
    ++hyphens;
  }

  if (any) {
    return UuidParseError{.kind = Kind::Length, .length = text.size()};
  }
  if (hyphens != 4) {
    return UuidParseError{.kind = Kind::GroupCount, .count = hyphens + 1};
  }
  constexpr std::array<std::size_t, 5> kBlockStarts{0, 9, 14, 19, 24};
  for (std::size_t i = 0; i < group_ends.size(); ++i) {
    if (group_ends.at(i) != kBlockStarts.at(i + 1) - 1) {
      return UuidParseError{
          .kind = Kind::GroupLength,
          .group = i,
          .length = group_ends.at(i) - kBlockStarts.at(i),
      };
    }
  }
  return UuidParseError{
      .kind = Kind::GroupLength,
      .group = 4,
      .length = text.size() - kBlockStarts.at(4),
  };
}

// uuid's `parse_hyphenated` of 36 characters.
std::expected<std::array<std::uint8_t, 16>, UuidParseError>
parse_hyphenated(std::string_view text) {
  if (auto bytes = decode(text, true)) {
    return *bytes;
  }
  return std::unexpected(invalid(text, Requested::Hyphenated));
}

} // namespace

std::string UuidParseError::to_string() const {
  switch (kind) {
  case Kind::Char: {
    std::string text = "invalid character: found `";
    push_char(text, character);
    return text + "` at " + std::to_string(index);
  }
  case Kind::GroupCount:
    return "invalid group count: expected 5, found " + std::to_string(count);
  case Kind::GroupLength: {
    constexpr std::array<std::size_t, 5> kExpected{8, 4, 4, 4, 12};
    return "invalid group length in group " + std::to_string(group) + ": expected " +
           std::to_string(kExpected.at(group)) + ", found " + std::to_string(length);
  }
  case Kind::InvalidUtf8:
    return "non-UTF8 input";
  case Kind::Length:
    return "invalid length: found " + std::to_string(length);
  }
  return "failed to parse a UUID";
}

std::expected<Uuid, UuidParseError> Uuid::parse_str(std::string_view text) {
  constexpr std::string_view kUrnPrefix = "urn:uuid:";
  if (text.size() == 32) {
    if (auto bytes = decode(text, false)) {
      return from_bytes(*bytes);
    }
  } else if (text.size() == kHyphenatedSize) {
    return parse_hyphenated(text).transform(&Uuid::from_bytes);
  } else if (text.size() == kHyphenatedSize + 2 && text.front() == '{' && text.back() == '}') {
    return parse_hyphenated(text.substr(1, kHyphenatedSize)).transform(&Uuid::from_bytes);
  } else if (text.size() == kHyphenatedSize + kUrnPrefix.size() && text.starts_with(kUrnPrefix)) {
    return parse_hyphenated(text.substr(kUrnPrefix.size())).transform(&Uuid::from_bytes);
  }
  return std::unexpected(invalid(text, Requested::Any));
}

std::optional<Uuid> Uuid::parse(std::string_view text) {
  const auto id = parse_str(text);
  return id ? std::optional<Uuid>{*id} : std::nullopt;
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
