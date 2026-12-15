// SPDX-License-Identifier: MIT
#include "personas.hpp"

#include "rust_format.hpp"
#include "toml_bridge.hpp"

#include "eros/core/json.hpp"

#include <cmath>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::personas {

namespace {

// serde's `Unexpected` for a TOML value, as `invalid type` names it. A date-time reaches serde as a
// map.
std::string unexpected(const core::Json& value) {
  if (value.is_boolean()) {
    return std::format("boolean `{}`", value.get<bool>());
  }
  if (value.is_number_integer()) {
    return std::format("integer `{}`", value.get<std::int64_t>());
  }
  if (value.is_number_float()) {
    // serde's `WithDecimalPoint`: Rust's `Display`, a point added to a finite whole number.
    const auto x = value.get<double>();
    std::string text = llm::detail::f64_display(x);
    if (std::isfinite(x) && !text.contains('.')) {
      text += ".0";
    }
    return std::format("floating point `{}`", text);
  }
  if (value.is_array()) {
    return "sequence";
  }
  return "map";
}

// A `serde_json::Value` read from TOML: a float that is not finite becomes `null`.
core::Value to_value(const core::Json& value) {
  if (value.is_object()) {
    core::Value object = core::Value::object();
    for (const auto& [key, member] : value.items()) {
      object[key] = to_value(member);
    }
    return object;
  }
  if (value.is_array()) {
    core::Value array = core::Value::array();
    for (const core::Json& element : value) {
      array.push_back(to_value(element));
    }
    return array;
  }
  if (value.is_number_float()) {
    const auto x = value.get<double>();
    return std::isfinite(x) ? core::Value(x) : core::Value(nullptr);
  }
  if (value.is_number_integer()) {
    return value.get<std::int64_t>();
  }
  if (value.is_boolean()) {
    return value.get<bool>();
  }
  return value.get<std::string>();
}

} // namespace

std::expected<core::PersonaGenome, std::string> parse_persona(std::string_view text) {
  auto document = llm::detail::parse_toml(text);
  if (!document) {
    return std::unexpected(std::move(document.error()));
  }
  // serde's derive visits the keys in document order, then reports the first required field
  // missing in declaration order.
  std::optional<std::string> name;
  std::optional<std::string> tip_personality;
  std::optional<std::string> system_prompt;
  core::Value art_metadata;
  for (const auto& [key, value] : document->items()) {
    const bool text_field = key == "name" || key == "tip_personality" || key == "system_prompt";
    if (text_field && !value.is_string()) {
      return std::unexpected(
          std::format("invalid type: {}, expected a string\n", unexpected(value)));
    }
    if (key == "name") {
      name = value.get<std::string>();
    } else if (key == "tip_personality") {
      tip_personality = value.get<std::string>();
    } else if (key == "system_prompt") {
      system_prompt = value.get<std::string>();
    } else if (key == "art_metadata") {
      art_metadata = to_value(value);
    }
  }
  if (!name) {
    return std::unexpected(std::string{"missing field `name`\n"});
  }
  if (!system_prompt) {
    return std::unexpected(std::string{"missing field `system_prompt`\n"});
  }
  return core::PersonaGenome{
      .id = std::nullopt,
      .name = std::move(*name),
      .system_prompt = std::move(*system_prompt),
      .tip_personality = std::move(tip_personality),
      .art_metadata = std::move(art_metadata),
  };
}

} // namespace eros::server::personas
