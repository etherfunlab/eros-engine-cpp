// SPDX-License-Identifier: MIT
#include "serde_json_reader.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <variant>

namespace eros::llm::detail {

namespace {

using namespace std::string_view_literals;

// serde_json's `ErrorCode` texts.
constexpr std::string_view EOF_WHILE_PARSING_LIST = "EOF while parsing a list";
constexpr std::string_view EOF_WHILE_PARSING_OBJECT = "EOF while parsing an object";
constexpr std::string_view EOF_WHILE_PARSING_STRING = "EOF while parsing a string";
constexpr std::string_view EOF_WHILE_PARSING_VALUE = "EOF while parsing a value";
constexpr std::string_view EXPECTED_COLON = "expected `:`";
constexpr std::string_view EXPECTED_LIST_COMMA_OR_END = "expected `,` or `]`";
constexpr std::string_view EXPECTED_OBJECT_COMMA_OR_END = "expected `,` or `}`";
constexpr std::string_view EXPECTED_SOME_IDENT = "expected ident";
constexpr std::string_view EXPECTED_SOME_VALUE = "expected value";
constexpr std::string_view INVALID_ESCAPE = "invalid escape";
constexpr std::string_view INVALID_NUMBER = "invalid number";
constexpr std::string_view NUMBER_OUT_OF_RANGE = "number out of range";
constexpr std::string_view INVALID_UNICODE_CODE_POINT = "invalid unicode code point";
constexpr std::string_view CONTROL_CHARACTER_WHILE_PARSING_STRING =
    "control character (\\u0000-\\u001F) found while parsing a string";
constexpr std::string_view KEY_MUST_BE_A_STRING = "key must be a string";
constexpr std::string_view LONE_LEADING_SURROGATE_IN_HEX_ESCAPE =
    "lone leading surrogate in hex escape";
constexpr std::string_view TRAILING_COMMA = "trailing comma";
constexpr std::string_view TRAILING_CHARACTERS = "trailing characters";
constexpr std::string_view UNEXPECTED_END_OF_HEX_ESCAPE = "unexpected end of hex escape";
constexpr std::string_view RECURSION_LIMIT_EXCEEDED = "recursion limit exceeded";

bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::uint8_t digit_of(char c) { return static_cast<std::uint8_t>(c - '0'); }

// serde_json's `overflow!(a * 10 + b, c)`: whether `a * 10 + b` exceeds `c`.
template <class T> bool overflows(T a, T b, T c) {
  return a >= c / 10 && (a > c / 10 || b > c % 10);
}

// `i32` `+` as upstream's release build runs it: no overflow check, so it wraps. serde_json counts
// the digits of a number's exponent this way.
std::int32_t wrapping_add(std::int32_t a, std::int32_t b) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) + static_cast<std::uint32_t>(b));
}

std::int32_t saturating_add(std::int32_t a, std::int32_t b) {
  const std::int64_t sum = std::int64_t{a} + std::int64_t{b};
  return static_cast<std::int32_t>(std::clamp<std::int64_t>(
      sum, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max()));
}

std::int32_t saturating_sub(std::int32_t a, std::int32_t b) {
  const std::int64_t difference = std::int64_t{a} - std::int64_t{b};
  return static_cast<std::int32_t>(
      std::clamp<std::int64_t>(difference, std::numeric_limits<std::int32_t>::min(),
                               std::numeric_limits<std::int32_t>::max()));
}

