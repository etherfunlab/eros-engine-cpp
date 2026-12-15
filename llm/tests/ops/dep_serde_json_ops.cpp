// SPDX-License-Identifier: MIT
// `dep.serde_json.*`: decoding as serde_json 1.0.151 does it, the parts of serde's error text
// that come from Rust's own formatting, and how it writes an `f32`. The shapes are described in
// `tools/llm-golden/src/ops/dep_serde_json.rs`.

#include "openrouter_internal.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/text.hpp"

#include "support/case_floats.hpp"
#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdlib>
#include <expected>
#include <stdexcept>
#include <string>
#include <utility>

namespace eros::llm::testing {

namespace {

using core::Value;

// The correctly rounded double of a decimal (the test runs in the "C" locale). Apple's libc++ has
// no floating-point `std::from_chars`.
double parse_double(const std::string& text) {
  char* end = nullptr;
  const double x = std::strtod(text.c_str(), &end);
  if (text.empty() || end != text.c_str() + text.size()) {
    throw std::invalid_argument("not a float: " + text);
  }
  return x;
}

// The code points above ASCII that `debug_str` escapes, as `[[first, last], …]`; the surrogates
// between U+D7FF and U+E000 are bridged.
Value debug_escaped_ranges() {
  Value ranges = Value::array();
  std::uint32_t first = 0;
  std::uint32_t last = 0;
  bool open = false;
  for (std::uint32_t code = 0x80; code <= 0x10FFFF; ++code) {
    if (code >= 0xD800 && code <= 0xDFFF) {
      continue;
    }
    std::string text;
    core::push_char(text, static_cast<char32_t>(code));
    if (core::json::debug_str(text) == "\"" + text + "\"") {
      continue;
    }
    if (open && (last + 1 == code || (last == 0xD7FF && code == 0xE000))) {
      last = code;
      continue;
    }
    if (open) {
      ranges.push_back(Value::array({first, last}));
    }
    first = code;
    last = code;
    open = true;
  }
  if (open) {
    ranges.push_back(Value::array({first, last}));
  }
  return ranges;
}

// The input of a slice op: an array of byte values.
std::string bytes_of(const Value& input) {
  std::string bytes;
  for (const Value& b : input) {
    bytes.push_back(static_cast<char>(b.get<std::uint8_t>()));
  }
  return bytes;
}

// `IgnoredAny`: the value skipped, `null` in its place.
Value skip(core::json::JsonReader& reader) {
  reader.skip_value();
  return nullptr;
}

// A decode as `{"Ok": value}` or `{"Err": {"text", "line", "column"}}`.
Value result(std::expected<Value, core::json::DecodeError> decoded) {
  if (decoded) {
    return Value::object({{"Ok", std::move(*decoded)}});
  }
  const core::json::DecodeError& e = decoded.error();
  Value err = Value::object();
  err["text"] = to_string(e);
  err["line"] = e.line;
  err["column"] = e.column;
  return Value::object({{"Err", std::move(err)}});
}

OpTable dep_serde_json_ops() {
  OpTable ops;
  ops["dep.serde_json.from_str_value"] = [](const Value& input, CaseContext&) {
    return ok(result(core::json::parse_value(input.get_ref<const std::string&>())));
  };
  ops["dep.serde_json.from_slice_value"] = [](const Value& input, CaseContext&) {
    return ok(result(core::json::parse_value_slice(bytes_of(input))));
  };
  ops["dep.serde_json.from_slice_ignored"] = [](const Value& input, CaseContext&) {
    return ok(result(core::json::from_slice<Value>(bytes_of(input), skip)));
  };
  ops["dep.serde_json.unexpected_float"] = [](const Value& input, CaseContext&) {
    return ok(
        core::json::invalid_type_float(parse_double(input.get_ref<const std::string&>()), "u64"));
  };
  ops["dep.serde_json.unexpected_str"] = [](const Value& input, CaseContext&) {
    return ok(core::json::invalid_type_str(input.get_ref<const std::string&>(), "u64"));
  };
  ops["dep.serde_json.debug_escaped_ranges"] = [](const Value&, CaseContext&) {
    return ok(debug_escaped_ranges());
  };
  // `serde_json::to_string` of each `f32`.
  ops["dep.serde_json.f32_to_string_each"] = [](const Value& input, CaseContext&) {
    Value each = Value::array();
    for (const float x : floats_of(input)) {
      each.push_back(core::json::f32_text(x));
    }
    return ok(std::move(each));
  };
  // The text of each `f32` as a `serde_json::Value`: widened to a double.
  ops["dep.serde_json.f32_value_to_string_each"] = [](const Value& input, CaseContext&) {
    Value each = Value::array();
    for (const float x : floats_of(input)) {
      each.push_back(core::json::value_text(openrouter::f32_value(x)));
    }
    return ok(std::move(each));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_serde_json") { run_area("dep_serde_json", dep_serde_json_ops()); }

} // namespace eros::llm::testing
