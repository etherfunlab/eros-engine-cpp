// SPDX-License-Identifier: MIT
#include "eros/core/json_write.hpp"

#include "eros/core/json_read.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace eros::core::json {

namespace {

using core::Value;

void write_string(std::string_view text, std::string& out) {
  static constexpr std::string_view HEX = "0123456789abcdef";
  out += '"';
  for (const char c : text) {
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (static_cast<unsigned char>(c) < 0x20U) {
        out += "\\u00";
        out += HEX[static_cast<unsigned char>(c) >> 4U];
        out += HEX[static_cast<unsigned char>(c) & 0x0FU];
      } else {
        out += c;
      }
    }
  }
  out += '"';
}

void write(const Value& value, std::string& out) {
  switch (value.type()) {
  case Value::value_t::null:
    out += "null";
    return;
  case Value::value_t::boolean:
    out += value.get<bool>() ? "true" : "false";
    return;
  case Value::value_t::number_integer:
    out += std::to_string(value.get<std::int64_t>());
    return;
  case Value::value_t::number_unsigned:
    out += std::to_string(value.get<std::uint64_t>());
    return;
  case Value::value_t::number_float: {
    const auto x = value.get<double>();
    out += std::isfinite(x) ? float_text(x) : "null";
    return;
  }
  case Value::value_t::string:
    write_string(value.get_ref<const std::string&>(), out);
    return;
  case Value::value_t::array: {
    out += '[';
    bool first = true;
    for (const Value& element : value) {
      if (!first) {
        out += ',';
      }
      first = false;
      write(element, out);
    }
    out += ']';
    return;
  }
  case Value::value_t::object: {
    out += '{';
    bool first = true;
    for (const auto& [key, member] : value.items()) {
      if (!first) {
        out += ',';
      }
      first = false;
      write_string(key, out);
      out += ':';
      write(member, out);
    }
    out += '}';
    return;
  }
  case Value::value_t::binary:
  case Value::value_t::discarded:
    break;
  }
  throw std::logic_error("a JSON value of no serde_json kind");
}

} // namespace

std::string value_text(const Value& value) {
  std::string out;
  write(value, out);
  return out;
}

} // namespace eros::core::json