// serde_json's `POW10`: 1e0 through 1e308, each the correctly rounded double. `strtod` reads
// `1e<n>` the same in every locale (no decimal point) and rounds correctly in glibc and Apple's
// libc; Apple's libc++ has no floating-point `std::from_chars`.
const std::array<double, 309>& pow10() {
  static const std::array<double, 309> table = [] {
    std::array<double, 309> powers{};
    for (std::size_t i = 0; i < powers.size(); ++i) {
      const std::string text = "1e" + std::to_string(i);
      powers.at(i) = std::strtod(text.c_str(), nullptr);
    }
    return powers;
  }();
  return table;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

std::string expected_suffix(std::string_view expected) {
  return ", expected " + std::string{expected};
}

std::string invalid_type(std::string_view unexpected, std::string_view expected) {
  return "invalid type: " + std::string{unexpected} + expected_suffix(expected);
}

std::string invalid_value(std::string_view unexpected, std::string_view expected) {
  return "invalid value: " + std::string{unexpected} + expected_suffix(expected);
}

std::string unexpected_integer(std::uint64_t v) { return "integer `" + std::to_string(v) + "`"; }

std::string unexpected_integer(std::int64_t v) { return "integer `" + std::to_string(v) + "`"; }

std::string unexpected_float(double v) { return "floating point `" + float_text(v) + "`"; }

core::Value read_any(JsonReader& reader) { return reader.read_value(); }

// The code points above ASCII that Rust's `{:?}` of a string writes as `\u{…}` (control, white
// space, private use, grapheme extender, default ignorable, format control, unassigned), as
// pairs of first and last; derived from Rust 1.98.1 (Unicode 17) and checked whole by the
// `dep.serde_json.debug_escaped_ranges` golden.
constexpr std::u32string_view DEBUG_ESCAPED =
    U"\x80\xa0\xad\xad\x300\x36f\x378\x379\x380\x383\x38b\x38b\x38d\x38d\x3a2\x3a2\x483\x489"
    U"\x530\x530\x557\x558\x58b\x58c\x590\x5bd\x5bf\x5bf\x5c1\x5c2\x5c4\x5c5\x5c7\x5cf\x5eb\x5ee"
    U"\x5f5\x605\x610\x61a\x61c\x61c\x64b\x65f\x670\x670\x6d6\x6dd\x6df\x6e4\x6e7\x6e8\x6ea\x6ed"
    U"\x70e\x70f\x711\x711\x730\x74c\x7a6\x7b0\x7b2\x7bf\x7eb\x7f3\x7fb\x7fd\x816\x819\x81b\x823"
    U"\x825\x827\x829\x82f\x83f\x83f\x859\x85d\x85f\x85f\x86b\x86f\x890\x89f\x8ca\x902\x93a\x93a"
    U"\x93c\x93c\x941\x948\x94d\x94d\x951\x957\x962\x963\x981\x981\x984\x984\x98d\x98e\x991\x992"
    U"\x9a9\x9a9\x9b1\x9b1\x9b3\x9b5\x9ba\x9bc\x9be\x9be\x9c1\x9c6\x9c9\x9ca\x9cd\x9cd\x9cf\x9db"
    U"\x9de\x9de\x9e2\x9e5\x9fe\xa02\xa04\xa04\xa0b\xa0e\xa11\xa12\xa29\xa29\xa31\xa31\xa34\xa34"
    U"\xa37\xa37\xa3a\xa3d\xa41\xa58\xa5d\xa5d\xa5f\xa65\xa70\xa71\xa75\xa75\xa77\xa82\xa84\xa84"
    U"\xa8e\xa8e\xa92\xa92\xaa9\xaa9\xab1\xab1\xab4\xab4\xaba\xabc\xac1\xac8\xaca\xaca\xacd\xacf"
    U"\xad1\xadf\xae2\xae5\xaf2\xaf8\xafa\xb01\xb04\xb04\xb0d\xb0e\xb11\xb12\xb29\xb29\xb31\xb31"
    U"\xb34\xb34\xb3a\xb3c\xb3e\xb3f\xb41\xb46\xb49\xb4a\xb4d\xb5b\xb5e\xb5e\xb62\xb65\xb78\xb82"
    U"\xb84\xb84\xb8b\xb8d\xb91\xb91\xb96\xb98\xb9b\xb9b\xb9d\xb9d\xba0\xba2\xba5\xba7\xbab\xbad"
    U"\xbba\xbbe\xbc0\xbc0\xbc3\xbc5\xbc9\xbc9\xbcd\xbcf\xbd1\xbe5\xbfb\xc00\xc04\xc04\xc0d\xc0d"
    U"\xc11\xc11\xc29\xc29\xc3a\xc3c\xc3e\xc40\xc45\xc57\xc5b\xc5b\xc5e\xc5f\xc62\xc65\xc70\xc76"
    U"\xc81\xc81\xc8d\xc8d\xc91\xc91\xca9\xca9\xcb4\xcb4\xcba\xcbc\xcbf\xcc0\xcc2\xcc2\xcc5\xcdb"
    U"\xcdf\xcdf\xce2\xce5\xcf0\xcf0\xcf4\xd01\xd0d\xd0d\xd11\xd11\xd3b\xd3c\xd3e\xd3e\xd41\xd45"
    U"\xd49\xd49\xd4d\xd4d\xd50\xd53\xd57\xd57\xd62\xd65\xd80\xd81\xd84\xd84\xd97\xd99\xdb2\xdb2"
    U"\xdbc\xdbc\xdbe\xdbf\xdc7\xdcf\xdd2\xdd7\xddf\xde5\xdf0\xdf1\xdf5\xe00\xe31\xe31\xe34\xe3e"
    U"\xe47\xe4e\xe5c\xe80\xe83\xe83\xe85\xe85\xe8b\xe8b\xea4\xea4\xea6\xea6\xeb1\xeb1\xeb4\xebc"
    U"\xebe\xebf\xec5\xec5\xec7\xecf\xeda\xedb\xee0\xeff\xf18\xf19\xf35\xf35\xf37\xf37\xf39\xf39"
    U"\xf48\xf48\xf6d\xf7e\xf80\xf84\xf86\xf87\xf8d\xfbd\xfc6\xfc6\xfcd\xfcd\xfdb\xfff\x102d\x1030"
    U"\x1032\x1037\x1039\x103a\x103d\x103e\x1058\x1059\x105e\x1060\x1071\x1074\x1082\x1082"
    U"\x1085\x1086\x108d\x108d\x109d\x109d\x10c6\x10c6\x10c8\x10cc\x10ce\x10cf\x115f\x1160"
    U"\x1249\x1249\x124e\x124f\x1257\x1257\x1259\x1259\x125e\x125f\x1289\x1289\x128e\x128f"
    U"\x12b1\x12b1\x12b6\x12b7\x12bf\x12bf\x12c1\x12c1\x12c6\x12c7\x12d7\x12d7\x1311\x1311"
    U"\x1316\x1317\x135b\x135f\x137d\x137f\x139a\x139f\x13f6\x13f7\x13fe\x13ff\x1680\x1680"
    U"\x169d\x169f\x16f9\x16ff\x1712\x171e\x1732\x1734\x1737\x173f\x1752\x175f\x176d\x176d"
    U"\x1771\x177f\x17b4\x17b5\x17b7\x17bd\x17c6\x17c6\x17c9\x17d3\x17dd\x17df\x17ea\x17ef"
    U"\x17fa\x17ff\x180b\x180f\x181a\x181f\x1879\x187f\x1885\x1886\x18a9\x18a9\x18ab\x18af"
    U"\x18f6\x18ff\x191f\x1922\x1927\x1928\x192c\x192f\x1932\x1932\x1939\x193f\x1941\x1943"
    U"\x196e\x196f\x1975\x197f\x19ac\x19af\x19ca\x19cf\x19db\x19dd\x1a17\x1a18\x1a1b\x1a1d"
    U"\x1a56\x1a56\x1a58\x1a60\x1a62\x1a62\x1a65\x1a6c\x1a73\x1a7f\x1a8a\x1a8f\x1a9a\x1a9f"
    U"\x1aae\x1b03\x1b34\x1b3d\x1b42\x1b44\x1b4d\x1b4d\x1b6b\x1b73\x1b80\x1b81\x1ba2\x1ba5"
    U"\x1ba8\x1bad\x1be6\x1be6\x1be8\x1be9\x1bed\x1bed\x1bef\x1bfb\x1c2c\x1c33\x1c36\x1c3a"
    U"\x1c4a\x1c4c\x1c8b\x1c8f\x1cbb\x1cbc\x1cc8\x1cd2\x1cd4\x1ce0\x1ce2\x1ce8\x1ced\x1ced"
    U"\x1cf4\x1cf4\x1cf8\x1cf9\x1cfb\x1cff\x1dc0\x1dff\x1f16\x1f17\x1f1e\x1f1f\x1f46\x1f47"
    U"\x1f4e\x1f4f\x1f58\x1f58\x1f5a\x1f5a\x1f5c\x1f5c\x1f5e\x1f5e\x1f7e\x1f7f\x1fb5\x1fb5"
    U"\x1fc5\x1fc5\x1fd4\x1fd5\x1fdc\x1fdc\x1ff0\x1ff1\x1ff5\x1ff5\x1fff\x200f\x2028\x202f"
    U"\x205f\x206f\x2072\x2073\x208f\x208f\x209d\x209f\x20c2\x20ff\x218c\x218f\x242a\x243f"
    U"\x244b\x245f\x2b74\x2b75\x2cef\x2cf1\x2cf4\x2cf8\x2d26\x2d26\x2d28\x2d2c\x2d2e\x2d2f"
    U"\x2d68\x2d6e\x2d71\x2d7f\x2d97\x2d9f\x2da7\x2da7\x2daf\x2daf\x2db7\x2db7\x2dbf\x2dbf"
    U"\x2dc7\x2dc7\x2dcf\x2dcf\x2dd7\x2dd7\x2ddf\x2dff\x2e5e\x2e7f\x2e9a\x2e9a\x2ef4\x2eff"
    U"\x2fd6\x2fef\x3000\x3000\x302a\x302f\x3040\x3040\x3097\x309a\x3100\x3104\x3130\x3130"
    U"\x3164\x3164\x318f\x318f\x31e6\x31ee\x321f\x321f\xa48d\xa48f\xa4c7\xa4cf\xa62c\xa63f"
    U"\xa66f\xa672\xa674\xa67d\xa69e\xa69f\xa6f0\xa6f1\xa6f8\xa6ff\xa7dd\xa7f0\xa802\xa802"
    U"\xa806\xa806\xa80b\xa80b\xa825\xa826\xa82c\xa82f\xa83a\xa83f\xa878\xa87f\xa8c4\xa8cd"
    U"\xa8da\xa8f1\xa8ff\xa8ff\xa926\xa92d\xa947\xa951\xa953\xa95e\xa97d\xa982\xa9b3\xa9b3"
    U"\xa9b6\xa9b9\xa9bc\xa9bd\xa9c0\xa9c0\xa9ce\xa9ce\xa9da\xa9dd\xa9e5\xa9e5\xa9ff\xa9ff"
    U"\xaa29\xaa2e\xaa31\xaa32\xaa35\xaa3f\xaa43\xaa43\xaa4c\xaa4c\xaa4e\xaa4f\xaa5a\xaa5b"
    U"\xaa7c\xaa7c\xaab0\xaab0\xaab2\xaab4\xaab7\xaab8\xaabe\xaabf\xaac1\xaac1\xaac3\xaada"
    U"\xaaec\xaaed\xaaf6\xab00\xab07\xab08\xab0f\xab10\xab17\xab1f\xab27\xab27\xab2f\xab2f"
    U"\xab6c\xab6f\xabe5\xabe5\xabe8\xabe8\xabed\xabef\xabfa\xabff\xd7a4\xd7af\xd7c7\xd7ca"
    U"\xd7fc\xf8ff\xfa6e\xfa6f\xfada\xfaff\xfb07\xfb12\xfb18\xfb1c\xfb1e\xfb1e\xfb37\xfb37"
    U"\xfb3d\xfb3d\xfb3f\xfb3f\xfb42\xfb42\xfb45\xfb45\xfdd0\xfdef\xfe00\xfe0f\xfe1a\xfe2f"
    U"\xfe53\xfe53\xfe67\xfe67\xfe6c\xfe6f\xfe75\xfe75\xfefd\xff00\xff9e\xffa0\xffbf\xffc1"
    U"\xffc8\xffc9\xffd0\xffd1\xffd8\xffd9\xffdd\xffdf\xffe7\xffe7\xffef\xfffb\xfffe\xffff"
    U"\x1000c\x1000c\x10027\x10027\x1003b\x1003b\x1003e\x1003e\x1004e\x1004f\x1005e\x1007f"
    U"\x100fb\x100ff\x10103\x10106\x10134\x10136\x1018f\x1018f\x1019d\x1019f\x101a1\x101cf"
    U"\x101fd\x1027f\x1029d\x1029f\x102d1\x102e0\x102fc\x102ff\x10324\x1032c\x1034b\x1034f"
    U"\x10376\x1037f\x1039e\x1039e\x103c4\x103c7\x103d6\x103ff\x1049e\x1049f\x104aa\x104af"
    U"\x104d4\x104d7\x104fc\x104ff\x10528\x1052f\x10564\x1056e\x1057b\x1057b\x1058b\x1058b"
    U"\x10593\x10593\x10596\x10596\x105a2\x105a2\x105b2\x105b2\x105ba\x105ba\x105bd\x105bf"
    U"\x105f4\x105ff\x10737\x1073f\x10756\x1075f\x10768\x1077f\x10786\x10786\x107b1\x107b1"
    U"\x107bb\x107ff\x10806\x10807\x10809\x10809\x10836\x10836\x10839\x1083b\x1083d\x1083e"
    U"\x10856\x10856\x1089f\x108a6\x108b0\x108df\x108f3\x108f3\x108f6\x108fa\x1091c\x1091e"
    U"\x1093a\x1093e\x1095a\x1097f\x109b8\x109bb\x109d0\x109d1\x10a01\x10a0f\x10a14\x10a14"
    U"\x10a18\x10a18\x10a36\x10a3f\x10a49\x10a4f\x10a59\x10a5f\x10aa0\x10abf\x10ae5\x10aea"
    U"\x10af7\x10aff\x10b36\x10b38\x10b56\x10b57\x10b73\x10b77\x10b92\x10b98\x10b9d\x10ba8"
    U"\x10bb0\x10bff\x10c49\x10c7f\x10cb3\x10cbf\x10cf3\x10cf9\x10d24\x10d2f\x10d3a\x10d3f"
    U"\x10d66\x10d6d\x10d86\x10d8d\x10d90\x10e5f\x10e7f\x10e7f\x10eaa\x10eac\x10eae\x10eaf"
    U"\x10eb2\x10ec1\x10ec8\x10ecf\x10ed9\x10eff\x10f28\x10f2f\x10f46\x10f50\x10f5a\x10f6f"
    U"\x10f82\x10f85\x10f8a\x10faf\x10fcc\x10fdf\x10ff7\x10fff\x11001\x11001\x11038\x11046"
    U"\x1104e\x11051\x11070\x11070\x11073\x11074\x11076\x11081\x110b3\x110b6\x110b9\x110ba"
    U"\x110bd\x110bd\x110c2\x110cf\x110e9\x110ef\x110fa\x11102\x11127\x1112b\x1112d\x11135"
    U"\x11148\x1114f\x11173\x11173\x11177\x11181\x111b6\x111be\x111c0\x111c0\x111c9\x111cc"
    U"\x111cf\x111cf\x111e0\x111e0\x111f5\x111ff\x11212\x11212\x1122f\x11231\x11234\x11237"
    U"\x1123e\x1123e\x11241\x1127f\x11287\x11287\x11289\x11289\x1128e\x1128e\x1129e\x1129e"
    U"\x112aa\x112af\x112df\x112df\x112e3\x112ef\x112fa\x11301\x11304\x11304\x1130d\x1130e"
    U"\x11311\x11312\x11329\x11329\x11331\x11331\x11334\x11334\x1133a\x1133c\x1133e\x1133e"
    U"\x11340\x11340\x11345\x11346\x11349\x1134a\x1134d\x1134f\x11351\x1135c\x11364\x1137f"
    U"\x1138a\x1138a\x1138c\x1138d\x1138f\x1138f\x113b6\x113b6\x113b8\x113b8\x113bb\x113c9"
    U"\x113cb\x113cb\x113ce\x113d0\x113d2\x113d2\x113d6\x113d6\x113d9\x113ff\x11438\x1143f"
    U"\x11442\x11444\x11446\x11446\x1145c\x1145c\x1145e\x1145e\x11462\x1147f\x114b0\x114b0"
    U"\x114b3\x114b8\x114ba\x114ba\x114bd\x114bd\x114bf\x114c0\x114c2\x114c3\x114c8\x114cf"
    U"\x114da\x1157f\x115af\x115af\x115b2\x115b7\x115bc\x115bd\x115bf\x115c0\x115dc\x115ff"
    U"\x11633\x1163a\x1163d\x1163d\x1163f\x11640\x11645\x1164f\x1165a\x1165f\x1166d\x1167f"
    U"\x116ab\x116ab\x116ad\x116ad\x116b0\x116b7\x116ba\x116bf\x116ca\x116cf\x116e4\x116ff"
    U"\x1171b\x1171d\x1171f\x1171f\x11722\x11725\x11727\x1172f\x11747\x117ff\x1182f\x11837"
    U"\x11839\x1183a\x1183c\x1189f\x118f3\x118fe\x11907\x11908\x1190a\x1190b\x11914\x11914"
    U"\x11917\x11917\x11930\x11930\x11936\x11936\x11939\x1193e\x11943\x11943\x11947\x1194f"
    U"\x1195a\x1199f\x119a8\x119a9\x119d4\x119db\x119e0\x119e0\x119e5\x119ff\x11a01\x11a0a"
    U"\x11a33\x11a38\x11a3b\x11a3e\x11a47\x11a4f\x11a51\x11a56\x11a59\x11a5b\x11a8a\x11a96"
    U"\x11a98\x11a99\x11aa3\x11aaf\x11af9\x11aff\x11b0a\x11b60\x11b62\x11b64\x11b66\x11b66"
    U"\x11b68\x11bbf\x11be2\x11bef\x11bfa\x11bff\x11c09\x11c09\x11c30\x11c3d\x11c3f\x11c3f"
    U"\x11c46\x11c4f\x11c6d\x11c6f\x11c90\x11ca8\x11caa\x11cb0\x11cb2\x11cb3\x11cb5\x11cff"
    U"\x11d07\x11d07\x11d0a\x11d0a\x11d31\x11d45\x11d47\x11d4f\x11d5a\x11d5f\x11d66\x11d66"
    U"\x11d69\x11d69\x11d8f\x11d92\x11d95\x11d95\x11d97\x11d97\x11d99\x11d9f\x11daa\x11daf"
    U"\x11ddc\x11ddf\x11dea\x11edf\x11ef3\x11ef4\x11ef9\x11f01\x11f11\x11f11\x11f36\x11f3d"
    U"\x11f40\x11f42\x11f5a\x11faf\x11fb1\x11fbf\x11ff2\x11ffe\x1239a\x123ff\x1246f\x1246f"
    U"\x12475\x1247f\x12544\x12f8f\x12ff3\x12fff\x13430\x13440\x13447\x1345f\x143fb\x143ff"
    U"\x14647\x160ff\x1611e\x16129\x1612d\x1612f\x1613a\x167ff\x16a39\x16a3f\x16a5f\x16a5f"
    U"\x16a6a\x16a6d\x16abf\x16abf\x16aca\x16acf\x16aee\x16af4\x16af6\x16aff\x16b30\x16b36"
    U"\x16b46\x16b4f\x16b5a\x16b5a\x16b62\x16b62\x16b78\x16b7c\x16b90\x16d3f\x16d7a\x16e3f"
    U"\x16e9b\x16e9f\x16eb9\x16eba\x16ed4\x16eff\x16f4b\x16f4f\x16f88\x16f92\x16fa0\x16fdf"
    U"\x16fe4\x16ff1\x16ff7\x16fff\x18cd6\x18cfe\x18d1f\x18d7f\x18df3\x1afef\x1aff4\x1aff4"
    U"\x1affc\x1affc\x1afff\x1afff\x1b123\x1b131\x1b133\x1b14f\x1b153\x1b154\x1b156\x1b163"
    U"\x1b168\x1b16f\x1b2fc\x1bbff\x1bc6b\x1bc6f\x1bc7d\x1bc7f\x1bc89\x1bc8f\x1bc9a\x1bc9b"
    U"\x1bc9d\x1bc9e\x1bca0\x1cbff\x1ccfd\x1ccff\x1ceb4\x1ceb9\x1ced1\x1cedf\x1cef1\x1cf4f"
    U"\x1cfc4\x1cfff\x1d0f6\x1d0ff\x1d127\x1d128\x1d165\x1d169\x1d16d\x1d182\x1d185\x1d18b"
    U"\x1d1aa\x1d1ad\x1d1eb\x1d1ff\x1d242\x1d244\x1d246\x1d2bf\x1d2d4\x1d2df\x1d2f4\x1d2ff"
    U"\x1d357\x1d35f\x1d379\x1d3ff\x1d455\x1d455\x1d49d\x1d49d\x1d4a0\x1d4a1\x1d4a3\x1d4a4"
    U"\x1d4a7\x1d4a8\x1d4ad\x1d4ad\x1d4ba\x1d4ba\x1d4bc\x1d4bc\x1d4c4\x1d4c4\x1d506\x1d506"
    U"\x1d50b\x1d50c\x1d515\x1d515\x1d51d\x1d51d\x1d53a\x1d53a\x1d53f\x1d53f\x1d545\x1d545"
    U"\x1d547\x1d549\x1d551\x1d551\x1d6a6\x1d6a7\x1d7cc\x1d7cd\x1da00\x1da36\x1da3b\x1da6c"
    U"\x1da75\x1da75\x1da84\x1da84\x1da8c\x1deff\x1df1f\x1df24\x1df2b\x1e02f\x1e06e\x1e0ff"
    U"\x1e12d\x1e136\x1e13e\x1e13f\x1e14a\x1e14d\x1e150\x1e28f\x1e2ae\x1e2bf\x1e2ec\x1e2ef"
    U"\x1e2fa\x1e2fe\x1e300\x1e4cf\x1e4ec\x1e4ef\x1e4fa\x1e5cf\x1e5ee\x1e5ef\x1e5fb\x1e5fe"
    U"\x1e600\x1e6bf\x1e6df\x1e6df\x1e6e3\x1e6e3\x1e6e6\x1e6e6\x1e6ee\x1e6ef\x1e6f5\x1e6fd"
    U"\x1e700\x1e7df\x1e7e7\x1e7e7\x1e7ec\x1e7ec\x1e7ef\x1e7ef\x1e7ff\x1e7ff\x1e8c5\x1e8c6"
    U"\x1e8d0\x1e8ff\x1e944\x1e94a\x1e94c\x1e94f\x1e95a\x1e95d\x1e960\x1ec70\x1ecb5\x1ed00"
    U"\x1ed3e\x1edff\x1ee04\x1ee04\x1ee20\x1ee20\x1ee23\x1ee23\x1ee25\x1ee26\x1ee28\x1ee28"
    U"\x1ee33\x1ee33\x1ee38\x1ee38\x1ee3a\x1ee3a\x1ee3c\x1ee41\x1ee43\x1ee46\x1ee48\x1ee48"
    U"\x1ee4a\x1ee4a\x1ee4c\x1ee4c\x1ee50\x1ee50\x1ee53\x1ee53\x1ee55\x1ee56\x1ee58\x1ee58"
    U"\x1ee5a\x1ee5a\x1ee5c\x1ee5c\x1ee5e\x1ee5e\x1ee60\x1ee60\x1ee63\x1ee63\x1ee65\x1ee66"
    U"\x1ee6b\x1ee6b\x1ee73\x1ee73\x1ee78\x1ee78\x1ee7d\x1ee7d\x1ee7f\x1ee7f\x1ee8a\x1ee8a"
    U"\x1ee9c\x1eea0\x1eea4\x1eea4\x1eeaa\x1eeaa\x1eebc\x1eeef\x1eef2\x1efff\x1f02c\x1f02f"
    U"\x1f094\x1f09f\x1f0af\x1f0b0\x1f0c0\x1f0c0\x1f0d0\x1f0d0\x1f0f6\x1f0ff\x1f1ae\x1f1e5"
    U"\x1f203\x1f20f\x1f23c\x1f23f\x1f249\x1f24f\x1f252\x1f25f\x1f266\x1f2ff\x1f6d9\x1f6db"
    U"\x1f6ed\x1f6ef\x1f6fd\x1f6ff\x1f7da\x1f7df\x1f7ec\x1f7ef\x1f7f1\x1f7ff\x1f80c\x1f80f"
    U"\x1f848\x1f84f\x1f85a\x1f85f\x1f888\x1f88f\x1f8ae\x1f8af\x1f8bc\x1f8bf\x1f8c2\x1f8cf"
    U"\x1f8d9\x1f8ff\x1fa58\x1fa5f\x1fa6e\x1fa6f\x1fa7d\x1fa7f\x1fa8b\x1fa8d\x1fac7\x1fac7"
    U"\x1fac9\x1facc\x1fadd\x1fade\x1faeb\x1faee\x1faf9\x1faff\x1fb93\x1fb93\x1fbfb\x1ffff"
    U"\x2a6e0\x2a6ff\x2b81e\x2b81f\x2ceae\x2ceaf\x2ebe1\x2ebef\x2ee5e\x2f7ff\x2fa1e\x2ffff"
    U"\x3134b\x3134f\x3347a\x10ffff"sv;

bool is_debug_escaped(char32_t c) {
  std::size_t low = 0;
  std::size_t high = DEBUG_ESCAPED.size() / 2;
  while (low < high) {
    const std::size_t mid = (low + high) / 2;
    if (DEBUG_ESCAPED[(2 * mid) + 1] < c) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  return low < DEBUG_ESCAPED.size() / 2 && DEBUG_ESCAPED[2 * low] <= c;
}

void push_unicode_escape(std::string& out, char32_t c) {
  std::array<char, 8> hex{};
  const auto [end, ec] =
      std::to_chars(hex.data(), hex.data() + hex.size(), static_cast<std::uint32_t>(c), 16);
  out += "\\u{";
  out.append(hex.data(), end);
  out += '}';
}

} // namespace

float f64_to_f32(double v) {
  // Halfway between the largest float and 2^128; from there on the nearest is infinity.
  constexpr double F32_OVERFLOW = 0x1.ffffffp127;
  if (std::fabs(v) >= F32_OVERFLOW) {
    return std::copysign(std::numeric_limits<float>::infinity(), static_cast<float>(v));
  }
  return static_cast<float>(v);
}

// The three kinds of number serde_json's parser yields.
struct JsonReader::Number {
  std::variant<double, std::uint64_t, std::int64_t> value;
};

JsonReader::Position JsonReader::position_of_index(std::size_t i) const {
  const std::string_view head = text_.substr(0, i);
  const std::size_t newline = head.rfind('\n');
  const std::size_t start_of_line = newline == std::string_view::npos ? 0 : newline + 1;
  const auto lines =
      std::count(head.begin(), head.begin() + static_cast<std::ptrdiff_t>(start_of_line), '\n');
  return Position{.line = 1 + static_cast<std::size_t>(lines), .column = i - start_of_line};
}

// An error caused by a byte already consumed.
void JsonReader::error(std::string message) const {
  const Position at = position_of_index(index_);
  throw DecodeFailure(
      DecodeError{.message = std::move(message), .line = at.line, .column = at.column});
}

// An error caused by the byte under the cursor, not yet consumed.
void JsonReader::peek_error(std::string message) const {
  const Position at = position_of_index(std::min(text_.size(), index_ + 1));
  throw DecodeFailure(
      DecodeError{.message = std::move(message), .line = at.line, .column = at.column});
}

std::optional<char> JsonReader::peek() const {
  if (index_ < text_.size()) {
    return text_[index_];
  }
  return std::nullopt;
}

char JsonReader::peek_or_null() const { return peek().value_or('\0'); }

char JsonReader::next_char_or_null() {
  if (index_ < text_.size()) {
    return text_[index_++];
  }
  return '\0';
}

std::optional<char> JsonReader::parse_whitespace() {
  while (index_ < text_.size()) {
    const char c = text_[index_];
    if (c != ' ' && c != '\n' && c != '\t' && c != '\r') {
      return c;
    }
    ++index_;
  }
  return std::nullopt;
}

void JsonReader::parse_ident(std::string_view ident) {
  for (const char expected : ident) {
    if (index_ >= text_.size()) {
      error(std::string{EOF_WHILE_PARSING_VALUE});
    }
    if (text_[index_++] != expected) {
      error(std::string{EXPECTED_SOME_IDENT});
    }
  }
}

void JsonReader::parse_object_colon() {
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
  }
  if (*c != ':') {
    peek_error(std::string{EXPECTED_COLON});
  }
  eat_char();
}

