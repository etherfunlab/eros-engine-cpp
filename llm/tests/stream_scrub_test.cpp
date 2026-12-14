// SPDX-License-Identifier: MIT
#include "eros/core/text.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/llm/regex.hpp"
#include "eros/llm/stream_scrub.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::llm {

namespace {

using model_config::CompiledRegexRule;
using stream_scrub::StreamScrubber;

std::vector<CompiledRegexRule> compile(std::initializer_list<std::string_view> patterns) {
  std::vector<CompiledRegexRule> rules;
  for (const std::string_view pattern : patterns) {
    auto regex = regex::Regex::compile(pattern);
    REQUIRE(regex.has_value());
    rules.push_back({.models = {"m"}, .regex = std::move(*regex), .replacement = ""});
  }
  return rules;
}

// The rules the production configuration carries: the bracket strip, then two head rules.
std::vector<CompiledRegexRule> production_rules() {
  return compile({
      R"(\[[^\]]*\])",
      "^嗯(?:\\.{3,6}|…{1,2})\\s*",
      "^(?:[(（][^)）]*[)）]|\\.{3,6}\\s*|…{1,2}\\s*)",
  });
}

// The code points of `text`, each as its own string.
std::vector<std::string> chars_of(std::string_view text) {
  std::vector<std::string> chars;
  for (std::size_t pos = 0; pos < text.size();) {
    const std::size_t start = pos;
    core::next_char(text, pos);
    chars.emplace_back(text.substr(start, pos - start));
  }
  return chars;
}

// What `text` streams to when it arrives in two deltas cut after `split` code points.
std::string stream_in_two(const std::vector<CompiledRegexRule>& rules, std::string_view text,
                          std::size_t split) {
  const std::vector<std::string> chars = chars_of(text);
  std::string first;
  std::string second;
  for (std::size_t i = 0; i < chars.size(); ++i) {
    (i < split ? first : second) += chars[i];
  }
  StreamScrubber scrubber{rules, "m"};
  std::string got = scrubber.push(first);
  got += scrubber.push(second);
  got += scrubber.finish();
  return got;
}

} // namespace

TEST_CASE("stream_scrub::a scrubber is move-only") {
  static_assert(!std::is_copy_constructible_v<StreamScrubber>);
  static_assert(!std::is_copy_assignable_v<StreamScrubber>);
  static_assert(std::is_nothrow_move_constructible_v<StreamScrubber>);
  static_assert(std::is_nothrow_move_assignable_v<StreamScrubber>);

  const auto rules = compile({R"(\[[^\]]*\])"});
  StreamScrubber first{rules, "m"};
  CHECK(first.push("a[b") == "a");
  StreamScrubber second{std::move(first)};
  CHECK(second.push("c]d") == "d");
  StreamScrubber third{rules, "m"};
  third = std::move(second);
  CHECK(third.finish() == "");
}

TEST_CASE("stream_scrub::the stream equals the whole-text apply for every split") {
  const auto rules = production_rules();
  const std::vector<std::string> texts = {
      "你好呀[你的照片：海边]今天如何",
      "嗯......其实我在想你",
      "（轻轻靠近）说吧",
      "[你的照片：自拍]",
      "多个[a]中间[b]结尾",
      "[bracket]嗯...紧接着说",
      "no artifacts here at all",
      "[😀]嗯……🎉好[你的照片：海边😀]再见",
      "（😀轻轻靠近😀）说吧[🎉]",
      "👨‍👩‍👧[x]👨‍👩‍👧",
      "é[ñ]ü嗯...ö",
      "start[unterminated tail",
  };
  for (const std::string& text : texts) {
    const std::string expected = model_config::apply_output_regex(rules, "m", text).cleaned;
    const std::size_t count = chars_of(text).size();
    for (std::size_t split = 0; split <= count; ++split) {
      INFO("text=" << text << " split=" << split);
      CHECK(stream_in_two(rules, text, split) == expected);
    }
  }
}

TEST_CASE("stream_scrub::a span longer than any cap is held, never leaked") {
  const auto rules = production_rules();
  std::string text = "前文[";
  for (int i = 0; i < 300; ++i) {
    text += "藏";
  }
  text += "]后文";
  StreamScrubber scrubber{rules, "m"};
  std::string got;
  for (const std::string& ch : chars_of(text)) {
    got += scrubber.push(ch);
    CHECK(got.find("藏") == std::string::npos);
  }
  got += scrubber.finish();
  CHECK(got == "前文后文");
}

TEST_CASE("stream_scrub::an unterminated open is flushed verbatim at the end") {
  const auto rules = compile({R"(\[[^\]]*\])"});
  const std::string text = "start[" + std::string(400, 'x');
  StreamScrubber scrubber{rules, "m"};
  CHECK(scrubber.push(text) == "start");
  CHECK(scrubber.finish() == "[" + std::string(400, 'x'));
}

TEST_CASE("stream_scrub::a head prefix that can no longer match streams before the end") {
  const auto rules = compile({"^嗯(?:\\.{3,6}|…{1,2})\\s*"});
  StreamScrubber scrubber{rules, "m"};
  // The decision bound of the core `嗯` plus six dots is nine bytes: the first chunk crosses it.
  CHECK(scrubber.push("嗯嗯今天天气不错吧") == "嗯嗯今天天气不错吧");
  CHECK(scrubber.push("我们出去走走") == "我们出去走走");
  CHECK(scrubber.finish() == "");
}

TEST_CASE("stream_scrub::a head rule with no bound holds a dead prefix to the end") {
  const auto rules = compile({"^嗯+"});
  StreamScrubber scrubber{rules, "m"};
  CHECK(scrubber.push("好嗯") == "");
  CHECK(scrubber.push("吧") == "");
  CHECK(scrubber.finish() == "好嗯吧");
}

TEST_CASE("stream_scrub::a head match that reaches the end of the buffer may still grow") {
  const auto rules = compile({"^a+"});
  StreamScrubber scrubber{rules, "m"};
  CHECK(scrubber.push("aaa") == "");
  CHECK(scrubber.push("a") == "");
  CHECK(scrubber.push("bc") == "bc");
  CHECK(scrubber.push("d") == "d");
  CHECK(scrubber.finish() == "");
}

TEST_CASE("stream_scrub::an opaque rule holds everything to the end") {
  const auto rules = compile({R"((?s)<think>.*?</think>\s*)"});
  StreamScrubber scrubber{rules, "m"};
  CHECK(scrubber.push("before<think>hid") == "");
  CHECK(scrubber.push("den</think>after") == "");
  CHECK(scrubber.finish() == "beforeafter");
}

TEST_CASE("stream_scrub::a model no rule names is passed through") {
  const auto rules = production_rules();
  StreamScrubber scrubber{rules, "other/model"};
  CHECK(scrubber.push("verbatim [not stripped] text") == "verbatim [not stripped] text");
  CHECK(scrubber.finish() == "");
}

TEST_CASE("stream_scrub::a flush cascades through the rules after it") {
  // The opaque rule releases its text at the end; the head rule after it then sees that text.
  const auto rules = compile({R"((?s)<think>.*?</think>\s*)", "^嗯\\.{3}"});
  StreamScrubber scrubber{rules, "m"};
  CHECK(scrubber.push("<think>t</think>嗯...好") == "");
  CHECK(scrubber.finish() == "好");
}

} // namespace eros::llm
