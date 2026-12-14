// SPDX-License-Identifier: MIT
#include "eros/llm/regex.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

namespace eros::llm {

namespace {

regex::Regex compiled(std::string_view pattern, std::size_t limit = regex::DEFAULT_SIZE_LIMIT) {
  auto re = regex::Regex::compile(pattern, limit);
  REQUIRE(re.has_value());
  return std::move(*re);
}

using Matches = std::vector<regex::Match>;

regex::Match at(std::size_t start, std::size_t end) {
  return regex::Match{.start = start, .end = end};
}

} // namespace

TEST_CASE("regex::compile gives a syntax error or a refusal as parse does") {
  for (const std::string_view pattern : {"a)", "[z-a]", "\\bfoo(", "(?i)a)", "a{1001}"}) {
    const auto parsed = regex::parse(pattern);
    const auto re = regex::Regex::compile(pattern);
    REQUIRE(!parsed.has_value());
    REQUIRE(!re.has_value());
    CHECK(re.error() == parsed.error());
  }
  // A refusal comes before a syntax error that follows it.
  const auto refused = regex::Regex::compile("\\bfoo(");
  REQUIRE(!refused.has_value());
  CHECK(std::holds_alternative<regex::Error::Refused>(refused.error().value));
}

TEST_CASE("regex::compile refuses a pattern the crate might turn away as too big") {
  constexpr std::size_t mib = std::size_t{1} << 20U;
  // `\w{20}` takes the crate's NFA 998,976 bytes; `\w{21}` more than a MiB.
  CHECK(regex::Regex::compile("\\w{20}", mib).has_value());
  for (const std::string_view pattern :
       {"\\w{21}", "\\w{30}", "\\w{47}", "\\w{100}", "\\w{1000}"}) {
    const auto re = regex::Regex::compile(pattern, mib);
    REQUIRE(!re.has_value());
    CHECK(std::holds_alternative<regex::Error::Refused>(re.error().value));
  }
  // A pattern under the limit by less than 4 KiB is refused too: `\w{20}` counts 998,976 bytes.
  CHECK(!regex::Regex::compile("\\w{20}", 1'000'000).has_value());
  CHECK(!regex::Regex::compile("\\w{20}", 1'003'071).has_value());
  CHECK(regex::Regex::compile("\\w{20}", 1'003'072).has_value());
  // The default limit takes `\w{100}`.
  CHECK(regex::Regex::compile("\\w{100}").has_value());
}

TEST_CASE("regex::compile takes the patterns a BYOK rule is likely to hold at the BYOK limit") {
  // Each counts about 0.992 of a MiB.
  constexpr std::size_t mib = std::size_t{1} << 20U;
  for (const std::string_view pattern :
       {R"(\[[^\]]{0,1000}\])", ".{0,1000}", R"([^\n]{0,1000})", R"(\s*\[[^\]]{1,1000}\]\s*$)"}) {
    CAPTURE(pattern);
    CHECK(regex::Regex::compile(pattern, mib).has_value());
  }
}

TEST_CASE("regex::compile refuses nested counts RE2 cannot compile") {
  // The product of the counts passes 1000, however small the program is.
  const auto nested = regex::Regex::compile("(?:a{50}){50}");
  REQUIRE(!nested.has_value());
  CHECK(std::holds_alternative<regex::Error::Refused>(nested.error().value));
  CHECK(regex::Regex::compile("(?:a{10}){100}").has_value());
}

TEST_CASE("regex::the default size limit is the regex crate's") {
  CHECK(regex::DEFAULT_SIZE_LIMIT == std::size_t{10} * 1024 * 1024);
}

TEST_CASE("regex::a regex keeps its pattern and its syntax tree") {
  const regex::Regex re = compiled("a+(b)");
  CHECK(re.as_str() == "a+(b)");
  CHECK(re.hir() == regex::parse("a+(b)").value());
}

TEST_CASE("regex::a copy matches as the original does") {
  regex::Regex copy = compiled("(?:)");
  {
    const regex::Regex original = compiled("a+");
    copy = original;
  }
  CHECK(copy.as_str() == "a+");
  CHECK(copy.find("baab") == std::optional<regex::Match>{at(1, 3)});
}

TEST_CASE("regex::find_iter skips an empty match where the last match ended") {
  CHECK(compiled("a*").find_iter("baaab") == Matches{at(0, 0), at(1, 4), at(5, 5)});
  CHECK(compiled("a|").find_iter("abba") == Matches{at(0, 1), at(2, 2), at(3, 4)});
  CHECK(compiled("").find_iter("") == Matches{at(0, 0)});
}

TEST_CASE("regex::an empty match never splits a UTF-8 sequence") {
  // `☃` is three bytes: the matches fall at 0 and 3 only.
  CHECK(compiled("a*").find_iter("\xE2\x98\x83") == Matches{at(0, 0), at(3, 3)});
  CHECK(compiled("").find_iter("\xF0\x9F\x98\x80z") == Matches{at(0, 0), at(4, 4), at(5, 5)});
  CHECK(compiled("\\s*").find_iter("世 界") == Matches{at(0, 0), at(3, 4), at(7, 7)});
}

TEST_CASE("regex::replace takes one match and replace_all every match") {
  const regex::Regex re = compiled("a");
  CHECK(re.replace("banana", "x") == "bxnana");
  CHECK(re.replace_all("banana", "x") == "bxnxnx");
  CHECK(re.replace_all("bnn", "x") == "bnn");
  CHECK(compiled("a*").replace_all("baaac", "-") == "-b-c-");
}

TEST_CASE("regex::a replacement expands $ references as regex-automata's interpolate does") {
  const regex::Regex re = compiled("(?P<foo>a)(b)?");
  CHECK(re.replace("ab", "[$0]") == "[ab]");
  CHECK(re.replace("ab", "[$1$2]") == "[ab]");
  CHECK(re.replace("ab", "[${foo}$2]") == "[ab]");
  CHECK(re.replace("ab", "[$foo]") == "[a]");
  // `$2a` reads as the name `2a`, which names no group; `${2}a` as group 2 and an `a`.
  CHECK(re.replace("ab", "[$2a]") == "[]");
  CHECK(re.replace("ab", "[${2}a]") == "[ba]");
  CHECK(re.replace("a", "[$2]") == "[]");
  CHECK(re.replace("ab", "[$$1]") == "[$1]");
  // Not a reference: `$` alone, before a non-name character, or an unclosed brace.
  CHECK(re.replace("ab", "$") == "$");
  CHECK(re.replace("ab", "$-") == "$-");
  CHECK(re.replace("ab", "${2") == "${2");
  // A brace holds any text; a number may carry a `+`; a number too large for a `usize` is a name.
  CHECK(re.replace("ab", "${+1}") == "a");
  CHECK(re.replace("ab", "${ 1}") == "");
  CHECK(re.replace("ab", "${99999999999999999999}") == "");
}

TEST_CASE("regex::a group under a zero count keeps its number") {
  // `(?P<x>a){0}` leaves no capture in the syntax tree, but the next group is still the second.
  const regex::Regex re = compiled("(?P<x>a){0}(?P<y>b)(c)");
  CHECK(re.replace("bc", "[$1|$2|$3]") == "[|b|c]");
  CHECK(re.replace("bc", "[${x}|${y}]") == "[|b]");
}

TEST_CASE("regex::searches from several threads agree") {
  const regex::Regex re = compiled("\\p{Han}+|\\d+");
  const std::string text = "ab12世界cd345你好";
  const Matches expected{at(2, 4), at(4, 10), at(12, 15), at(15, 21)};
  std::atomic<int> wrong{0};
  std::vector<std::thread> threads;
  threads.reserve(4);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&re, &text, &expected, &wrong] {
      for (int i = 0; i < 200; ++i) {
        if (re.find_iter(text) != expected) {
          ++wrong;
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  CHECK(wrong == 0);
}

} // namespace eros::llm