void JsonReader::consume_colon() {
  if (colon_pending_) {
    colon_pending_ = false;
    parse_object_colon();
  }
}

void JsonReader::enter(char /*open*/) {
  --remaining_depth_;
  if (remaining_depth_ == 0) {
    peek_error(std::string{RECURSION_LIMIT_EXCEEDED});
  }
  eat_char();
  first_.push_back(true);
}

void JsonReader::leave() {
  ++remaining_depth_;
  first_.pop_back();
}

// ── Numbers ──────────────────────────────────────────────────────────────────────────────────

JsonReader::Number JsonReader::parse_integer(bool positive) {
  if (index_ >= text_.size()) {
    error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  const char next = text_[index_++];
  if (next == '0') {
    // There can be only one leading '0'.
    if (is_digit(peek_or_null())) {
      peek_error(std::string{INVALID_NUMBER});
    }
    return parse_number(positive, 0);
  }
  if (next < '1' || next > '9') {
    error(std::string{INVALID_NUMBER});
  }
  std::uint64_t significand = digit_of(next);
  while (true) {
    const char c = peek_or_null();
    if (!is_digit(c)) {
      return parse_number(positive, significand);
    }
    const std::uint64_t digit = digit_of(c);
    // Keep the number a `u64` until it would overflow, then parse it as an `f64`.
    if (overflows(significand, digit, std::numeric_limits<std::uint64_t>::max())) {
      return Number{parse_long_integer(positive, significand)};
    }
    eat_char();
    significand = (significand * 10) + digit;
  }
}

JsonReader::Number JsonReader::parse_number(bool positive, std::uint64_t significand) {
  const char c = peek_or_null();
  if (c == '.') {
    return Number{parse_decimal(positive, significand, 0)};
  }
  if (c == 'e' || c == 'E') {
    return Number{parse_exponent(positive, significand, 0)};
  }
  if (positive) {
    return Number{significand};
  }
  // `(significand as i64).wrapping_neg()`; a float on underflow, and for `-0`.
  const auto neg = static_cast<std::int64_t>(0 - significand);
  if (neg >= 0) {
    return Number{-static_cast<double>(significand)};
  }
  return Number{neg};
}

double JsonReader::parse_decimal(bool positive, std::uint64_t significand,
                                 std::int32_t exponent_before) {
  eat_char();
  std::int32_t exponent_after = 0;
  while (is_digit(peek_or_null())) {
    const std::uint64_t digit = digit_of(peek_or_null());
    if (overflows(significand, digit, std::numeric_limits<std::uint64_t>::max())) {
      return parse_decimal_overflow(positive, significand,
                                    wrapping_add(exponent_before, exponent_after));
    }
    eat_char();
    significand = (significand * 10) + digit;
    exponent_after = wrapping_add(exponent_after, -1);
  }
  // At least one digit after the decimal point.
  if (exponent_after == 0) {
    if (peek()) {
      peek_error(std::string{INVALID_NUMBER});
    }
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  const std::int32_t exponent = wrapping_add(exponent_before, exponent_after);
  const char c = peek_or_null();
  if (c == 'e' || c == 'E') {
    return parse_exponent(positive, significand, exponent);
  }
  return f64_from_parts(positive, significand, exponent);
}

double JsonReader::parse_exponent(bool positive, std::uint64_t significand,
                                  std::int32_t starting_exp) {
  eat_char();
  bool positive_exp = true;
  if (peek_or_null() == '+') {
    eat_char();
  } else if (peek_or_null() == '-') {
    eat_char();
    positive_exp = false;
  }
  if (index_ >= text_.size()) {
    error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  const char next = text_[index_++];
  // A digit must follow the exponent's sign.
  if (!is_digit(next)) {
    error(std::string{INVALID_NUMBER});
  }
  std::int32_t exp = digit_of(next);
  while (is_digit(peek_or_null())) {
    const std::int32_t digit = digit_of(peek_or_null());
    eat_char();
    if (overflows(exp, digit, std::numeric_limits<std::int32_t>::max())) {
      return parse_exponent_overflow(positive, significand == 0, positive_exp);
    }
    exp = (exp * 10) + digit;
  }
  const std::int32_t final_exp =
      positive_exp ? saturating_add(starting_exp, exp) : saturating_sub(starting_exp, exp);
  return f64_from_parts(positive, significand, final_exp);
}

// serde_json without `float_roundtrip`: the significand as a double, scaled by powers of ten.
double JsonReader::f64_from_parts(bool positive, std::uint64_t significand,
                                  std::int32_t exponent) const {
  auto f = static_cast<double>(significand);
  while (true) {
    // `exponent.wrapping_abs() as usize`: i32::MIN stays negative and indexes past the table.
    const bool in_table = exponent != std::numeric_limits<std::int32_t>::min() &&
                          static_cast<std::size_t>(std::abs(exponent)) < pow10().size();
    if (in_table) {
      const double pow = pow10().at(static_cast<std::size_t>(std::abs(exponent)));
      if (exponent >= 0) {
        f *= pow;
        if (std::isinf(f)) {
          error(std::string{NUMBER_OUT_OF_RANGE});
        }
      } else {
        f /= pow;
      }
      break;
    }
    if (f == 0.0) {
      break;
    }
    if (exponent >= 0) {
      error(std::string{NUMBER_OUT_OF_RANGE});
    }
    f /= 1e308;
    exponent += 308;
  }
  return positive ? f : -f;
}

double JsonReader::parse_long_integer(bool positive, std::uint64_t significand) {
  std::int32_t exponent = 0;
  while (true) {
    const char c = peek_or_null();
    if (is_digit(c)) {
      eat_char();
      exponent = wrapping_add(exponent, 1);
    } else if (c == '.') {
      return parse_decimal(positive, significand, exponent);
    } else if (c == 'e' || c == 'E') {
      return parse_exponent(positive, significand, exponent);
    } else {
      return f64_from_parts(positive, significand, exponent);
    }
  }
}

double JsonReader::parse_decimal_overflow(bool positive, std::uint64_t significand,
                                          std::int32_t exponent) {
  // The next multiply/add would overflow, so every further digit is ignored.
  while (is_digit(peek_or_null())) {
    eat_char();
  }
  const char c = peek_or_null();
  if (c == 'e' || c == 'E') {
    return parse_exponent(positive, significand, exponent);
  }
  return f64_from_parts(positive, significand, exponent);
}

double JsonReader::parse_exponent_overflow(bool positive, bool zero_significand,
                                           bool positive_exp) {
  // An error instead of infinity.
  if (!zero_significand && positive_exp) {
    error(std::string{NUMBER_OUT_OF_RANGE});
  }
  while (is_digit(peek_or_null())) {
    eat_char();
  }
  return positive ? 0.0 : -0.0;
}

// `deserialize_number`: the number under the cursor, or `invalid type` for anything else.
JsonReader::Number JsonReader::read_number(std::string_view expected) {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c == '-') {
    eat_char();
    return parse_integer(false);
  }
  if (is_digit(*c)) {
    return parse_integer(true);
  }
  peek_invalid_type(expected);
}

// The `invalid type` error for the value under the cursor, which is read first: a syntax error
// in it comes before the type error.
void JsonReader::peek_invalid_type(std::string_view expected) {
  std::string unexpected;
  switch (peek_or_null()) {
  case 'n':
    eat_char();
    parse_ident("ull");
    unexpected = "null";
    break;
  case 't':
    eat_char();
    parse_ident("rue");
    unexpected = "boolean `true`";
    break;
  case 'f':
    eat_char();
    parse_ident("alse");
    unexpected = "boolean `false`";
    break;
  case '-':
  case '0':
  case '1':
  case '2':
  case '3':
  case '4':
  case '5':
  case '6':
  case '7':
  case '8':
  case '9': {
    const bool positive = peek_or_null() != '-';
    if (!positive) {
      eat_char();
    }
    const Number n = parse_integer(positive);
    unexpected = std::visit(
        [](auto v) {
          if constexpr (std::is_same_v<decltype(v), double>) {
            return unexpected_float(v);
          } else {
            return unexpected_integer(v);
          }
        },
        n.value);
    break;
  }
  case '"':
    eat_char();
    unexpected = "string " + debug_str(parse_str());
    break;
  case '[':
    unexpected = "sequence";
    break;
  case '{':
    unexpected = "map";
    break;
  default:
    peek_error(std::string{EXPECTED_SOME_VALUE});
  }
  error(invalid_type(unexpected, expected));
}

// ── Strings ──────────────────────────────────────────────────────────────────────────────────

// Moves to the next `"`, `\` or control character, or to the end of the text.
void JsonReader::skip_to_escape() {
  while (index_ < text_.size()) {
    const char c = text_[index_];
    if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20) {
      return;
    }
    ++index_;
  }
}

// The string after an opening `"`, escapes decoded, through its closing `"`. Read from bytes, the
// decoded string must be UTF-8 (checked after the closing quote, as serde_json's `as_str`).
std::string JsonReader::parse_str() {
  std::string out;
  std::size_t start = index_;
  while (true) {
    skip_to_escape();
    if (index_ == text_.size()) {
      error(std::string{EOF_WHILE_PARSING_STRING});
    }
    const char c = text_[index_];
    if (c == '"') {
      out.append(text_.substr(start, index_ - start));
      ++index_;
      if (source_ == Source::Slice && !core::is_valid_utf8(out)) {
        error(std::string{INVALID_UNICODE_CODE_POINT});
      }
      return out;
    }
    if (c == '\\') {
      out.append(text_.substr(start, index_ - start));
      ++index_;
      parse_escape(out);
      start = index_;
    } else {
      ++index_;
      error(std::string{CONTROL_CHARACTER_WHILE_PARSING_STRING});
    }
  }
}

void JsonReader::parse_escape(std::string& out) {
  if (index_ >= text_.size()) {
    error(std::string{EOF_WHILE_PARSING_STRING});
  }
  switch (text_[index_++]) {
  case '"':
    out.push_back('"');
    break;
  case '\\':
    out.push_back('\\');
    break;
  case '/':
    out.push_back('/');
    break;
  case 'b':
    out.push_back('\b');
    break;
  case 'f':
    out.push_back('\f');
    break;
  case 'n':
    out.push_back('\n');
    break;
  case 'r':
    out.push_back('\r');
    break;
  case 't':
    out.push_back('\t');
    break;
  case 'u':
    parse_unicode_escape(out);
    break;
  default:
    error(std::string{INVALID_ESCAPE});
  }
}

// A `\u` escape (the `\u` already read) into a string: surrogates must come as a pair.
void JsonReader::parse_unicode_escape(std::string& out) {
  const std::uint16_t n = decode_hex_escape();
  if (n >= 0xDC00 && n <= 0xDFFF) {
    // A trailing surrogate, which serde_json reports under this name.
    error(std::string{LONE_LEADING_SURROGATE_IN_HEX_ESCAPE});
  }
  if (n < 0xD800 || n > 0xDBFF) {
    core::push_char(out, static_cast<char32_t>(n));
    return;
  }
  // A leading surrogate: a trailing one must follow.
  for (const char expected : {'\\', 'u'}) {
    if (index_ >= text_.size()) {
      error(std::string{EOF_WHILE_PARSING_STRING});
    }
    const char c = text_[index_++];
    if (c != expected) {
      error(std::string{UNEXPECTED_END_OF_HEX_ESCAPE});
    }
  }
  const std::uint16_t n2 = decode_hex_escape();
  if (n2 < 0xDC00 || n2 > 0xDFFF) {
    error(std::string{LONE_LEADING_SURROGATE_IN_HEX_ESCAPE});
  }
  const std::uint32_t code =
      ((static_cast<std::uint32_t>(n - 0xD800) << 10U) | static_cast<std::uint32_t>(n2 - 0xDC00)) +
      0x1'0000U;
  core::push_char(out, static_cast<char32_t>(code));
}

std::uint16_t JsonReader::decode_hex_escape() {
  if (text_.size() - index_ < 4) {
    index_ = text_.size();
    error(std::string{EOF_WHILE_PARSING_STRING});
  }
  std::uint32_t value = 0;
  bool valid = true;
  for (std::size_t i = 0; i < 4; ++i) {
    const int digit = hex_value(text_[index_ + i]);
    valid = valid && digit >= 0;
    value = (value << 4U) | (static_cast<std::uint32_t>(digit) & 0xFU);
  }
  index_ += 4;
  if (!valid) {
    error(std::string{INVALID_ESCAPE});
  }
  return static_cast<std::uint16_t>(value);
}

// A string skipped unread: escapes are checked for form only, and a control character is
// reported at itself rather than after it.
void JsonReader::ignore_str() {
  while (true) {
    skip_to_escape();
    if (index_ == text_.size()) {
      error(std::string{EOF_WHILE_PARSING_STRING});
    }
    const char c = text_[index_];
    if (c == '"') {
      ++index_;
      return;
    }
    if (c != '\\') {
      error(std::string{CONTROL_CHARACTER_WHILE_PARSING_STRING});
    }
    ++index_;
    ignore_escape();
  }
}

void JsonReader::ignore_escape() {
  if (index_ >= text_.size()) {
    error(std::string{EOF_WHILE_PARSING_STRING});
  }
  switch (text_[index_++]) {
  case '"':
  case '\\':
  case '/':
  case 'b':
  case 'f':
  case 'n':
  case 'r':
  case 't':
    break;
  case 'u':
    decode_hex_escape();
    break;
  default:
    error(std::string{INVALID_ESCAPE});
  }
}

void JsonReader::ignore_integer() {
  const char c = next_char_or_null();
  if (c == '0') {
    // There can be only one leading '0'.
    if (is_digit(peek_or_null())) {
      peek_error(std::string{INVALID_NUMBER});
    }
  } else if (c >= '1' && c <= '9') {
    while (is_digit(peek_or_null())) {
      eat_char();
    }
  } else {
    error(std::string{INVALID_NUMBER});
  }
  const char after = peek_or_null();
  if (after == '.') {
    ignore_decimal();
  } else if (after == 'e' || after == 'E') {
    ignore_exponent();
  }
}

void JsonReader::ignore_decimal() {
  eat_char();
  bool at_least_one_digit = false;
  while (is_digit(peek_or_null())) {
    eat_char();
    at_least_one_digit = true;
  }
  if (!at_least_one_digit) {
    peek_error(std::string{INVALID_NUMBER});
  }
  const char c = peek_or_null();
  if (c == 'e' || c == 'E') {
    ignore_exponent();
  }
}

void JsonReader::ignore_exponent() {
  eat_char();
  const char sign = peek_or_null();
  if (sign == '+' || sign == '-') {
    eat_char();
  }
  // A digit must follow the exponent's sign.
  if (!is_digit(next_char_or_null())) {
    error(std::string{INVALID_NUMBER});
  }
  while (is_digit(peek_or_null())) {
    eat_char();
  }
}

// ── Typed reads ──────────────────────────────────────────────────────────────────────────────

std::string JsonReader::read_string() {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '"') {
    peek_invalid_type("a string");
  }
  eat_char();
  return parse_str();
}

