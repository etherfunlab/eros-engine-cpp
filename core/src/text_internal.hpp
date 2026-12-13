// SPDX-License-Identifier: MIT
#pragma once

// Text helpers the modules share and Rust's `str` has: only the `.cpp` files of the core library
// and its tests include this header.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

namespace eros::core::detail {

// The code point `text` holds at `at`, and the bytes it takes. `text` is expected to be valid
// UTF-8; a sequence cut off by the end of `text` reads its missing bytes as zero bits, so the
// width can reach past the end but a read never does.
inline std::pair<char32_t, std::size_t> decode(std::string_view text, std::size_t at) {
  const auto byte = [&text](std::size_t i) {
    return i < text.size() ? static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])) : 0U;
  };
  const std::uint32_t lead = byte(at);
  if (lead < 0x80U) {
    return {static_cast<char32_t>(lead), 1};
  }
  if (lead < 0xE0U) {
    return {static_cast<char32_t>(((lead & 0x1FU) << 6U) | (byte(at + 1) & 0x3FU)), 2};
  }
  if (lead < 0xF0U) {
    return {static_cast<char32_t>(((lead & 0x0FU) << 12U) | ((byte(at + 1) & 0x3FU) << 6U) |
                                  (byte(at + 2) & 0x3FU)),
            3};
  }
  return {static_cast<char32_t>(((lead & 0x07U) << 18U) | ((byte(at + 1) & 0x3FU) << 12U) |
                                ((byte(at + 2) & 0x3FU) << 6U) | (byte(at + 3) & 0x3FU)),
          4};
}

// `str::chars().count()`: the number of code points in `text`.
inline std::size_t char_count(std::string_view text) {
  std::size_t count = 0;
  for (std::size_t at = 0; at < text.size(); at += decode(text, at).second) {
    ++count;
  }
  return count;
}

// The Unicode White_Space property, which `char::is_whitespace` and so `str::trim` follow.
inline bool is_whitespace(char32_t c) {
  return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
         (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
         c == 0x3000;
}

// `str::trim`: `text` without the white space at either end. The result is a view into `text`.
inline std::string_view trim(std::string_view text) {
  std::size_t start = 0;
  while (start < text.size()) {
    const auto [c, width] = decode(text, start);
    if (!is_whitespace(c)) {
      break;
    }
    // A cut-off sequence is as wide as it would be whole; the view ends where `text` does.
    start = std::min(start + width, text.size());
  }
  std::size_t end = text.size();
  while (end > start) {
    // The last code point starts at the last byte that is not a continuation byte.
    std::size_t last = end - 1;
    while (last > start && (static_cast<unsigned char>(text[last]) & 0xC0U) == 0x80U) {
      --last;
    }
    if (!is_whitespace(decode(text, last).first)) {
      break;
    }
    end = last;
  }
  return text.substr(start, end - start);
}

} // namespace eros::core::detail
