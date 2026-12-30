// SPDX-License-Identifier: MIT
#pragma once

// base64 0.22.1's general-purpose engines, as upstream uses them. No decoder allows bits set past
// the last byte.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace eros::core::base64 {

struct Engine {
  enum class Alphabet : std::uint8_t { Standard, UrlSafe };
  // `DecodePaddingMode`.
  enum class Padding : std::uint8_t { Indifferent, RequireCanonical, RequireNone };
  Alphabet alphabet;
  bool encode_padding;
  Padding decode_padding;
};

// `general_purpose::STANDARD`.
inline constexpr Engine STANDARD{
    .alphabet = Engine::Alphabet::Standard,
    .encode_padding = true,
    .decode_padding = Engine::Padding::RequireCanonical,
};
// `general_purpose::URL_SAFE_NO_PAD`.
inline constexpr Engine URL_SAFE_NO_PAD{
    .alphabet = Engine::Alphabet::UrlSafe,
    .encode_padding = false,
    .decode_padding = Engine::Padding::RequireNone,
};
// URL-safe, no padding written and any or none read: the engine of upstream's `byoc.rs`.
inline constexpr Engine URL_SAFE_ANY_PAD{
    .alphabet = Engine::Alphabet::UrlSafe,
    .encode_padding = false,
    .decode_padding = Engine::Padding::Indifferent,
};

struct DecodeError {
  enum class Kind : std::uint8_t { InvalidByte, InvalidLength, InvalidLastSymbol, InvalidPadding };
  Kind kind;
  // Where in the text; for `InvalidLength`, the length.
  std::size_t offset = 0;
  // The byte there, for `InvalidByte` and `InvalidLastSymbol`.
  unsigned char byte = 0;
};

// `DecodeError`'s Display, such as `Invalid symbol 33, offset 0.`.
std::string to_string(const DecodeError& error);

std::string encode(std::string_view bytes, const Engine& engine);

// The bytes `text` stands for, or the error base64 finds first.
std::expected<std::string, DecodeError> decode(std::string_view text, const Engine& engine);

} // namespace eros::core::base64