std::uint64_t JsonReader::read_u64() {
  const Number n = read_number("u64");
  if (const auto* u = std::get_if<std::uint64_t>(&n.value)) {
    return *u;
  }
  if (const auto* i = std::get_if<std::int64_t>(&n.value)) {
    error(invalid_value(unexpected_integer(*i), "u64"));
  }
  error(invalid_type(unexpected_float(std::get<double>(n.value)), "u64"));
}

std::uint32_t JsonReader::read_u32() {
  const Number n = read_number("u32");
  if (const auto* u = std::get_if<std::uint64_t>(&n.value)) {
    if (*u > std::numeric_limits<std::uint32_t>::max()) {
      error(invalid_value(unexpected_integer(*u), "u32"));
    }
    return static_cast<std::uint32_t>(*u);
  }
  if (const auto* i = std::get_if<std::int64_t>(&n.value)) {
    error(invalid_value(unexpected_integer(*i), "u32"));
  }
  error(invalid_type(unexpected_float(std::get<double>(n.value)), "u32"));
}

std::size_t JsonReader::read_usize() {
  static_assert(sizeof(std::size_t) == sizeof(std::uint64_t), "usize is 64 bits");
  const Number n = read_number("usize");
  if (const auto* u = std::get_if<std::uint64_t>(&n.value)) {
    return *u;
  }
  if (const auto* i = std::get_if<std::int64_t>(&n.value)) {
    error(invalid_value(unexpected_integer(*i), "usize"));
  }
  error(invalid_type(unexpected_float(std::get<double>(n.value)), "usize"));
}

