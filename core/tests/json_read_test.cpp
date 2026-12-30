// SPDX-License-Identifier: MIT
// Typed reads through `JsonReader` the way a wire struct uses it. `Probe` and `Inner` mirror these
// Rust types, and every expected error text is what serde_json 1.0.151 with serde 1.0.229's derive
// reports for the same input:
//
//   #[derive(Deserialize)]
//   struct Inner { name: String, #[serde(default)] tag: Option<String> }
//
//   #[derive(Deserialize)]
//   struct Probe {
//       count: u64,
//       #[serde(default)] small: u32,
//       #[serde(default)] size: usize,
//       #[serde(default)] ratio: f64,
//       #[serde(default)] scale: f32,
//       #[serde(default)] flag: bool,
//       #[serde(default)] note: Option<String>,
//       #[serde(default)] inner: Option<Inner>,
//       #[serde(default)] items: Vec<f32>,
//       #[serde(default)] extra: Option<serde_json::Value>,
//   }

#include "eros/core/json_read.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_write.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace eros::core::json {

namespace {

struct Inner {
  std::string name;
  std::optional<std::string> tag;
};

struct Probe {
  std::uint64_t count = 0;
  std::uint32_t small = 0;
  std::size_t size = 0;
  double ratio = 0;
  float scale = 0;
  bool flag = false;
  std::optional<std::string> note;
  std::optional<Inner> inner;
  std::vector<float> items;
  std::optional<core::Value> extra;
};

std::optional<std::string> read_option_string(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return r.read_string();
}

Inner read_inner(JsonReader& r) {
  std::optional<std::string> name;
  std::optional<std::optional<std::string>> tag;
  if (!r.begin_struct("struct Inner")) {
    if (!r.next_element()) {
      r.invalid_length(0, "struct Inner with 2 elements");
    }
    Inner inner{.name = r.read_string(), .tag = std::nullopt};
    if (r.next_element()) {
      inner.tag = read_option_string(r);
      r.end_array();
    }
    return inner;
  }
  while (auto key = r.next_key()) {
    if (*key == "name") {
      if (name) {
        r.duplicate_field("name");
      }
      name = r.read_string();
    } else if (*key == "tag") {
      if (tag) {
        r.duplicate_field("tag");
      }
      tag = read_option_string(r);
    } else {
      r.skip_value();
    }
  }
  if (!name) {
    r.missing_field("name");
  }
  return Inner{.name = *name, .tag = tag.value_or(std::nullopt)};
}

std::vector<float> read_items(JsonReader& r) {
  std::vector<float> items;
  r.begin_array("a sequence");
  while (r.next_element()) {
    items.push_back(r.read_f32());
  }
  return items;
}

std::optional<core::Value> read_extra(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return r.read_value();
}

std::optional<Inner> read_option_inner(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return read_inner(r);
}

// The fields after `count`, in declaration order, read from a sequence: each one present is read,
// and the first one missing ends the sequence (all of them have defaults).
void read_probe_tail(JsonReader& r, Probe& probe) {
  if (!r.next_element()) {
    return;
  }
  probe.small = r.read_u32();
  if (!r.next_element()) {
    return;
  }
  probe.size = r.read_usize();
  if (!r.next_element()) {
    return;
  }
  probe.ratio = r.read_f64();
  if (!r.next_element()) {
    return;
  }
  probe.scale = r.read_f32();
  if (!r.next_element()) {
    return;
  }
  probe.flag = r.read_bool();
  if (!r.next_element()) {
    return;
  }
  probe.note = read_option_string(r);
  if (!r.next_element()) {
    return;
  }
  probe.inner = read_option_inner(r);
  if (!r.next_element()) {
    return;
  }
  probe.items = read_items(r);
  if (!r.next_element()) {
    return;
  }
  probe.extra = read_extra(r);
  r.end_array();
}

Probe read_probe(JsonReader& r) {
  Probe probe;
  if (!r.begin_struct("struct Probe")) {
    if (!r.next_element()) {
      r.invalid_length(0, "struct Probe with 10 elements");
    }
    probe.count = r.read_u64();
    read_probe_tail(r, probe);
    return probe;
  }
  std::optional<std::uint64_t> count;
  std::vector<std::string> seen;
  const auto once = [&](const std::string& field) {
    for (const auto& name : seen) {
      if (name == field) {
        r.duplicate_field(field);
      }
    }
    seen.push_back(field);
  };
  while (auto key = r.next_key()) {
    const std::string& field = *key;
    if (field == "count") {
      once(field);
      count = r.read_u64();
    } else if (field == "small") {
      once(field);
      probe.small = r.read_u32();
    } else if (field == "size") {
      once(field);
      probe.size = r.read_usize();
    } else if (field == "ratio") {
      once(field);
      probe.ratio = r.read_f64();
    } else if (field == "scale") {
      once(field);
      probe.scale = r.read_f32();
    } else if (field == "flag") {
      once(field);
      probe.flag = r.read_bool();
    } else if (field == "note") {
      once(field);
      probe.note = read_option_string(r);
    } else if (field == "inner") {
      once(field);
      probe.inner = read_option_inner(r);
    } else if (field == "items") {
      once(field);
      probe.items = read_items(r);
    } else if (field == "extra") {
      once(field);
      probe.extra = read_extra(r);
    } else {
      r.skip_value();
    }
  }
  if (!count) {
    r.missing_field("count");
  }
  probe.count = *count;
  return probe;
}

// The error text of decoding `text` as a `Probe`; empty when it decodes.
std::string probe_error(std::string_view text) {
  const auto probe = from_str<Probe>(text, read_probe);
  return probe ? std::string{} : to_string(probe.error());
}

// The error text of decoding the bytes `text` as a `Probe` through `from_slice`.
std::string probe_slice_error(std::string_view text) {
  const auto probe = from_slice<Probe>(text, read_probe);
  return probe ? std::string{} : to_string(probe.error());
}

Probe probe_ok(std::string_view text) {
  auto probe = from_str<Probe>(text, read_probe);
  if (!probe) {
    throw std::logic_error("decode failed: " + to_string(probe.error()));
  }
  return *probe;
}

} // namespace

