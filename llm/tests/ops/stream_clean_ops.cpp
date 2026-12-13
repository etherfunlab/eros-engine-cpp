// SPDX-License-Identifier: MIT
// `stream_clean.*`: `StreamCleaner` fed with chunks. A feed is `{"stable": [...], "full_clean":
// ...}`: `stable()` before the first push and after each push, then `full_clean()` at the end.

#include "eros/core/text.hpp"
#include "eros/llm/stream_clean.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::testing {

namespace {

core::Value feed(const std::vector<std::string_view>& chunks) {
  stream_clean::StreamCleaner cleaner;
  core::Value stable = core::Value::array({cleaner.stable()});
  for (const std::string_view chunk : chunks) {
    cleaner.push(chunk);
    stable.push_back(cleaner.stable());
  }
  return core::Value::object({{"stable", stable}, {"full_clean", cleaner.full_clean()}});
}

// Whether `text` can be cut in two at byte `cut`: not inside a UTF-8 sequence.
bool is_char_boundary(std::string_view text, std::size_t cut) {
  return cut == text.size() || (static_cast<unsigned char>(text[cut]) & 0xC0U) != 0x80U;
}

OpTable stream_clean_ops() {
  OpTable ops;
  // `input.chunks`, pushed in order.
  ops["stream_clean.feed"] = [](const core::Value& input, CaseContext&) {
    const auto chunks = input.at("chunks").get<std::vector<std::string>>();
    return ok(feed({chunks.begin(), chunks.end()}));
  };
  // `input.text` cut in two at each char boundary, from the start to the end, one feed each.
  ops["stream_clean.feed_every_split"] = [](const core::Value& input, CaseContext&) {
    const std::string_view text = input.at("text").get_ref<const std::string&>();
    core::Value feeds = core::Value::array();
    for (std::size_t cut = 0; cut <= text.size(); ++cut) {
      if (is_char_boundary(text, cut)) {
        feeds.push_back(feed({text.substr(0, cut), text.substr(cut)}));
      }
    }
    return ok(std::move(feeds));
  };
  // `input.text` pushed one char at a time.
  ops["stream_clean.feed_by_char"] = [](const core::Value& input, CaseContext&) {
    const std::string_view text = input.at("text").get_ref<const std::string&>();
    std::vector<std::string_view> chunks;
    for (std::size_t pos = 0; pos < text.size();) {
      const std::size_t start = pos;
      core::next_char(text, pos);
      chunks.push_back(text.substr(start, pos - start));
    }
    return ok(feed(chunks));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::stream_clean") { run_area("stream_clean", stream_clean_ops()); }

} // namespace eros::llm::testing