double JsonReader::read_f64() {
  const Number n = read_number("f64");
  return std::visit([](auto v) { return static_cast<double>(v); }, n.value);
}

float JsonReader::read_f32() {
  const Number n = read_number("f32");
  if (const auto* f = std::get_if<double>(&n.value)) {
    return f64_to_f32(*f);
  }
  if (const auto* u = std::get_if<std::uint64_t>(&n.value)) {
    return static_cast<float>(*u);
  }
  return static_cast<float>(std::get<std::int64_t>(n.value));
}

bool JsonReader::read_bool() {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c == 't') {
    eat_char();
    parse_ident("rue");
    return true;
  }
  if (*c == 'f') {
    eat_char();
    parse_ident("alse");
    return false;
  }
  peek_invalid_type("a boolean");
}

bool JsonReader::read_null() {
  consume_colon();
  if (parse_whitespace() != 'n') {
    return false;
  }
  eat_char();
  parse_ident("ull");
  return true;
}

std::optional<char> JsonReader::peek_value() {
  consume_colon();
  return parse_whitespace();
}

core::Value JsonReader::read_value() {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  switch (*c) {
  case 'n':
    eat_char();
    parse_ident("ull");
    return nullptr;
  case 't':
    eat_char();
    parse_ident("rue");
    return true;
  case 'f':
    eat_char();
    parse_ident("alse");
    return false;
  case '"':
    eat_char();
    return parse_str();
  case '[': {
    enter('[');
    core::Value array = core::Value::array();
    while (next_element()) {
      array.push_back(read_value());
    }
    return array;
  }
  case '{': {
    enter('{');
    core::Value object = core::Value::object();
    while (auto key = next_key()) {
      core::Value value = read_value();
      // A repeated key keeps the last value, as `Map::insert` does.
      object[*key] = std::move(value);
    }
    return object;
  }
  default:
    break;
  }
  if (*c != '-' && !is_digit(*c)) {
    peek_error(std::string{EXPECTED_SOME_VALUE});
  }
  const bool positive = *c != '-';
  if (!positive) {
    eat_char();
  }
  const Number n = parse_integer(positive);
  return std::visit([](auto v) { return core::Value(v); }, n.value);
}