TEST_CASE("json_read::a missing required field is reported after the closing brace") {
  REQUIRE(probe_error("{}") == "missing field `count` at line 1 column 2");
  REQUIRE(probe_error(R"({"count":1,"inner":{"tag":null} })") ==
          "missing field `name` at line 1 column 31");
  REQUIRE(probe_error(R"({"count":1,"inner":{"tag":null}  ,"x":1 })") ==
          "missing field `name` at line 1 column 31");
}

TEST_CASE("json_read::an invalid type is reported before a later syntax error") {
  REQUIRE(probe_error(R"({"count":"x","b":})") ==
          R"(invalid type: string "x", expected u64 at line 1 column 12)");
  REQUIRE(probe_error(R"({"count":1,"inner":{"name":5}})") ==
          "invalid type: integer `5`, expected a string at line 1 column 28");
}

TEST_CASE("json_read::u64 refuses floats and negative integers") {
  REQUIRE(probe_error(R"({"count":1.0})") ==
          "invalid type: floating point `1.0`, expected u64 at line 1 column 12");
  REQUIRE(probe_error(R"({"count":-1})") ==
          "invalid value: integer `-1`, expected u64 at line 1 column 11");
  REQUIRE(probe_error(R"({"count":1e5})") ==
          "invalid type: floating point `100000.0`, expected u64 at line 1 column 12");
  REQUIRE(probe_error(R"({"count":-0})") ==
          "invalid type: floating point `-0.0`, expected u64 at line 1 column 11");
  REQUIRE(probe_error(R"({"count":18446744073709551616})") ==
          "invalid type: floating point `1.8446744073709552e+19`, expected u64 at line 1 column "
          "29");
  REQUIRE(probe_ok(R"({"count":18446744073709551615})").count ==
          std::numeric_limits<std::uint64_t>::max());
}

TEST_CASE("json_read::u32 and usize refuse what does not fit") {
  REQUIRE(probe_error(R"({"count":1,"small":5000000000})") ==
          "invalid value: integer `5000000000`, expected u32 at line 1 column 29");
  REQUIRE(probe_error(R"({"count":1,"small":-0.0})") ==
          "invalid type: floating point `-0.0`, expected u32 at line 1 column 23");
  REQUIRE(probe_error(R"({"count":1,"size":-5})") ==
          "invalid value: integer `-5`, expected usize at line 1 column 20");
  REQUIRE(probe_ok(R"({"count":1,"small":4294967295,"size":7})").small == 4294967295U);
}

