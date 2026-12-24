// SPDX-License-Identifier: MIT
// Upstream's tests of `repetition.rs`, translated case by case.
#include "prompt/repetition.hpp"

#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace repetition = eros::server::repetition;
using eros::core::Uuid;
using repetition::cancel_echo;
using repetition::EchoStats;
using repetition::Injected;
using repetition::strip_action_blocks;
using repetition::strip_leading_sentence;

Uuid nth_id(std::size_t n) {
  std::array<std::uint8_t, 16> bytes{};
  bytes[15] = static_cast<std::uint8_t>(n + 1);
  return Uuid::from_bytes(bytes);
}

// Rows of `(role, text)`, the row at `n` under `nth_id(n)`.
std::vector<Injected>
window(std::initializer_list<std::pair<std::string_view, std::string_view>> rows) {
  std::vector<Injected> out;
  for (const auto& [role, text] : rows) {
    out.push_back({.id = nth_id(out.size()), .role = std::string{role}, .text = std::string{text}});
  }
  return out;
}

std::vector<std::string> texts(const std::vector<Injected>& rows) {
  std::vector<std::string> out;
  out.reserve(rows.size());
  for (const Injected& row : rows) {
    out.push_back(row.text);
  }
  return out;
}

std::string times(std::string_view text, std::size_t count) {
  std::string out;
  for (std::size_t i = 0; i < count; ++i) {
    out += text;
  }
  return out;
}

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("repetition::strip_leading_sentence") {
  CHECK(strip_leading_sentence("我看着你，轻轻笑了。然后靠近了一点。") == "然后靠近了一点。");
  CHECK(strip_leading_sentence("怎么了？我在呢。") == "我在呢。");
  CHECK(strip_leading_sentence("好呀~那我们走吧。") == "那我们走吧。");
  CHECK(strip_leading_sentence("唔！你回来了。") == "你回来了。");
  CHECK(strip_leading_sentence("我看着你\n你也看着我") == "你也看着我");
  CHECK(strip_leading_sentence("给你看这个。\n\n[你的照片：海边]") == "[你的照片：海边]");
  // Segments left empty by leading marks are not the sentence.
  CHECK(strip_leading_sentence("。。。我在呢。还有事吗？") == "还有事吗？");
  CHECK(strip_leading_sentence("   我在呢。好久不见。") == "好久不见。");
  // Nothing after the first sentence.
  for (const std::string_view alone : {"我在呢。", "唔", "", "   ", "。。。！"}) {
    CAPTURE(alone);
    CHECK(strip_leading_sentence(alone).empty());
  }
  CHECK(strip_leading_sentence(times("我看着你", 500)).empty());
}

TEST_CASE("repetition::strip_action_blocks") {
  CHECK(strip_action_blocks("她笑了（凑近你）真的吗？") == "她笑了真的吗？");
  CHECK(strip_action_blocks("ok (leans in) sure") == "ok sure");
  CHECK(strip_action_blocks("嗯（笑)好") == "嗯好");
  CHECK(strip_action_blocks("（脸红）嗯（低头不语）好") == "嗯好");
  CHECK(strip_action_blocks("ok （笑） sure") == "ok sure");
  CHECK(strip_action_blocks("（转身离开）\n你来了。") == "你来了。");
  CHECK(strip_action_blocks("（转身离开）").empty());
  // Empty, unclosed and longer than 120 code points: not a block.
  CHECK(strip_action_blocks("a()b") == "a()b");
  CHECK(strip_action_blocks("a（b") == "a（b");
  CHECK(strip_action_blocks("头（" + times("x", 120) + "）尾") == "头尾");
  CHECK(strip_action_blocks("头（" + times("字", 120) + "）尾") == "头尾");
  const std::string oversized = "头（" + times("x", 121) + "）尾";
  CHECK(strip_action_blocks(oversized) == oversized);
}

TEST_CASE("repetition::cancel_echo") {
  SECTION("every occurrence of a duplicate goes") {
    const auto [kept, stats] = cancel_echo(window({
                                               {"user", "在吗"},
                                               {"assistant", "我在呢"},
                                               {"user", "嗯"},
                                               {"assistant", "我在呢"},
                                               {"user", "现在呢"},
                                           }),
                                           nth_id(4));
    CHECK(texts(kept) == Texts{"在吗", "嗯", "现在呢"});
    CHECK(stats == EchoStats{.dropped = 2, .kept = 3, .groups = 1, .max_occ = 2});
  }
  SECTION("the driving row outlives its own duplicate") {
    const auto [kept, stats] =
        cancel_echo(window({{"user", "在吗"}, {"assistant", "嗯嗯"}, {"user", "在吗"}}), nth_id(2));
    CHECK(texts(kept) == Texts{"嗯嗯", "在吗"});
    CHECK(kept.back().id == nth_id(2));
    CHECK(stats == EchoStats{.dropped = 1, .kept = 2, .groups = 1, .max_occ = 2});
  }
  SECTION("one text under two roles is one group") {
    const auto [kept, stats] =
        cancel_echo(window({{"user", "好"}, {"assistant", "好"}, {"user", "走"}}), nth_id(2));
    CHECK(texts(kept) == Texts{"走"});
    CHECK(stats.dropped == 2);
  }
  SECTION("blank texts are no duplicates") {
    const auto [kept, stats] = cancel_echo(
        window({{"assistant", ""}, {"assistant", ""}, {"assistant", " "}, {"user", "走"}}),
        nth_id(3));
    CHECK(kept.size() == 4);
    CHECK(stats.groups == 0);
  }
  SECTION("the statistics count groups and the widest one") {
    const auto [kept, stats] = cancel_echo(window({
                                               {"assistant", "甲"},
                                               {"assistant", "乙"},
                                               {"assistant", "甲"},
                                               {"assistant", "乙"},
                                               {"assistant", "甲"},
                                               {"user", "丙"},
                                           }),
                                           nth_id(5));
    CHECK(kept.size() == 1);
    CHECK(stats == EchoStats{.dropped = 5, .kept = 1, .groups = 2, .max_occ = 3});
  }
  SECTION("without duplicates nothing changes") {
    const auto rows = window({{"user", "在吗"}, {"assistant", "我在呢"}, {"user", "好"}});
    const auto [kept, stats] = cancel_echo(rows, nth_id(2));
    CHECK(texts(kept) == texts(rows));
    CHECK(stats == EchoStats{.dropped = 0, .kept = 3, .groups = 0, .max_occ = 0});
  }
}