// `ignore_value`: one value checked for syntax and dropped, iteratively, with a stack of the open
// containers instead of the recursion limit.
void JsonReader::skip_value() {
  consume_colon();
  std::string frames;
  std::optional<char> enclosing;
  while (true) {
    const auto c = parse_whitespace();
    if (!c) {
      peek_error(std::string{EOF_WHILE_PARSING_VALUE});
    }
    std::optional<char> opened;
    switch (*c) {
    case 'n':
      eat_char();
      parse_ident("ull");
      break;
    case 't':
      eat_char();
      parse_ident("rue");
      break;
    case 'f':
      eat_char();
      parse_ident("alse");
      break;
    case '-':
      eat_char();
      ignore_integer();
      break;
    case '"':
      eat_char();
      ignore_str();
      break;
    case '[':
    case '{':
      if (enclosing) {
        frames.push_back(*enclosing);
        enclosing.reset();
      }
      eat_char();
      opened = c;
      break;
    default:
      if (!is_digit(*c)) {
        peek_error(std::string{EXPECTED_SOME_VALUE});
      }
      ignore_integer();
    }

    bool accept_comma = false;
    char frame = '\0';
    if (opened) {
      frame = *opened;
    } else if (enclosing) {
      accept_comma = true;
      frame = *enclosing;
      enclosing.reset();
    } else if (!frames.empty()) {
      accept_comma = true;
      frame = frames.back();
      frames.pop_back();
    } else {
      return;
    }

    while (true) {
      const auto next = parse_whitespace();
      if (!next) {
        peek_error(std::string{frame == '[' ? EOF_WHILE_PARSING_LIST : EOF_WHILE_PARSING_OBJECT});
      }
      if (*next == ',' && accept_comma) {
        eat_char();
        break;
      }
      const bool closes = (*next == ']' && frame == '[') || (*next == '}' && frame == '{');
      if (!closes) {
        if (accept_comma) {
          peek_error(std::string{frame == '[' ? EXPECTED_LIST_COMMA_OR_END
                                              : EXPECTED_OBJECT_COMMA_OR_END});
        }
        break;
      }
      eat_char();
      if (frames.empty()) {
        return;
      }
      frame = frames.back();
      frames.pop_back();
      accept_comma = true;
    }

    if (frame == '{') {
      const auto quote = parse_whitespace();
      if (!quote) {
        peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
      }
      if (*quote != '"') {
        peek_error(std::string{KEY_MUST_BE_A_STRING});
      }
      eat_char();
      ignore_str();
      const auto colon = parse_whitespace();
      if (!colon) {
        peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
      }
      if (*colon != ':') {
        peek_error(std::string{EXPECTED_COLON});
      }
      eat_char();
    }
    enclosing = frame;
  }
}

