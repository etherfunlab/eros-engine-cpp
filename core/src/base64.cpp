// SPDX-License-Identifier: MIT
#include "eros/core/base64.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>

namespace eros::core::base64 {

namespace {

constexpr std::string_view kStandard =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr std::string_view kUrlSafe =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

constexpr std::string_view alphabet_of(const Engine& engine) {
  return engine.alphabet == Engine::Alphabet::Standard ? kStandard : kUrlSafe;
}

// The alphabet's value of `c`, or -1.
int morsel(unsigned char c, const Engine& engine) {
  if (c >= 'A' && c <= 'Z') {
    return c - 'A';
  }
  if (c >= 'a' && c <= 'z') {
    return c - 'a' + 26;
  }
  if (c >= '0' && c <= '9') {
    return c - '0' + 52;
  }
  const std::string_view alphabet = alphabet_of(engine);
  if (c == static_cast<unsigned char>(alphabet[62])) {
    return 62;
  }
  return c == static_cast<unsigned char>(alphabet[63]) ? 63 : -1;
}

} // namespace

std::string to_string(const DecodeError& error) {
  switch (error.kind) {
  case DecodeError::Kind::InvalidByte:
    return std::format("Invalid symbol {}, offset {}.", error.byte, error.offset);
  case DecodeError::Kind::InvalidLength:
    return std::format("Invalid input length: {}", error.offset);
  case DecodeError::Kind::InvalidLastSymbol:
    return std::format("Invalid last symbol {}, offset {}.", error.byte, error.offset);
  case DecodeError::Kind::InvalidPadding:
    break;
  }
  return "Invalid padding";
}

std::string encode(std::string_view bytes, const Engine& engine) {
  const std::string_view alphabet = alphabet_of(engine);
  std::string out;
  out.reserve((bytes.size() + 2) / 3 * 4);
  for (std::size_t i = 0; i < bytes.size(); i += 3) {
    const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
    std::uint32_t group = 0;
    for (std::size_t k = 0; k < 3; ++k) {
      group = (group << 8U) | (k < n ? static_cast<unsigned char>(bytes[i + k]) : 0U);
    }
    for (std::size_t k = 0; k < 4; ++k) {
      if (k <= n) {
        out.push_back(alphabet[(group >> (18U - (6U * k))) & 0x3FU]);
      } else if (engine.encode_padding) {
        out.push_back('=');
      }
    }
  }
  return out;
}

// `GeneralPurpose::decode`: the complete quads but the last, then the last one to four symbols
// (`decode_suffix`).
std::expected<std::string, DecodeError> decode(std::string_view text, const Engine& engine) {
  using Kind = DecodeError::Kind;
  const auto byte_at = [&text](std::size_t i) { return static_cast<unsigned char>(text[i]); };
  const std::size_t rem = text.size() % 4;
  if (rem == 1 && byte_at(text.size() - 1) != '=' && morsel(byte_at(text.size() - 1), engine) < 0) {
    return std::unexpected(DecodeError{
        .kind = Kind::InvalidByte,
        .offset = text.size() - 1,
        .byte = byte_at(text.size() - 1),
    });
  }
  std::size_t quads = text.size() - rem;
  if (rem == 0) {
    quads = quads >= 4 ? quads - 4 : 0;
  }
  std::string out;
  out.reserve((text.size() / 4 * 3) + 3);
  for (std::size_t i = 0; i < quads; i += 4) {
    std::uint32_t accumulated = 0;
    for (std::size_t k = i; k < i + 4; ++k) {
      const int value = morsel(byte_at(k), engine);
      if (value < 0) {
        return std::unexpected(
            DecodeError{.kind = Kind::InvalidByte, .offset = k, .byte = byte_at(k)});
      }
      accumulated = (accumulated << 6U) | static_cast<std::uint32_t>(value);
    }
    out += static_cast<char>(accumulated >> 16U);
    out += static_cast<char>((accumulated >> 8U) & 0xFFU);
    out += static_cast<char>(accumulated & 0xFFU);
  }

  std::array<std::uint32_t, 4> morsels{};
  std::size_t count = 0;
  std::size_t padding = 0;
  std::size_t first_padding = 0;
  unsigned char last_symbol = 0;
  for (std::size_t k = 0; quads + k < text.size(); ++k) {
    const unsigned char b = byte_at(quads + k);
    if (b == '=') {
      if (k < 2) {
        return std::unexpected(
            DecodeError{.kind = Kind::InvalidByte, .offset = quads + k, .byte = b});
      }
      if (padding == 0) {
        first_padding = k;
      }
      ++padding;
      continue;
    }
    if (padding > 0) {
      return std::unexpected(
          DecodeError{.kind = Kind::InvalidByte, .offset = quads + first_padding, .byte = '='});
    }
    last_symbol = b;
    const int value = morsel(b, engine);
    if (value < 0) {
      return std::unexpected(
          DecodeError{.kind = Kind::InvalidByte, .offset = quads + k, .byte = b});
    }
    morsels.at(count++) = static_cast<std::uint32_t>(value);
  }
  if (!text.empty() && count < 2) {
    return std::unexpected(DecodeError{.kind = Kind::InvalidLength, .offset = quads + count});
  }
  const bool bad_padding = engine.decode_padding == Engine::Padding::RequireNone
                               ? padding > 0
                               : engine.decode_padding == Engine::Padding::RequireCanonical &&
                                     (padding + count) % 4 != 0;
  if (bad_padding) {
    return std::unexpected(DecodeError{.kind = Kind::InvalidPadding});
  }
  const std::size_t tail = count * 6 / 8;
  std::uint32_t leftover =
      (morsels[0] << 26U) | (morsels[1] << 20U) | (morsels[2] << 14U) | (morsels[3] << 8U);
  const std::uint32_t mask = ~0U >> (tail * 8);
  if ((leftover & mask) != 0) {
    return std::unexpected(DecodeError{
        .kind = Kind::InvalidLastSymbol,
        .offset = quads + count - 1,
        .byte = last_symbol,
    });
  }
  for (std::size_t k = 0; k < tail; ++k) {
    out += static_cast<char>(leftover >> 24U);
    leftover <<= 8U;
  }
  return out;
}

} // namespace eros::core::base64