TEST_CASE("json_read::i64 takes either sign and refuses floats and what does not fit") {
  const auto read = [](std::string_view text) -> std::string {
    const auto value = from_str<std::int64_t>(text, [](JsonReader& r) { return r.read_i64(); });
    return value ? std::to_string(*value) : to_string(value.error());
  };
  CHECK(read("9223372036854775807") == "9223372036854775807");
  CHECK(read("-9223372036854775808") == "-9223372036854775808");
  CHECK(read("9223372036854775808") ==
        "invalid value: integer `9223372036854775808`, expected i64 at line 1 column 19");
  CHECK(read("1.5") == "invalid type: floating point `1.5`, expected i64 at line 1 column 3");
  CHECK(read("true") == "invalid type: boolean `true`, expected i64 at line 1 column 4");
}

TEST_CASE("json_read::f32 and f64 accept integers") {
  const Probe probe =
      probe_ok(R"({"count":1,"scale":3,"ratio":-2,"items":[1e40,-2,18446744073709551615]})");
  REQUIRE(probe.scale == 3.0F);
  REQUIRE(probe.ratio == -2.0);
  REQUIRE(probe.items.size() == 3);
  REQUIRE(std::isinf(probe.items[0]));
  REQUIRE(probe.items[1] == -2.0F);
  REQUIRE(probe.items[2] == 18446744073709551615.0F);
  REQUIRE(probe_error(R"({"count":1,"ratio":"x"})") ==
          R"(invalid type: string "x", expected f64 at line 1 column 22)");
  REQUIRE(probe_error(R"({"count":1,"items":[1,2,"x"]})") ==
          R"(invalid type: string "x", expected f32 at line 1 column 27)");
  REQUIRE(probe_error(R"({"count":1,"ratio":1e400})") == "number out of range at line 1 column 24");
}

TEST_CASE("json_read::unknown fields are skipped and still checked") {
  REQUIRE(probe_ok(R"({"count":1, "zzz":[1,{"a":"\uDC00"}], "small":1})").small == 1);
  REQUIRE(probe_ok(R"({"count":1,"zzz":[[[[[[[[[[[[]]]]]]]]]]]]})").count == 1);
  REQUIRE(probe_ok(R"({"count":1,"zzz":1e400,"note":null})").note == std::nullopt);
  REQUIRE(probe_error(R"({"count":1,"zzz":"\q"})") == "invalid escape at line 1 column 20");
  REQUIRE(probe_error("{\"count\":1,\"zzz\":\"a\x01\"}") ==
          "control character (\\u0000-\\u001F) found while parsing a string at line 1 column 19");
  REQUIRE(probe_error(R"({"count":1,"zzz":-})") == "invalid number at line 1 column 19");
  REQUIRE(probe_error(R"({"count":1,"zzz":01})") == "invalid number at line 1 column 19");
  REQUIRE(probe_error(R"({"count":1,"zzz":1.})") == "invalid number at line 1 column 20");
  REQUIRE(probe_error(R"({"count":1,"zzz":[1,]})") == "expected value at line 1 column 21");
  REQUIRE(probe_error(R"({"count":1,"zzz":{"a" 1}})") == "expected `:` at line 1 column 23");
}

TEST_CASE("json_read::a duplicate field is reported after the white space that follows it") {
  REQUIRE(probe_error(R"({"count":1,"count":2})") == "duplicate field `count` at line 1 column 18");
  REQUIRE(probe_error(R"({"count":1,"count" :2})") ==
          "duplicate field `count` at line 1 column 19");
  REQUIRE(probe_error(R"({"count":1,"inner":{"name":"a","name":"b"}})") ==
          "duplicate field `name` at line 1 column 37");
  REQUIRE(probe_error(R"({"count":1,"inner":{"name":"a"},"inner":2})") ==
          "duplicate field `inner` at line 1 column 39");
}