// ── Containers ───────────────────────────────────────────────────────────────────────────────

void JsonReader::begin_object(std::string_view expected) {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '{') {
    peek_invalid_type(expected);
  }
  enter('{');
}

void JsonReader::begin_array(std::string_view expected) {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '[') {
    peek_invalid_type(expected);
  }
  enter('[');
}

bool JsonReader::begin_struct(std::string_view expected) {
  consume_colon();
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*c != '{' && *c != '[') {
    peek_invalid_type(expected);
  }
  enter(*c);
  return *c == '{';
}

std::optional<std::string> JsonReader::next_key() {
  if (colon_pending_) {
    throw std::logic_error("JsonReader::next_key before the value of the previous key was read");
  }
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_OBJECT});
  }
  if (*c == '}') {
    eat_char();
    leave();
    return std::nullopt;
  }
  if (first_.back()) {
    first_.back() = false;
    if (*c != '"') {
      peek_error(std::string{KEY_MUST_BE_A_STRING});
    }
  } else if (*c == ',') {
    eat_char();
    const auto after = parse_whitespace();
    if (!after) {
      peek_error(std::string{EOF_WHILE_PARSING_VALUE});
    }
    if (*after == '}') {
      peek_error(std::string{TRAILING_COMMA});
    }
    if (*after != '"') {
      peek_error(std::string{KEY_MUST_BE_A_STRING});
    }
  } else {
    peek_error(std::string{EXPECTED_OBJECT_COMMA_OR_END});
  }
  eat_char();
  std::string key = parse_str();
  colon_pending_ = true;
  return key;
}

