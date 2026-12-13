// SPDX-License-Identifier: MIT
#include "text_internal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string_view>

using eros::core::detail::char_count;
using eros::core::detail::trim;

TEST_CASE("text::char_count counts code points, not bytes") {
  REQUIRE(char_count("") == 0);
  REQUIRE(char_count("abc") == 3);
  REQUIRE(char_count("a\xC3\xA9") == 2);
  REQUIRE(char_count("\xE5\x91\xA8\xE6\x9C\xAB\xE7\x88\xAC\xE5\xB1\xB1") == 4);
  REQUIRE(char_count("\xF0\x9F\x98\x80x") == 2);
  // A sequence cut off by the end of the text still counts once.
  REQUIRE(char_count("x\xE3\x80") == 2);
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

TEST_CASE("text::trim stays inside the text when a lead byte is cut off") {
  // A sequence whose continuation bytes are missing reads them as zero bits: `E3 80` decodes as
  // U+3000, three bytes wide, past the end of a two-byte text.
  REQUIRE_NOTHROW(trim("\xE3"));
  REQUIRE_NOTHROW(trim("\xE3\x80"));
  REQUIRE(trim("\xE3\x80").empty());
  REQUIRE(trim("\xE3").empty());
  // A cut-off lead byte that does not decode to white space is kept.
  REQUIRE(trim("\xF0") == "\xF0");
}
