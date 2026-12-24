// SPDX-License-Identifier: MIT
#include "config/os_str.hpp"

#include "eros/core/debug_str.hpp"

#include <cstddef>
#include <format>
#include <string>
#include <string_view>

namespace eros::server::config {

// `Utf8Chunks::debug`, which `OsStr`'s `{:?}` writes on Unix.
std::string os_str_debug(std::string_view bytes) {
  const auto in = [](unsigned b, unsigned low, unsigned high) { return b >= low && b <= high; };
  std::string out = "\"";
  std::size_t valid_start = 0;
  const auto flush_valid = [&](std::size_t end) {
    const std::string quoted = core::json::debug_str(bytes.substr(valid_start, end - valid_start));
    // `escape_debug` escapes a single quote too, which the `{:?}` of a string does not.
    for (const char c : std::string_view{quoted}.substr(1, quoted.size() - 2)) {
      if (c == '\'') {
        out += "\\'";
      } else {
        out += c;
      }
    }
  };
  for (std::size_t i = 0; i < bytes.size();) {
    const auto lead = static_cast<unsigned char>(bytes[i]);
    std::size_t width = 0;
    unsigned low = 0x80U;
    unsigned high = 0xBFU;
    if (lead < 0x80U) {
      width = 1;
    } else if (in(lead, 0xC2U, 0xDFU)) {
      width = 2;
    } else if (in(lead, 0xE0U, 0xEFU)) {
      width = 3;
      low = lead == 0xE0U ? 0xA0U : 0x80U;
      high = lead == 0xEDU ? 0x9FU : 0xBFU;
    } else if (in(lead, 0xF0U, 0xF4U)) {
      width = 4;
      low = lead == 0xF0U ? 0x90U : 0x80U;
      high = lead == 0xF4U ? 0x8FU : 0xBFU;
    }
    // How many bytes from `i` on belong to a well-formed prefix of the sequence.
    std::size_t length = 1;
    while (length < width && i + length < bytes.size() &&
           in(static_cast<unsigned char>(bytes[i + length]), low, high)) {
      low = 0x80U;
      high = 0xBFU;
      ++length;
    }
    if (width != 0 && length == width) {
      i += length;
      continue;
    }
    flush_valid(i);
    for (std::size_t k = 0; k < length; ++k) {
      out += std::format("\\x{:02X}", static_cast<unsigned char>(bytes[i + k]));
    }
    i += length;
    valid_start = i;
  }
  flush_valid(bytes.size());
  out += '"';
  return out;
}

std::string not_unicode_text(std::string_view bytes) {
  return "environment variable was not valid unicode: " + os_str_debug(bytes);
}

} // namespace eros::server::config
