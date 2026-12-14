// SPDX-License-Identifier: MIT
#include "eros/core/text.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/stream_clean.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

using eros::core::next_char;
using eros::core::trim;
using eros::llm::openrouter::clean_response;
using eros::llm::stream_clean::StreamCleaner;

namespace {

// Strings that reach every `clean_response` branch and every kind of unstable tail.
constexpr std::array<std::string_view, 18> CORPUS{
    "plain text with no artifacts at all",
    "  leading and trailing whitespace  ",
    "\"quoted reply\"",
    "「引号回复」",
    "\"「double wrapped」\"",
    "```\nfenced body\n```",
    "```text\nfenced with language tag\n```",
    "```\nno closing fence",
    "```\nA```B",
    "```\nA```B```C",
    "ends with partial fence``",
    "ends in quote run\"」",
    "\"say \"",
    "trailing ideographic space\u3000",
    "trailing nbsp\u00A0",
    "短中文",
    "```",
    "``",
};

// Pushes `chunks` in order. After each push `stable()` extends the one before it and is a prefix
// of the batch text; at the end `full_clean()` is the batch text.
void check_feed(std::string_view whole, const std::vector<std::string_view>& chunks) {
  const std::string batch = clean_response(trim(whole));
  StreamCleaner cleaner;
  std::string previous;
  for (const std::string_view chunk : chunks) {
    cleaner.push(chunk);
    const std::string stable = cleaner.stable();
    REQUIRE(stable.starts_with(previous));
    REQUIRE(batch.starts_with(stable));
    previous = stable;
  }
  REQUIRE(cleaner.full_clean() == batch);
}

} // namespace

TEST_CASE("stream_clean::stable is a monotone prefix of the batch text for every two-chunk split") {
  for (const std::string_view text : CORPUS) {
    for (std::size_t cut = 0; cut <= text.size(); ++cut) {
      if (cut < text.size() && (static_cast<unsigned char>(text[cut]) & 0xC0U) == 0x80U) {
        continue;
      }
      check_feed(text, {text.substr(0, cut), text.substr(cut)});
    }
  }
}

TEST_CASE("stream_clean::stable is a monotone prefix of the batch text under a char-by-char feed") {
  for (const std::string_view text : CORPUS) {
    std::vector<std::string_view> chunks;
    for (std::size_t pos = 0; pos < text.size();) {
      const std::size_t start = pos;
      next_char(text, pos);
      chunks.push_back(text.substr(start, pos - start));
    }
    check_feed(text, chunks);
  }
}

TEST_CASE("stream_clean::StreamCleaner copies carry what was pushed and go on separately") {
  StreamCleaner cleaner;
  cleaner.push("```\nbo");
  StreamCleaner copy = cleaner;
  copy.push("dy\n```");
  cleaner.push("x");
  REQUIRE(copy.full_clean() == "body");
  REQUIRE(cleaner.full_clean() == "box");
}