TEST_CASE("json_read::invalid types name what was found") {
  REQUIRE(probe_error(R"({"count":1,"flag":"yes"})") ==
          R"(invalid type: string "yes", expected a boolean at line 1 column 23)");
  REQUIRE(probe_error(R"({"count":1,"flag":null})") ==
          "invalid type: null, expected a boolean at line 1 column 22");
  REQUIRE(probe_error(R"({"count":1,"note":12})") ==
          "invalid type: integer `12`, expected a string at line 1 column 20");
  REQUIRE(probe_error(R"({"count":1,"items":{}})") ==
          "invalid type: map, expected a sequence at line 1 column 19");
  REQUIRE(probe_error(R"({"count":1,"items":5})") ==
          "invalid type: integer `5`, expected a sequence at line 1 column 20");
  REQUIRE(probe_error(R"({"count":true})") ==
          "invalid type: boolean `true`, expected u64 at line 1 column 13");
  REQUIRE(probe_error(R"({"count":[1]})") ==
          "invalid type: sequence, expected u64 at line 1 column 9");
  REQUIRE(probe_error(R"({"count":{"a":1}})") ==
          "invalid type: map, expected u64 at line 1 column 9");
  REQUIRE(probe_error(R"({"count":null})") ==
          "invalid type: null, expected u64 at line 1 column 13");
  REQUIRE(probe_error(R"({"count":1,"inner":"x"})") ==
          R"(invalid type: string "x", expected struct Inner at line 1 column 22)");
  REQUIRE(probe_error("3") ==
          "invalid type: integer `3`, expected struct Probe at line 1 column 1");
}

TEST_CASE("json_read::syntax errors inside typed reads") {
  REQUIRE(probe_error(R"({"count":1,"flag":nul})") == "expected ident at line 1 column 22");
  REQUIRE(probe_error(R"({"count":1,"note":nil})") == "expected ident at line 1 column 20");
  REQUIRE(probe_error(R"({"count" 1})") == "expected `:` at line 1 column 10");
  REQUIRE(probe_error(R"({"count":1,"inner":{"name":"a","x":1,}})") ==
          "trailing comma at line 1 column 38");
  REQUIRE(probe_error(R"({"count":1} x)") == "trailing characters at line 1 column 13");
}

TEST_CASE("json_read::a struct reads from a sequence of its fields") {
  REQUIRE(probe_ok("[1]").count == 1);
  REQUIRE(probe_ok("[1,0,0,0.0,0.0,false,null,null,[],null]").count == 1);
  REQUIRE(probe_error("[]") ==
          "invalid length 0, expected struct Probe with 10 elements at line 1 column 2");
  REQUIRE(probe_error(R"({"count":1,"inner":[]})") ==
          "invalid length 0, expected struct Inner with 2 elements at line 1 column 21");
  REQUIRE(probe_error("[1,0,0,0.0,0.0,false,null,null,[],null,5]") ==
          "trailing characters at line 1 column 40");
  REQUIRE(probe_error("[1,0,0,0.0,0.0,false,null,null,[],null,]") ==
          "trailing comma at line 1 column 40");
}

TEST_CASE("json_read::options and values") {
  const Probe probe = probe_ok(R"({"count":1,"note":null,"inner":null,"extra":null})");
  REQUIRE(probe.note == std::nullopt);
  REQUIRE(!probe.inner.has_value());
  REQUIRE(probe.extra == std::nullopt);
  const Probe with_extra = probe_ok(R"({"count":1,"extra":{"b":[1,-0,"x"]}})");
  REQUIRE(with_extra.extra.value_or(nullptr).dump() == R"({"b":[1,-0.0,"x"]})");
  const Probe with_inner = probe_ok(R"({"count":1,"inner":{"name":"a","tag":"t"}})");
  REQUIRE(with_inner.inner.has_value());
  REQUIRE(with_inner.inner.value_or(Inner{}).tag == "t");
}

TEST_CASE("json_read::strings in errors are written as Rust debug strings") {
  REQUIRE(probe_error("{\"count\":\"a\\u0301\\u200b\\t\\u001b\xC3\xA9\\\"\\\\\\u0000'\"}") ==
          "invalid type: string \"a\\u{301}\\u{200b}\\t\\u{1b}\xC3\xA9\\\"\\\\\\0'\", expected u64 "
          "at line 1 column 45");
}

