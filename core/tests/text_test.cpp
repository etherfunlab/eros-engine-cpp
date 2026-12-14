// SPDX-License-Identifier: MIT
#include "eros/core/text.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

using namespace std::string_view_literals;

using eros::core::char_count;
using eros::core::is_valid_utf8;
using eros::core::is_whitespace;
using eros::core::next_char;
using eros::core::push_char;
using eros::core::trim;
using eros::core::trim_end;
using eros::core::trim_end_matches;
using eros::core::trim_matches;
using eros::core::trim_start;
using eros::core::trim_start_matches;

namespace {

// Whether `fn(std::forward<S>(s))` compiles: a view of a temporary string must not.
template <class S>
concept Trimmable = requires(S&& s) { trim(std::forward<S>(s)); };
template <class S>
concept TrimmableStart = requires(S&& s) { trim_start(std::forward<S>(s)); };
template <class S>
concept TrimmableEnd = requires(S&& s) { trim_end(std::forward<S>(s)); };

static_assert(Trimmable<std::string&>);
static_assert(Trimmable<const std::string&>);
static_assert(Trimmable<std::string_view>);
static_assert(Trimmable<decltype("abc")>);
static_assert(!Trimmable<std::string>);
static_assert(!Trimmable<const std::string>);
static_assert(TrimmableStart<std::string&> && TrimmableStart<decltype("abc")> &&
              !TrimmableStart<std::string>);
static_assert(TrimmableEnd<std::string&> && TrimmableEnd<decltype("abc")> &&
              !TrimmableEnd<std::string>);

constexpr auto is_quote = [](char32_t c) { return c == U'"'; };
template <class S>
concept QuoteTrimmable = requires(S&& s) {
  trim_start_matches(std::forward<S>(s), is_quote);
  trim_end_matches(std::forward<S>(s), is_quote);
  trim_matches(std::forward<S>(s), is_quote);
};
static_assert(QuoteTrimmable<std::string&> && QuoteTrimmable<decltype("abc")> &&
              QuoteTrimmable<std::string_view> && !QuoteTrimmable<std::string> &&
              !QuoteTrimmable<const std::string>);

} // namespace

TEST_CASE("text::char_count counts code points, not bytes") {
  REQUIRE(char_count("") == 0);
  REQUIRE(char_count("abc") == 3);
  REQUIRE(char_count("a\xC3\xA9") == 2);
  REQUIRE(char_count("\xE5\x91\xA8\xE6\x9C\xAB\xE7\x88\xAC\xE5\xB1\xB1") == 4);
  REQUIRE(char_count("\xF0\x9F\x98\x80x") == 2);
  // A sequence cut off by the end of the text still counts once.
  REQUIRE(char_count("x\xE3\x80") == 2);
}

TEST_CASE("text::next_char reads one code point and moves past it") {
  const std::string_view text = "a\xC3\xA9\xE5\x91\xA8\xF0\x9F\x98\x80z";
  std::size_t pos = 0;
  REQUIRE(next_char(text, pos) == U'a');
  REQUIRE(pos == 1);
  REQUIRE(next_char(text, pos) == U'\u00E9');
  REQUIRE(pos == 3);
  REQUIRE(next_char(text, pos) == U'\u5468');
  REQUIRE(pos == 6);
  REQUIRE(next_char(text, pos) == U'\U0001F600');
  REQUIRE(pos == 10);
  REQUIRE(next_char(text, pos) == U'z');
  REQUIRE(pos == text.size());
}

TEST_CASE("text::next_char starts where pos says and reads a cut-off sequence as zero bits") {
  std::size_t pos = 1;
  REQUIRE(next_char("a\xE3\x80\x8C", pos) == U'\u300C');
  REQUIRE(pos == 4);
  // `E3 80` is U+3000 with its last byte missing: three bytes wide, past the end of two.
  pos = 0;
  REQUIRE(next_char("\xE3\x80", pos) == U'\u3000');
  REQUIRE(pos == 3);
}

