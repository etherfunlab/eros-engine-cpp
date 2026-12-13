// SPDX-License-Identifier: MIT
// `dep.serde_json.*`: decoding as serde_json 1.0.151 does it, and the parts of serde's error text
// that come from Rust's own formatting. The shapes are described in
// `tools/llm-golden/src/ops/dep_serde_json.rs`.

#include "serde_json_reader.hpp"

#include "eros/core/text.hpp"
#include "eros/llm/decode_error.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace eros::llm::testing {

namespace {

using core::Value;

double parse_double(const std::string& text) {
  double x = 0;
  const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), x);
  if (ec != std::errc{} || end != text.data() + text.size()) {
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
    if (detail::debug_str(text) == "\"" + text + "\"") {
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

OpTable dep_serde_json_ops() {
  OpTable ops;
  ops["dep.serde_json.from_str_value"] = [](const Value& input, CaseContext&) {
    auto parsed = detail::parse_value(input.get_ref<const std::string&>());
    if (parsed) {
      return ok(Value::object({{"Ok", std::move(*parsed)}}));
    }
    const DecodeError& e = parsed.error();
    Value err = Value::object();
    err["text"] = to_string(e);
    err["line"] = e.line;
    err["column"] = e.column;
    return ok(Value::object({{"Err", std::move(err)}}));
  };
  ops["dep.serde_json.unexpected_float"] = [](const Value& input, CaseContext&) {
    return ok(detail::invalid_type_float(parse_double(input.get_ref<const std::string&>()), "u64"));
  };
  ops["dep.serde_json.unexpected_str"] = [](const Value& input, CaseContext&) {
    return ok(detail::invalid_type_str(input.get_ref<const std::string&>(), "u64"));
  };
  ops["dep.serde_json.debug_escaped_ranges"] = [](const Value&, CaseContext&) {
    return ok(debug_escaped_ranges());
  };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_serde_json") { run_area("dep_serde_json", dep_serde_json_ops()); }

} // namespace eros::llm::testing