bool JsonReader::next_element() {
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_LIST});
  }
  if (*c == ']') {
    eat_char();
    leave();
    return false;
  }
  if (first_.back()) {
    first_.back() = false;
    return true;
  }
  if (*c != ',') {
    peek_error(std::string{EXPECTED_LIST_COMMA_OR_END});
  }
  eat_char();
  const auto after = parse_whitespace();
  if (!after) {
    peek_error(std::string{EOF_WHILE_PARSING_VALUE});
  }
  if (*after == ']') {
    peek_error(std::string{TRAILING_COMMA});
  }
  return true;
}

void JsonReader::end_array() {
  const auto c = parse_whitespace();
  if (!c) {
    peek_error(std::string{EOF_WHILE_PARSING_LIST});
  }
  if (*c == ']') {
    eat_char();
    leave();
    return;
  }
  if (*c == ',') {
    eat_char();
    if (parse_whitespace() == ']') {
      peek_error(std::string{TRAILING_COMMA});
    }
  }
  peek_error(std::string{TRAILING_CHARACTERS});
}

void JsonReader::end() {
  if (parse_whitespace()) {
    peek_error(std::string{TRAILING_CHARACTERS});
  }
}

// ── Data errors ──────────────────────────────────────────────────────────────────────────────

void JsonReader::missing_field(std::string_view field) const {
  error("missing field `" + std::string{field} + "`");
}

// serde finishes the object's visit first: the white space after the key is consumed, and a `}`
// there is too, before the position is taken.
void JsonReader::duplicate_field(std::string_view field) {
  if (parse_whitespace() == '}') {
    eat_char();
  }
  error("duplicate field `" + std::string{field} + "`");
}

void JsonReader::invalid_length(std::size_t length, std::string_view expected) const {
  error("invalid length " + std::to_string(length) + expected_suffix(expected));
}

void JsonReader::fail(std::string message) const { error(std::move(message)); }

// ── Free functions ───────────────────────────────────────────────────────────────────────────

std::expected<core::Value, DecodeError> parse_value(std::string_view text) {
  return from_str<core::Value>(text, read_any);
}

std::expected<core::Value, DecodeError> parse_value_slice(std::string_view bytes) {
  return from_slice<core::Value>(bytes, read_any);
}

namespace {

// zmij's layout of a finite non-zero number given its shortest digits and the decimal exponent of
// the first one: fixed notation with at least one decimal while the exponent is in `fixed`, else
// scientific (`1e+16`, `1.25e-7`).
std::string zmij_layout(bool negative, std::string_view digits, int exponent, int fixed_min,
                        int fixed_max) {
  std::string out = negative ? "-" : "";
  const auto length = static_cast<int>(digits.size());
  if (exponent >= fixed_min && exponent <= fixed_max) {
    if (exponent >= length - 1) {
      out += digits;
      out.append(static_cast<std::size_t>(exponent - (length - 1)), '0');
      out += ".0";
    } else if (exponent >= 0) {
      const auto point = static_cast<std::size_t>(exponent) + 1;
      out += digits.substr(0, point);
      out += '.';
      out += digits.substr(point);
    } else {
      out += "0.";
      out.append(static_cast<std::size_t>(-exponent - 1), '0');
      out += digits;
    }
    return out;
  }
  out += digits[0];
  if (length > 1) {
    out += '.';
    out += digits.substr(1);
  }
  out += exponent >= 0 ? "e+" : "e-";
  out += std::to_string(std::abs(exponent));
  return out;
}

// The shortest round-trip digits of `x` (finite, positive) and the decimal exponent of the first.
template <class Float> std::pair<std::string, int> shortest_digits(Float x) {
  std::array<char, 40> buffer{};
  const auto [end, ec] =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), x, std::chars_format::scientific);
  const std::string_view sci(buffer.data(), static_cast<std::size_t>(end - buffer.data()));
  const std::size_t e_at = sci.find('e');
  std::string digits{sci.substr(0, 1)};
  if (e_at > 1) {
    digits += sci.substr(2, e_at - 2);
  }
  std::string_view exponent_text = sci.substr(e_at + 1);
  if (exponent_text.starts_with('+')) {
    exponent_text.remove_prefix(1);
  }
  int exponent = 0;
  std::from_chars(exponent_text.data(), exponent_text.data() + exponent_text.size(), exponent);
  return {std::move(digits), exponent};
}

} // namespace

std::string float_text(double x) {
  if (std::isnan(x)) {
    return "NaN";
  }
  if (std::isinf(x)) {
    return x > 0 ? "inf" : "-inf";
  }
  if (x == 0) {
    return std::signbit(x) ? "-0.0" : "0.0";
  }
  const auto [digits, exponent] = shortest_digits(std::fabs(x));
  return zmij_layout(std::signbit(x), digits, exponent, -5, 15);
}

std::string f32_text(float x) {
  if (!std::isfinite(x)) {
    return "null";
  }
  if (x == 0) {
    return std::signbit(x) ? "-0.0" : "0.0";
  }
  const auto [digits, exponent] = shortest_digits(std::fabs(x));
  return zmij_layout(std::signbit(x), digits, exponent, -6, 12);
}

std::string debug_str(std::string_view s) {
  std::string out = "\"";
  for (std::size_t pos = 0; pos < s.size();) {
    const char32_t c = core::next_char(s, pos);
    switch (c) {
    case U'"':
      out += "\\\"";
      continue;
    case U'\\':
      out += "\\\\";
      continue;
    case U'\n':
      out += "\\n";
      continue;
    case U'\t':
      out += "\\t";
      continue;
    case U'\r':
      out += "\\r";
      continue;
    case U'\0':
      out += "\\0";
      continue;
    default:
      break;
    }
    if (c >= 0x20 && c <= 0x7E) {
      out.push_back(static_cast<char>(c));
    } else if (c < 0x80 || is_debug_escaped(c)) {
      push_unicode_escape(out, c);
    } else {
      core::push_char(out, c);
    }
  }
  out += '"';
  return out;
}

std::string invalid_type_float(double x, std::string_view expected) {
  return invalid_type(unexpected_float(x), expected);
}

std::string invalid_type_str(std::string_view s, std::string_view expected) {
  return invalid_type("string " + debug_str(s), expected);
}

} // namespace eros::llm::detail
