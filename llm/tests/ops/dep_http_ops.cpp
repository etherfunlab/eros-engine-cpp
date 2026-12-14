// SPDX-License-Identifier: MIT
// `dep.http.*`: the parts of the `http` crate (1.5.0) that llm inherits through reqwest's
// `HeaderMap`, `HeaderName`, `HeaderValue` and `StatusCode`. The shapes are described in
// `tools/llm-golden/src/ops/dep_http.rs`.

#include "eros/llm/http_types.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace eros::llm::testing {

namespace {

using core::Value;

// The bytes a header op takes: a string, an array of byte values, or `{"repeat": text, "count":
// n}`.
std::string input_bytes(const Value& input) {
  if (input.is_string()) {
    return input.get<std::string>();
  }
  std::string bytes;
  if (input.is_array()) {
    for (const Value& b : input) {
      bytes.push_back(static_cast<char>(b.get<std::uint8_t>()));
    }
    return bytes;
  }
  const auto count = input.at("count").get<std::size_t>();
  for (std::size_t i = 0; i < count; ++i) {
    bytes += input.at("repeat").get_ref<const std::string&>();
  }
  return bytes;
}

// Every byte `b` of 0..=255 for which `accepts` takes the one-byte text, as an array.
template <class Accepts> Value table(Accepts accepts) {
  Value accepted = Value::array();
  for (unsigned b = 0; b <= 255; ++b) {
    if (accepts(std::string(1, static_cast<char>(b)))) {
      accepted.push_back(b);
    }
  }
  return accepted;
}

Value header_name(const std::string& bytes) {
  if (!http::is_valid_header_name(bytes)) {
    return Value::object({{"valid", false}, {"name", nullptr}});
  }
  // A map stores a name as `HeaderName::from_bytes` normalises it.
  http::HeaderMap map;
  map.insert(bytes, "");
  return Value::object({{"valid", true}, {"name", map.entries().front().first}});
}

Value header_map(const Value& input) {
  http::HeaderMap map;
  Value gets = Value::array();
  for (const Value& step : input.at("steps")) {
    const auto& kind = step.at(0).get_ref<const std::string&>();
    const auto& name = step.at(1).get_ref<const std::string&>();
    if (kind == "insert") {
      map.insert(name, step.at(2).get<std::string>());
    } else if (kind == "append") {
      map.append(name, step.at(2).get<std::string>());
    } else if (kind == "get") {
      const std::string* value = map.get(name);
      gets.push_back(value != nullptr ? Value(*value) : Value(nullptr));
    } else {
      throw std::invalid_argument("unknown header_map step " + kind);
    }
  }
  Value entries = Value::array();
  for (const auto& [name, value] : map.entries()) {
    entries.push_back(Value::array({name, value}));
  }
  return Value::object({{"entries", std::move(entries)}, {"gets", std::move(gets)}});
}

OpTable dep_http_ops() {
  OpTable ops;
  ops["dep.http.header_name"] = [](const Value& input, CaseContext&) {
    return ok(header_name(input_bytes(input)));
  };
  ops["dep.http.header_name_table"] = [](const Value&, CaseContext&) {
    return ok(table([](const std::string& name) { return http::is_valid_header_name(name); }));
  };
  ops["dep.http.header_value"] = [](const Value& input, CaseContext&) {
    return ok(Value::object({{"valid", http::is_valid_header_value(input_bytes(input))}}));
  };
  ops["dep.http.header_value_table"] = [](const Value&, CaseContext&) {
    return ok(table([](const std::string& value) { return http::is_valid_header_value(value); }));
  };
  ops["dep.http.header_map"] = [](const Value& input, CaseContext&) {
    return ok(header_map(input));
  };
  // `StatusCode::from_u16` takes 100..=999.
  ops["dep.http.status_display"] = [](const Value& input, CaseContext&) {
    const auto code = input.get<std::uint16_t>();
    if (code < 100 || code > 999) {
      return error("InvalidStatusCode", "invalid status code");
    }
    return ok(http::status_display(code));
  };
  ops["dep.http.status_table"] = [](const Value&, CaseContext&) {
    Value displays = Value::array();
    for (std::uint16_t code = 100; code <= 999; ++code) {
      displays.push_back(http::status_display(code));
    }
    return ok(std::move(displays));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_http") { run_area("dep_http", dep_http_ops()); }

} // namespace eros::llm::testing