TEST_CASE("text::push_char appends the UTF-8 of a code point at every width") {
  std::string out;
  push_char(out, U'a');
  push_char(out, U'\u00E9');
  push_char(out, U'\u5468');
  push_char(out, U'\U0001F600');
  REQUIRE(out == "a\xC3\xA9\xE5\x91\xA8\xF0\x9F\x98\x80");

  // Both ends of each width.
  for (const char32_t c : U"\0\x7F\x80\u07FF\u0800\uFFFF\U00010000\U0010FFFF"sv) {
    std::string one;
    push_char(one, c);
    std::size_t pos = 0;
    REQUIRE(next_char(one, pos) == c);
    REQUIRE(pos == one.size());
  }
}

TEST_CASE("text::is_whitespace is the Unicode White_Space property") {
  for (const char32_t c :
       U"\t\n\v\f\r \u0085\u00A0\u1680\u2000\u2005\u200A\u2028\u2029\u202F\u205F\u3000"sv) {
    REQUIRE(is_whitespace(c));
  }
  // Neighbours of the ranges, and the characters that are not White_Space: the zero-width space
  // U+200B, the word joiner U+2060, the Mongolian vowel separator U+180E, the byte order mark.
  for (const char32_t c : U"\0\b\x0E\x1F!\x84\x86\x9F\xA1\u167F\u1681\u180E\u1FFF\u200B\u2027\u202A"
                          U"\u202E\u2030\u205E\u2060\u2FFF\u3001\uFEFF"sv) {
    REQUIRE(!is_whitespace(c));
  }
}

TEST_CASE("text::trim removes Unicode white space at both ends and keeps what is inside") {
  REQUIRE(trim("") == "");
  REQUIRE(trim(" \t\r\n") == "");
  REQUIRE(trim("  a b  ") == "a b");
  // U+3000, U+00A0, U+2003, U+0085 and U+2028 are White_Space; U+200B is not.
  REQUIRE(trim("\xE3\x80\x80x\xC2\xA0") == "x");
  REQUIRE(trim("\xE2\x80\x83x\xE2\x80\xA8") == "x");
  REQUIRE(trim("\xC2\x85x\xC2\x85") == "x");
  REQUIRE(trim("\xE2\x80\x8Bx") == "\xE2\x80\x8Bx");
  REQUIRE(trim("\xE3\x80\x80\xE3\x80\x80") == "");
}

TEST_CASE("text::trim_start and trim_end each remove one end") {
  REQUIRE(trim_start("  a b  ") == "a b  ");
  REQUIRE(trim_end("  a b  ") == "  a b");
  REQUIRE(trim_start("\xE3\x80\x80\xC2\xA0x\xC2\xA0") == "x\xC2\xA0");
  REQUIRE(trim_end("\xC2\xA0x\xC2\xA0\xE3\x80\x80") == "\xC2\xA0x");
  REQUIRE(trim_start("").empty());
  REQUIRE(trim_end("").empty());
  REQUIRE(trim_start(" \t").empty());
  REQUIRE(trim_end(" \t").empty());
  REQUIRE(trim_start("x ") == "x ");
  REQUIRE(trim_end(" x") == " x");
  // The view points into the text it was given.
  const std::string text = "  ab  ";
  REQUIRE(trim(text).data() == text.data() + 2);
  REQUIRE(trim_start(text).data() == text.data() + 2);
  REQUIRE(trim_end(text).data() == text.data());
}

TEST_CASE("text::trim stays inside the text when a lead byte is cut off") {
  // A sequence whose continuation bytes are missing reads them as zero bits: `E3 80` decodes as
  // U+3000, three bytes wide, past the end of a two-byte text.
  REQUIRE_NOTHROW(trim("\xE3"));
  REQUIRE_NOTHROW(trim("\xE3\x80"));
  REQUIRE(trim("\xE3\x80").empty());
  REQUIRE(trim("\xE3").empty());
  REQUIRE(trim_start("\xE3\x80").empty());
  REQUIRE(trim_end("\xE3\x80").empty());
  // A cut-off lead byte that does not decode to white space is kept.
  REQUIRE(trim("\xF0") == "\xF0");
}

