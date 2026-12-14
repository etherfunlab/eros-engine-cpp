// SPDX-License-Identifier: MIT
#include "eros/llm/regex.hpp"

#include "stream_scrub_internal.hpp"

#include "eros/core/text.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace eros::llm {

namespace {

regex::Hir parsed(const std::string& pattern) {
  auto hir = regex::parse(pattern);
  REQUIRE(hir.has_value());
  return std::move(*hir);
}

regex::Hir capture_of(regex::Hir sub) {
  return regex::Hir::capture(regex::Hir::Capture{
      .index = 1,
      .name = std::nullopt,
      .sub = std::make_shared<const regex::Hir>(std::move(sub)),
  });
}

} // namespace

TEST_CASE("regex::concat merges literals across a capture boundary as regex-syntax does") {
  // A non-capturing group leaves no node, so its literal joins its neighbours.
  CHECK(parsed("a(?:b)c") == regex::Hir::literal("abc"));
  // A capture keeps its literal apart from the literals around it.
  CHECK(parsed("a(b)c") == regex::Hir::concat({
                               regex::Hir::literal("a"),
                               capture_of(regex::Hir::literal("b")),
                               regex::Hir::literal("c"),
                           }));
  // A nested concatenation is flattened, and its leading literal joins the one before it.
  const regex::Hir nested = regex::Hir::concat({
      regex::Hir::literal("a"),
      regex::Hir::concat({regex::Hir::literal("b"), capture_of(regex::Hir::literal("c"))}),
  });
  CHECK(nested == regex::Hir::concat({
                      regex::Hir::literal("ab"),
                      capture_of(regex::Hir::literal("c")),
                  }));
  CHECK(nested.properties().minimum_len == std::optional<std::size_t>{3});
  CHECK(nested.properties().explicit_captures_len == 1);
}

TEST_CASE("regex::head_decision_bound strips trailing nullable parts") {
  // `\s*` matches the empty string, so the bound is the `^\[x\]` core's length.
  CHECK(stream_scrub::head_decision_bound(parsed(R"(^\[x\]\s*)")) == std::optional<std::size_t>{3});
  CHECK(stream_scrub::head_decision_bound(parsed(R"(^ab\s*\d*)")) == std::optional<std::size_t>{2});
  // An unbounded part before the tail leaves the bound open.
  CHECK(stream_scrub::head_decision_bound(parsed(R"(^a+\s*)")) == std::nullopt);
  // A pattern that is not a concatenation is its own core.
  CHECK(stream_scrub::head_decision_bound(parsed("a{2,3}")) == std::optional<std::size_t>{3});
}

TEST_CASE("regex::to_string words each error") {
  CHECK(regex::to_string(regex::Error{regex::Error::CompiledTooBig{1048576}}) ==
        "Compiled regex exceeds size limit of 1048576 bytes.");
  CHECK(regex::to_string(regex::Error{regex::Error::Refused{"\\b", 4}}) ==
        "pattern uses \\b at byte 4, outside the supported regular-expression subset");
  const auto refused = regex::parse("abc\\b");
  REQUIRE(!refused.has_value());
  CHECK(refused.error() == regex::Error{regex::Error::Refused{"\\b", 3}});
}

TEST_CASE("regex::a class of many separate code points is built in n log n time, in any order") {
  const bool descending = GENERATE(false, true);
  CAPTURE(descending);
  constexpr char32_t COUNT = 200'000;
  std::string pattern = "[";
  for (char32_t i = 0; i < COUNT; ++i) {
    core::push_char(pattern, 0x10000 + (2 * (descending ? COUNT - 1 - i : i)));
  }
  pattern += ']';
  const auto started = std::chrono::steady_clock::now();
  const auto hir = regex::parse(pattern);
  const auto took = std::chrono::steady_clock::now() - started;
  REQUIRE(hir.has_value());
  const auto* cls = std::get_if<regex::ClassUnicode>(&hir->kind());
  REQUIRE(cls != nullptr);
  CHECK(cls->ranges().size() == COUNT);
  CHECK(cls->ranges().front() == regex::ClassUnicodeRange{0x10000, 0x10000});
  // Shifting the whole class at each code point takes minutes.
  CHECK(took < std::chrono::seconds(10));
}

TEST_CASE("regex::many capture names are checked in n log n time, in any order") {
  const bool descending = GENERATE(false, true);
  CAPTURE(descending);
  constexpr int COUNT = 50'000;
  std::string pattern;
  for (int i = 0; i < COUNT; ++i) {
    const std::string digits = std::to_string(descending ? COUNT - 1 - i : i);
    pattern += "(?<g" + std::string(5 - digits.size(), '0') + digits + ">a)";
  }
  const auto started = std::chrono::steady_clock::now();
  const auto hir = regex::parse(pattern);
  const auto took = std::chrono::steady_clock::now() - started;
  REQUIRE(hir.has_value());
  // Shifting or scanning every earlier name at each name takes minutes.
  CHECK(took < std::chrono::seconds(10));
  const auto duplicate = regex::parse("(?<b>x)(?<a>y)(?<b>z)");
  REQUIRE_FALSE(duplicate.has_value());
  CHECK(regex::to_string(duplicate.error()).find("duplicate capture group name") !=
        std::string::npos);
}

} // namespace eros::llm
