// SPDX-License-Identifier: MIT
#include "eros/llm/byte_bpe.hpp"

#include "eros/core/text.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace eros::llm::byte_bpe {

namespace {

// Density (in percent) of `Ġ`/`Ċ` glyphs above which a string is treated as byte-BPE garble. A
// clean reply scores about 0; a garbled one far higher, because every space and newline becomes
// a marker.
constexpr std::size_t GARBLE_PCT_THRESHOLD = 3;

// Minimum marker count and length for the garble verdict. Genuine garble from the affected
// providers is substantial (every observed production row was at least 98 chars with dozens of
// markers), whereas a short whitespace-free string carrying one or two `Ġ`/`Ċ` is far more
// likely to be legitimate Maltese, where they are ordinary letters (`Ġgant`, `Ċaw!`).
constexpr std::size_t GARBLE_MIN_MARKERS = 2;
constexpr std::size_t GARBLE_MIN_LEN = 8;

// `Ġ` U+0120, the byte-level-BPE rendering of a space.
constexpr char32_t GLYPH_SPACE = U'Ġ';
// `Ċ` U+010A, the byte-level-BPE rendering of a newline.
constexpr char32_t GLYPH_NEWLINE = U'Ċ';

} // namespace

bool looks_byte_garbled(std::string_view s) {
  const std::size_t total = core::char_count(s);
  if (total < GARBLE_MIN_LEN) {
    return false;
  }
  std::size_t markers = 0;
  std::size_t real_ws = 0;
  for (std::size_t pos = 0; pos < s.size();) {
    switch (core::next_char(s, pos)) {
    case GLYPH_SPACE:
    case GLYPH_NEWLINE:
      ++markers;
      break;
    case U' ':
    case U'\n':
    case U'\t':
    case U'\r':
      ++real_ws;
      break;
    default:
      break;
    }
  }
  // Genuine byte-BPE garble converts every whitespace byte into a marker, so a garbled string
  // carries many `Ġ`/`Ċ` and no real whitespace. `real_ws == 0` excludes multi-word text in
  // languages where they are letters (Maltese keeps real spaces); the marker-count and length
  // floors exclude short whitespace-free Maltese words.
  return real_ws == 0 && markers >= GARBLE_MIN_MARKERS &&
         markers * 100 >= total * GARBLE_PCT_THRESHOLD;
}

std::string repair_byte_bpe(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t pos = 0; pos < s.size();) {
    const std::size_t start = pos;
    const char32_t c = core::next_char(s, pos);
    if (c == GLYPH_SPACE) {
      out.push_back(' ');
    } else if (c == GLYPH_NEWLINE) {
      out.push_back('\n');
    } else {
      out.append(s.substr(start, pos - start));
    }
  }
  return out;
}

} // namespace eros::llm::byte_bpe
