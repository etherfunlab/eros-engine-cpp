// SPDX-License-Identifier: MIT
#pragma once

// Byte-level-BPE garble detection and repair. Some providers return completions whose whitespace
// tokens are not detokenised: a space arrives as `Ġ` (U+0120) and a newline as `Ċ` (U+010A), the
// GPT-2 `bytes_to_unicode` renderings of 0x20 and 0x0A. The detector looks for a high density of
// those two markers and nothing else; legitimate pinyin (`ā`, U+0101) lives in the same range and
// must never be flagged or rewritten.

#include <string>
#include <string_view>

namespace eros::llm::byte_bpe {

// Whether `s` looks like byte-level-BPE garble: at least 8 code points, at least 2 markers, at
// least 3 % of the code points markers, and no real space, newline, tab or carriage return.
bool looks_byte_garbled(std::string_view s);

// `Ġ` to a space and `Ċ` to a newline; the identity on clean text, and idempotent.
std::string repair_byte_bpe(std::string_view s);

} // namespace eros::llm::byte_bpe