TEST_CASE("json_read::from_slice refuses invalid UTF-8 in decoded strings only") {
  REQUIRE(probe_slice_error("{\"count\":1,\"note\":\"a\xFF"
                            "b\"}") == "invalid unicode code point at line 1 column 23");
  REQUIRE(probe_slice_error("{\"\xC3\":1}") == "invalid unicode code point at line 1 column 4");
  REQUIRE(probe_slice_error("{\"count\":\"\xFF\"}") ==
          "invalid unicode code point at line 1 column 12");
  REQUIRE(probe_slice_error("{\"count\":1,\"note\":\"\\u00e9\xC3\"}") ==
          "invalid unicode code point at line 1 column 27");
  REQUIRE(probe_slice_error("{\"count\":1,\"note\":\"a\xFF\x01\"}") ==
          "control character (\\u0000-\\u001F) found while parsing a string at line 1 column 22");
  REQUIRE(probe_slice_error("{\"count\":1,\"zzz\":\"a\xFF"
                            "b\"}")
              .empty());
  REQUIRE(probe_slice_error("{\"count\":1,\"zzz\":{\"\xFF\":\"\xFE\"}}").empty());
  REQUIRE(probe_slice_error("{\"count\":1,\"note\":\"中\"} ").empty());
}

TEST_CASE("json_read::peek_value looks at the next value and reads nothing") {
  JsonReader reader(R"(  ["a"] )");
  REQUIRE(reader.peek_value() == '[');
  REQUIRE(reader.peek_value() == '[');
  reader.begin_array("a sequence");
  REQUIRE(reader.next_element());
  REQUIRE(reader.peek_value() == '"');
  REQUIRE(reader.read_string() == "a");
  REQUIRE(!reader.next_element());
  reader.end();
  JsonReader blank("  ");
  REQUIRE(blank.peek_value() == std::nullopt);
  JsonReader object(R"({"k": null})");
  object.begin_object("a map");
  REQUIRE(object.next_key() == "k");
  REQUIRE(object.peek_value() == 'n');
  REQUIRE(object.read_null());
}

TEST_CASE("json_read::an error without a position is its message alone") {
  REQUIRE(to_string(DecodeError{.message = "boom", .line = 0, .column = 0}) == "boom");
  REQUIRE(to_string(DecodeError{.message = "boom", .line = 2, .column = 0}) ==
          "boom at line 2 column 0");
}

TEST_CASE("json_read::a number of more digits than an i32 counts wraps its exponent", "[slow]") {
  // 19 digits fill the u64 significand; the next 2^31 count the exponent past `i32::MAX`, which
  // wraps to `i32::MIN` as upstream's release build wraps it, and the number reads as 0.
  const std::string nines(std::size_t{19} + (std::size_t{1} << 31U), '9');
  const auto read = from_str<double>(nines, [](JsonReader& r) { return r.read_f64(); });
  REQUIRE(read.has_value());
  CHECK(read.value_or(1.0) == 0.0);
}

namespace {

// What `read_unit_variant` reads from `text`: the variant's name, or the error text.
std::string unit_variant(std::string_view text, std::span<const std::string_view> variants) {
  JsonReader reader(text);
  try {
    const std::size_t index = reader.read_unit_variant(variants);
    reader.end();
    return std::string{variants[index]};
  } catch (const DecodeFailure& failure) {
    return to_string(failure.error());
  }
}

// A `serde_json::Value` read from `text` with serde_json's `raw_value` feature on: its compact
// text, or the error text.
std::string raw_value(std::string_view text) {
  const auto value = parse_value(text, JsonReader::Options{.raw_value_key = true});
  return value ? value_text(*value) : to_string(value.error());
}

} // namespace

