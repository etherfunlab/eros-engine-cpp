// SPDX-License-Identifier: MIT
// What `{}` writes for a `toml::Value`: toml 0.8.23's `Display` hands the value to `toml_edit`
// 0.22.27's serializer, which encodes it with `toml_write` 0.1.2 (strings, keys, numbers) and its
// own default spacing (arrays, inline tables).

#include "toml_bridge.hpp"

#include "eros/core/json.hpp"
#include "eros/core/rust_format.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::detail {

namespace {

using core::Json;

constexpr std::string_view DATETIME_KEY = "$__toml_private_datetime";

// How a string is written.
enum class Encoding : std::uint8_t { Literal, Basic, MlLiteral, MlBasic };

// A control character that needs an escape code: below U+0020 but the tab, and DEL.
bool is_control(unsigned char b) { return (b <= 0x1F && b != '\t') || b == 0x7F; }

// `toml_write`'s `ValueMetrics`.
struct ValueMetrics {
  std::size_t max_single_quotes = 0;
  std::size_t max_double_quotes = 0;
  bool escape_codes = false;
  bool escape = false;
  bool newline = false;
};

ValueMetrics value_metrics(std::string_view text) {
  ValueMetrics metrics;
  std::size_t single_quotes = 0;
  std::size_t double_quotes = 0;
  for (const char c : text) {
    single_quotes = c == '\'' ? single_quotes + 1 : 0;
    metrics.max_single_quotes = std::max(metrics.max_single_quotes, single_quotes);
    double_quotes = c == '"' ? double_quotes + 1 : 0;
    metrics.max_double_quotes = std::max(metrics.max_double_quotes, double_quotes);
    const auto b = static_cast<unsigned char>(c);
    if (b == '\\') {
      metrics.escape = true;
    } else if (b == '\n') {
      metrics.newline = true;
    } else if (is_control(b)) {
      metrics.escape_codes = true;
    }
  }
  return metrics;
}

// Whether a key may hold `b` and stay bare: `A-Za-z0-9_-`.
bool is_bare_key_byte(unsigned char b) {
  return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || b == '-' ||
         b == '_';
}

// `toml_write`'s `KeyMetrics`.
struct KeyMetrics {
  bool unquoted = true;
  bool single_quotes = false;
  bool double_quotes = false;
  bool escape_codes = false;
  bool escape = false;
};

KeyMetrics key_metrics(std::string_view text) {
  KeyMetrics metrics;
  metrics.unquoted = !text.empty();
  for (const char c : text) {
    const auto b = static_cast<unsigned char>(c);
    if (!is_bare_key_byte(b)) {
      metrics.unquoted = false;
    }
    if (b == '\'') {
      metrics.single_quotes = true;
    } else if (b == '"') {
      metrics.double_quotes = true;
    } else if (b == '\\') {
      metrics.escape = true;
    } else if (is_control(b)) {
      metrics.escape_codes = true;
    }
  }
  return metrics;
}

// `toml_write`'s `write_toml_value`: `decoded` inside the delimiters of `encoding`, escaped where
// the encoding is a basic one. `newline` is whether the text holds a line feed.
std::string write_string(std::string_view decoded, Encoding encoding, bool newline) {
  const bool escaped = encoding == Encoding::Basic || encoding == Encoding::MlBasic;
  const bool multi_line = encoding == Encoding::MlLiteral || encoding == Encoding::MlBasic;
  std::string delimiter;
  switch (encoding) {
  case Encoding::Literal:
    delimiter = "'";
    break;
  case Encoding::Basic:
    delimiter = "\"";
    break;
  case Encoding::MlLiteral:
    delimiter = "'''";
    break;
  case Encoding::MlBasic:
    delimiter = R"(""")";
    break;
  }
  std::string out = delimiter;
  if (newline && multi_line) {
    out += '\n';
  }
  if (!escaped) {
    out += decoded;
    return out + delimiter;
  }
  const std::size_t max_double_quotes = multi_line ? 2 : 0;
  std::string_view stream = decoded;
  while (!stream.empty()) {
    std::size_t unescaped_end = 0;
    std::string_view code;
    std::size_t double_quotes = 0;
    for (std::size_t i = 0; i < stream.size(); ++i) {
      const auto b = static_cast<unsigned char>(stream[i]);
      if (b == '"') {
        ++double_quotes;
        if (max_double_quotes < double_quotes) {
          code = "\\\"";
          break;
        }
      } else {
        double_quotes = 0;
      }
      if (b == 0x08) {
        code = "\\b";
        break;
      }
      if (b == '\t') {
        code = "\\t";
        break;
      }
      if (b == '\n' && !multi_line) {
        code = "\\n";
        break;
      }
      if (b == 0x0C) {
        code = "\\f";
        break;
      }
      if (b == '\r') {
        code = "\\r";
        break;
      }
      if (b == '\\') {
        code = "\\\\";
        break;
      }
      if (b != '\n' && (b <= 0x1F || b == 0x7F)) {
        break;
      }
      unescaped_end = i + 1;
    }
    out += stream.substr(0, unescaped_end);
    out += code;
    stream.remove_prefix(unescaped_end + (code.empty() ? 0 : 1));
    if (code.empty() && !stream.empty()) {
      // A control character with no short code: `\u00XX`.
      constexpr std::string_view HEX = "0123456789ABCDEF";
      const auto b = static_cast<unsigned char>(stream.front());
      out += "\\u00";
      out += HEX[b >> 4U];
      out += HEX[b & 0x0FU];
      stream.remove_prefix(1);
    }
  }
  return out + delimiter;
}

