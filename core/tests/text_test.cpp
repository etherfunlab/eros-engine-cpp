// SPDX-License-Identifier: MIT
#include "text_internal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string_view>

using eros::core::detail::trim;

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