TEST_CASE("text::trim_matches removes the code points a closure accepts at the ends") {
  const auto is_corner = [](char32_t c) { return c == U'\u300C' || c == U'\u300D'; };
  REQUIRE(trim_matches("\"\"hi\"\"\"", is_quote) == "hi");
  REQUIRE(trim_start_matches("\"\"hi\"\"", is_quote) == "hi\"\"");
  REQUIRE(trim_end_matches("\"\"hi\"\"", is_quote) == "\"\"hi");
  // Three-byte code points, in any order, and white space is only what the closure says.
  REQUIRE(trim_matches("\xE3\x80\x8D\xE3\x80\x8C hi \xE3\x80\x8C\xE3\x80\x8D", is_corner) ==
          " hi ");
  REQUIRE(trim_matches("\xE3\x80\x8C\xE3\x80\x8D\xE3\x80\x8C", is_corner).empty());
  REQUIRE(trim_matches("", is_quote).empty());
  REQUIRE(trim_matches("\"", is_quote).empty());
  REQUIRE(trim_matches("a\"b", is_quote) == "a\"b");
  // Code points that only look alike are not matched: the closure sees whole code points.
  REQUIRE(trim_matches("\xE3\x80\x8Cx", is_quote) == "\xE3\x80\x8Cx");
  // The view points into the text it was given.
  const std::string text = "\"x\"";
  REQUIRE(trim_matches(text, is_quote).data() == text.data() + 1);
}

TEST_CASE("text::is_valid_utf8 accepts well-formed UTF-8 only") {
  REQUIRE(is_valid_utf8(""));
  REQUIRE(is_valid_utf8("ascii \x7F"));
  REQUIRE(is_valid_utf8("\xC2\x80 é 中 😀 \xED\x9F\xBF \xEE\x80\x80 \xF4\x8F\xBF\xBF"));
  REQUIRE(!is_valid_utf8("\xFF"));
  REQUIRE(!is_valid_utf8("\x80"));
  REQUIRE(!is_valid_utf8("\xC0\x80"));
  REQUIRE(!is_valid_utf8("\xC1\xBF"));
  REQUIRE(!is_valid_utf8("\xE0\x9F\xBF"));
  REQUIRE(!is_valid_utf8("\xED\xA0\x80"));
  REQUIRE(!is_valid_utf8("\xF0\x8F\xBF\xBF"));
  REQUIRE(!is_valid_utf8("\xF4\x90\x80\x80"));
  REQUIRE(!is_valid_utf8("\xF5\x80\x80\x80"));
  REQUIRE(!is_valid_utf8("\xE4\xB8"));
  REQUIRE(!is_valid_utf8("a\xC3"));
  REQUIRE(!is_valid_utf8("\xC3("));
}

TEST_CASE("text::from_utf8_lossy replaces each maximal invalid subpart with one U+FFFD") {
  using eros::core::from_utf8_lossy;
  REQUIRE(from_utf8_lossy("") == "");
  REQUIRE(from_utf8_lossy("ascii é 中 😀 \xEF\xBB\xBF") == "ascii é 中 😀 \xEF\xBB\xBF");
  REQUIRE(from_utf8_lossy("\xFF\xFE") == "��");
  REQUIRE(from_utf8_lossy("\xC3(") == "�(");
  REQUIRE(from_utf8_lossy("\xE2\x82"
                          "A") == "�A");
  REQUIRE(from_utf8_lossy("\xF0\x9F\x98") == "�");
  REQUIRE(from_utf8_lossy("\xC0\xAF") == "��");
  REQUIRE(from_utf8_lossy("\xED\xA0\x80") == "���");
  REQUIRE(from_utf8_lossy("\xE0\x80\x80") == "���");
  REQUIRE(from_utf8_lossy("\xF0\x8F\xBF\xBF") == "����");
  REQUIRE(from_utf8_lossy("\xF4\x90\x80\x80") == "����");
  REQUIRE(from_utf8_lossy("\xF5\x80") == "��");
  REQUIRE(from_utf8_lossy("\xE4\xBD\xA0\xE5\xA5") == "你�");
  REQUIRE(from_utf8_lossy("a\x80"
                          "b") == "a�b");
}