// `TomlStringBuilder::as_default`: the plainest encoding the text allows.
std::string string_text(std::string_view text) {
  const ValueMetrics m = value_metrics(text);
  if (!m.escape_codes && !m.escape && m.max_double_quotes == 0 && !m.newline) {
    return write_string(text, Encoding::Basic, m.newline);
  }
  if (!m.escape_codes && m.max_single_quotes == 0 && !m.newline) {
    return write_string(text, Encoding::Literal, m.newline);
  }
  if (!m.escape_codes && !m.escape && m.max_double_quotes <= 2) {
    return write_string(text, Encoding::MlBasic, m.newline);
  }
  if (!m.escape_codes && m.max_single_quotes <= 2) {
    return write_string(text, Encoding::MlLiteral, m.newline);
  }
  return write_string(text, m.newline ? Encoding::MlBasic : Encoding::Basic, m.newline);
}

// `TomlKeyBuilder::as_default`: bare when the key allows it, else quoted.
std::string key_text(std::string_view key) {
  const KeyMetrics m = key_metrics(key);
  if (m.unquoted) {
    return std::string{key};
  }
  if (!m.escape_codes && !m.escape && !m.double_quotes) {
    return write_string(key, Encoding::Basic, false);
  }
  if (!m.escape_codes && !m.single_quotes) {
    return write_string(key, Encoding::Literal, false);
  }
  return write_string(key, Encoding::Basic, false);
}

// `f64`'s `WriteTomlValue`: a whole number keeps a point, and `inf` and `nan` are TOML's. The
// serializer drops the sign of a NaN (`-nan` is written `nan`).
std::string float_text(double x) {
  if (std::isnan(x)) {
    return "nan";
  }
  if (x == 0.0) {
    return std::signbit(x) ? "-0.0" : "0.0";
  }
  const std::string text = core::f64_display(x);
  return std::fmod(x, 1.0) == 0.0 ? text + ".0" : text;
}

// `value` between the spacing `prefix` and `suffix` it takes from its place: `toml_edit` writes a
// value with the default spacing of the array or table that holds it. A date-time that is an
// element of an array is its text; anywhere else it is the one-key table it is held as.
std::string encode(const Json& value, std::string_view prefix, std::string_view suffix,
                   bool array_element) {
  std::string out{prefix};
  if (value.is_boolean()) {
    out += value.get<bool>() ? "true" : "false";
  } else if (value.is_number_integer()) {
    out += std::to_string(value.get<std::int64_t>());
  } else if (value.is_number_float()) {
    out += float_text(value.get<double>());
  } else if (value.is_string()) {
    out += string_text(value.get_ref<const std::string&>());
  } else if (value.is_array()) {
    out += '[';
    bool first = true;
    for (const Json& element : value) {
      if (!first) {
        out += ',';
      }
      out += encode(element, first ? "" : " ", "", true);
      first = false;
    }
    out += ']';
  } else if (value.is_object()) {
    if (array_element && is_toml_datetime(value)) {
      out += value.at(DATETIME_KEY).get_ref<const std::string&>();
    } else {
      // A `toml::Table` keeps its keys in byte order.
      std::vector<std::pair<std::string_view, const Json*>> entries;
      for (const auto& [key, member] : value.items()) {
        entries.emplace_back(key, &member);
      }
      std::ranges::sort(entries, {}, &std::pair<std::string_view, const Json*>::first);
      out += '{';
      for (std::size_t i = 0; i < entries.size(); ++i) {
        if (i != 0) {
          out += ',';
        }
        out += ' ' + key_text(entries[i].first) + " =";
        out += encode(*entries[i].second, " ", i + 1 == entries.size() ? " " : "", false);
      }
      out += '}';
    }
  } else {
    throw std::logic_error("a TOML value is a boolean, a number, a string, an array or a table");
  }
  return out + std::string{suffix};
}

} // namespace

bool is_toml_datetime(const Json& value) {
  return value.is_object() && value.size() == 1 && value.contains(DATETIME_KEY) &&
         value.at(DATETIME_KEY).is_string();
}

std::string toml_value_text(const Json& value) { return encode(value, "", "", false); }

} // namespace eros::llm::detail
