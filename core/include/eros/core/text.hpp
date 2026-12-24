// SPDX-License-Identifier: MIT
#pragma once

// Text helpers Rust's `str` and `char` have and the standard library lacks: Unicode white space
// and alphanumerics, reading and writing one code point of UTF-8, counting code points. Text is
// expected to be valid UTF-8.

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>

namespace eros::core {

// A `std::string` rvalue (also a const one): the argument type a function returning a view into
// its argument deletes, so that the view cannot dangle at once. A deleted `std::string&&`
// overload would make a string literal ambiguous; this one leaves literals and lvalues alone:
// `std::string_view f(std::string_view); std::string_view f(StringTemporary auto&&) = delete;`.
template <class T>
concept StringTemporary = std::same_as<std::remove_const_t<T>, std::string>;

// The code point `text` holds at `pos`; `pos` moves past it. A sequence cut off by the end of
// `text` reads its missing bytes as zero bits, so `pos` can end past the end of `text`, but a read
// never goes past it.
inline char32_t next_char(std::string_view text, std::size_t& pos) {
  const auto byte = [&text](std::size_t i) {
    return i < text.size() ? static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])) : 0U;
  };
  const std::uint32_t lead = byte(pos);
  if (lead < 0x80U) {
    pos += 1;
    return static_cast<char32_t>(lead);
  }
  if (lead < 0xE0U) {
    const std::uint32_t c = ((lead & 0x1FU) << 6U) | (byte(pos + 1) & 0x3FU);
    pos += 2;
    return static_cast<char32_t>(c);
  }
  if (lead < 0xF0U) {
    const std::uint32_t c =
        ((lead & 0x0FU) << 12U) | ((byte(pos + 1) & 0x3FU) << 6U) | (byte(pos + 2) & 0x3FU);
    pos += 3;
    return static_cast<char32_t>(c);
  }
  const std::uint32_t c = ((lead & 0x07U) << 18U) | ((byte(pos + 1) & 0x3FU) << 12U) |
                          ((byte(pos + 2) & 0x3FU) << 6U) | (byte(pos + 3) & 0x3FU);
  pos += 4;
  return static_cast<char32_t>(c);
}

// `String::push(c)`: appends the UTF-8 of `c`, which is a Unicode scalar value.
inline void push_char(std::string& out, char32_t c) {
  const auto u = static_cast<std::uint32_t>(c);
  const auto tail = [u](unsigned shift) {
    return static_cast<char>(0x80U | ((u >> shift) & 0x3FU));
  };
  if (u < 0x80U) {
    out.push_back(static_cast<char>(u));
  } else if (u < 0x800U) {
    out.push_back(static_cast<char>(0xC0U | (u >> 6U)));
    out.push_back(tail(0));
  } else if (u < 0x10000U) {
    out.push_back(static_cast<char>(0xE0U | (u >> 12U)));
    out.push_back(tail(6));
    out.push_back(tail(0));
  } else {
    out.push_back(static_cast<char>(0xF0U | (u >> 18U)));
    out.push_back(tail(12));
    out.push_back(tail(6));
    out.push_back(tail(0));
  }
}

// `std::str::from_utf8(bytes).is_ok()`: whether `bytes` is well-formed UTF-8 (no overlong form,
// no surrogate, nothing past U+10FFFF, no cut-off sequence).
inline bool is_valid_utf8(std::string_view bytes) {
  const auto at = [&bytes](std::size_t i) {
    return i < bytes.size() ? static_cast<unsigned char>(bytes[i]) : 0U;
  };
  const auto in = [](unsigned b, unsigned low, unsigned high) { return b >= low && b <= high; };
  for (std::size_t i = 0; i < bytes.size();) {
    const unsigned lead = at(i);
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
    } else {
      return false;
    }
    if (width > 1 && !in(at(i + 1), low, high)) {
      return false;
    }
    for (std::size_t k = 2; k < width; ++k) {
      if (!in(at(i + k), 0x80U, 0xBFU)) {
        return false;
      }
    }
    i += width;
  }
  return true;
}

// `String::from_utf8_lossy(bytes)`: `bytes` with each maximal invalid subpart (a byte that cannot
// start a sequence, or the longest prefix of a sequence that is cut off or broken) replaced by one
// U+FFFD. A BOM is kept.
inline std::string from_utf8_lossy(std::string_view bytes) {
  constexpr std::string_view REPLACEMENT = "\xEF\xBF\xBD";
  const auto in = [](unsigned b, unsigned low, unsigned high) { return b >= low && b <= high; };
  std::string out;
  out.reserve(bytes.size());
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
      out.append(bytes.substr(i, length));
    } else {
      out.append(REPLACEMENT);
    }
    i += length;
  }
  return out;
}

// `str::chars().count()`: the number of code points in `text`.
inline std::size_t char_count(std::string_view text) {
  std::size_t count = 0;
  for (std::size_t pos = 0; pos < text.size();) {
    next_char(text, pos);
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

// `char::is_alphanumeric`: the Alphabetic property, or a number (general category Nd, Nl or No),
// as Rust 1.98.1 (Unicode 17) has them.
bool is_alphanumeric(char32_t c);

// `str::trim_start_matches` with a closure: `text` without the leading code points `pred` accepts.
// The result is a view into `text`.
template <class Pred> std::string_view trim_start_matches(std::string_view text, Pred pred) {
  std::size_t start = 0;
  while (start < text.size()) {
    std::size_t next = start;
    if (!pred(next_char(text, next))) {
      break;
    }
    // A cut-off sequence is as wide as it would be whole; the view ends where `text` does.
    start = std::min(next, text.size());
  }
  return text.substr(start);
}
template <class Pred> std::string_view trim_start_matches(StringTemporary auto&&, Pred) = delete;

// `str::trim_end_matches` with a closure: `text` without the trailing code points `pred`
// accepts. The result is a view into `text`.
template <class Pred> std::string_view trim_end_matches(std::string_view text, Pred pred) {
  std::size_t end = text.size();
  while (end > 0) {
    // The last code point starts at the last byte that is not a continuation byte.
    std::size_t last = end - 1;
    while (last > 0 && (static_cast<unsigned char>(text[last]) & 0xC0U) == 0x80U) {
      --last;
    }
    std::size_t next = last;
    if (!pred(next_char(text, next))) {
      break;
    }
    end = last;
  }
  return text.substr(0, end);
}
template <class Pred> std::string_view trim_end_matches(StringTemporary auto&&, Pred) = delete;

// `str::trim_matches` with a closure: `text` without the code points `pred` accepts at either
// end. The result is a view into `text`.
template <class Pred> std::string_view trim_matches(std::string_view text, Pred pred) {
  return trim_end_matches(trim_start_matches(text, pred), pred);
}
template <class Pred> std::string_view trim_matches(StringTemporary auto&&, Pred) = delete;

// `str::trim_start`: `text` without the white space at its start.
inline std::string_view trim_start(std::string_view text) {
  return trim_start_matches(text, is_whitespace);
}
std::string_view trim_start(StringTemporary auto&&) = delete;

// `str::trim_end`: `text` without the white space at its end.
inline std::string_view trim_end(std::string_view text) {
  return trim_end_matches(text, is_whitespace);
}
std::string_view trim_end(StringTemporary auto&&) = delete;

// `str::trim`: `text` without the white space at either end.
inline std::string_view trim(std::string_view text) { return trim_matches(text, is_whitespace); }
std::string_view trim(StringTemporary auto&&) = delete;

} // namespace eros::core
