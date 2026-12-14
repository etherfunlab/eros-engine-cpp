// SPDX-License-Identifier: MIT
#include "eros/llm/regex.hpp"

#include "regex_size_internal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <limits>
#include <string_view>

namespace eros::llm {

namespace {

constexpr std::size_t UNLIMITED = std::numeric_limits<std::size_t>::max() / 2;

regex::Hir parsed(std::string_view pattern) {
  auto hir = regex::parse(pattern);
  REQUIRE(hir.has_value());
  return std::move(*hir);
}

} // namespace

TEST_CASE("regex::nfa_memory_usage equals what the crate's NFA builder holds") {
  // Each size is the smallest `size_limit` under which regex 1.13.1 compiles the pattern, which is
  // the larger of its forward and reverse NFAs.
  struct Known {
    std::string_view pattern;
    std::size_t bytes;
  };
  const auto known = std::to_array<Known>({
      {.pattern = R"(\[[^\]]*\])", .bytes = 1248},
      {.pattern = "^嗯(?:\\.{3,6}|…{1,2})\\s*", .bytes = 1672},
      {.pattern = R"((?s)<think>.*?</think>\s*)", .bytes = 2348},
      {.pattern = R"(\s*\[note:[^\]]*\]\s*$)", .bytes = 2800},
      {.pattern = R"(\p{Han}+)", .bytes = 3804},
      {.pattern = R"(\w+)", .bytes = 50084},
      {.pattern = R"([a-z]{1000})", .bytes = 72208},
      {.pattern = R"(\w+@\w+\.\w+)", .bytes = 150060},
      {.pattern = R"(\w{10})", .bytes = 499464},
      {.pattern = R"(\w{20})", .bytes = 998976},
      {.pattern = R"(\p{L}{25})", .bytes = 1070972},
      {.pattern = R"(.{1000})", .bytes = 1000144},
      {.pattern = R"(\s{1000})", .bytes = 680208},
      {.pattern = R"((?:\p{Han}|\p{Hiragana}|\p{Katakana}){1,20})", .bytes = 101064},
  });
  for (const auto& [pattern, bytes] : known) {
    CAPTURE(pattern);
    CHECK(regex::nfa_memory_usage(parsed(pattern), UNLIMITED) == bytes);
  }
}

TEST_CASE("regex::nfa_memory_usage stops at the first state past the limit") {
  constexpr std::size_t limit = std::size_t{1} << 20U;
  const std::size_t stopped = regex::nfa_memory_usage(parsed(R"(\w{1000})"), limit);
  CHECK(stopped > limit);
  // One state, and a sparse state's transitions, is all that is added past the limit.
  CHECK(stopped < limit + 4096);
}

} // namespace eros::llm