// Every expected text is what serde_json 1.0.151 reports for a `#[serde(rename_all =
// "snake_case")] enum Three { A, B, C }` (and its two- and one-variant kin).
TEST_CASE("json_read::a unit variant is its name, or a map of its name to null") {
  constexpr std::array<std::string_view, 3> three{"a", "b", "c"};
  constexpr std::array<std::string_view, 2> two{"a", "b"};
  constexpr std::array<std::string_view, 1> one{"a"};
  CHECK(unit_variant(R"("b")", three) == "b");
  CHECK(unit_variant(R"({"b":null})", three) == "b");
  CHECK(unit_variant(R"( { "c" : null } )", three) == "c");
  CHECK(unit_variant(R"("z")", three) ==
        "unknown variant `z`, expected one of `a`, `b`, `c` at line 1 column 3");
  CHECK(unit_variant(R"("z")", two) ==
        "unknown variant `z`, expected `a` or `b` at line 1 column 3");
  CHECK(unit_variant(R"("z")", one) == "unknown variant `z`, expected `a` at line 1 column 3");
  CHECK(unit_variant(R"("B")", three) ==
        "unknown variant `B`, expected one of `a`, `b`, `c` at line 1 column 3");
  CHECK(unit_variant(R"({"z":null})", three) ==
        "unknown variant `z`, expected one of `a`, `b`, `c` at line 1 column 4");
  CHECK(unit_variant(R"({"b":1})", three) ==
        "invalid type: integer `1`, expected unit at line 1 column 6");
  CHECK(unit_variant(R"({"b":{}})", three) ==
        "invalid type: map, expected unit at line 1 column 5");
  CHECK(unit_variant(R"({"b":nul})", three) == "expected ident at line 1 column 9");
  CHECK(unit_variant(R"({"b":null,"c":null})", three) == "expected value at line 1 column 9");
  CHECK(unit_variant("{}", three) == "expected value at line 1 column 2");
  CHECK(unit_variant("5", three) == "expected value at line 1 column 1");
  CHECK(unit_variant("null", three) == "expected value at line 1 column 1");
  CHECK(unit_variant(R"(["b"])", three) == "expected value at line 1 column 1");
  CHECK(unit_variant("{5:null}", three) == "key must be a string at line 1 column 2");
  CHECK(unit_variant("", three) == "EOF while parsing a value at line 1 column 0");
  CHECK(unit_variant(R"({"b")", three) == "EOF while parsing an object at line 1 column 4");
  CHECK(unit_variant(R"({"b":null)", three) == "EOF while parsing an object at line 1 column 9");
  CHECK(unit_variant(R"({"b" null})", three) == "expected `:` at line 1 column 6");
  CHECK(unit_variant(R"("b" x)", three) == "trailing characters at line 1 column 5");
}

// The `raw_value` feature reads an object whose first key is serde_json's private token as the
// JSON text its string holds. Every expected text is what serde_json 1.0.151 reports with it on.
TEST_CASE("json_read::the raw value key reads its string as JSON") {
  CHECK(raw_value(R"({"$serde_json::private::RawValue":"[1, 2]"})") == "[1,2]");
  CHECK(raw_value(R"({"$serde_json::private::RawValue" :  "{\"b\":1,\"a\":2}"  })") ==
        R"({"a":2,"b":1})");
  CHECK(
      raw_value(
          R"([{"$serde_json::private::RawValue":"{\"$serde_json::private::RawValue\":\"true\"}"}])") ==
      "[true]");
  // Only the first key is the token's place.
  CHECK(raw_value(R"({"a":1,"$serde_json::private::RawValue":"1"})") ==
        R"({"$serde_json::private::RawValue":"1","a":1})");
  // An error inside the string is placed in the string's own text.
  CHECK(raw_value(R"({"$serde_json::private::RawValue":"[1,"})") ==
        "EOF while parsing a value at line 1 column 3");
  CHECK(raw_value(R"({"$serde_json::private::RawValue":"1 2"})") ==
        "trailing characters at line 1 column 3");
  CHECK(raw_value(R"({"$serde_json::private::RawValue":"\"\\ud800\""})") ==
        "unexpected end of hex escape at line 1 column 8");
  CHECK(
      raw_value(R"({"$serde_json::private::RawValue":"{\"$serde_json::private::RawValue\":5}"})") ==
      "invalid type: integer `5`, expected raw value at line 1 column 35");
  CHECK(raw_value(R"({"$serde_json::private::RawValue":1})") ==
        "invalid type: integer `1`, expected raw value at line 1 column 35");
  // The object ends with the token's value.
  CHECK(raw_value(R"({"$serde_json::private::RawValue":"1","a":2})") ==
        "trailing comma at line 1 column 38");
  CHECK(raw_value(R"({"$serde_json::private::RawValue":"1",})") ==
        "trailing comma at line 1 column 38");
  CHECK(raw_value(R"({"$serde_json::private::RawValue":"1" x})") ==
        "trailing characters at line 1 column 39");
  CHECK(raw_value(R"({"$serde_json::private::RawValue":"1")") ==
        "EOF while parsing an object at line 1 column 37");
  // Without the feature, the token is a key like any other.
  const auto plain = parse_value(R"({"$serde_json::private::RawValue":"[1, 2]"})");
  REQUIRE(plain.has_value());
  CHECK(value_text(plain.value_or(nullptr)) == R"({"$serde_json::private::RawValue":"[1, 2]"})");
}

} // namespace eros::core::json
