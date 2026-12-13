// SPDX-License-Identifier: MIT
#include "eros/core/json.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::core {

namespace {

Json sorted_copy(const Json& value) {
  if (value.is_object()) {
    std::vector<std::pair<std::string, Json>> entries;
    entries.reserve(value.size());
    for (const auto& [key, member] : value.items()) {
      entries.emplace_back(key, sorted_copy(member));
    }
    std::ranges::sort(entries, {}, &std::pair<std::string, Json>::first);
    Json sorted = Json::object();
    for (auto& [key, member] : entries) {
      sorted[key] = std::move(member);
    }
    return sorted;
  }
  if (value.is_array()) {
    Json sorted = Json::array();
    for (const auto& element : value) {
      sorted.push_back(sorted_copy(element));
    }
    return sorted;
  }
  return value;
}

} // namespace

std::string sorted_dump(const Json& value) { return sorted_copy(value).dump(); }

namespace detail {

void bad_type(const Json& at, std::string_view expected) {
  throw Json::type_error::create(
      302, "type must be " + std::string{expected} + ", but is " + at.type_name(), &at);
}

void bad_value(const Json& at, const std::string& message) {
  throw Json::other_error::create(1001, message, &at);
}

const std::string& string_value(const Json& j) {
  if (!j.is_string()) {
    bad_type(j, "string");
  }
  return j.get_ref<const std::string&>();
}

const std::string& unit_variant_name(const Json& j) {
  if (j.is_string()) {
    return j.get_ref<const std::string&>();
  }
  if (!j.is_object()) {
    bad_type(j, "string or object");
  }
  if (j.size() != 1) {
    bad_value(j, "invalid value: map, expected map with a single key");
  }
  // A unit variant carries a unit: JSON null.
  if (!j.begin().value().is_null()) {
    bad_type(j.begin().value(), "null");
  }
  return j.begin().key();
}

void require_object(const Json& j) {
  if (!j.is_object()) {
    bad_type(j, "object");
  }
}

const Json* find_field(const Json& object, std::string_view key) {
  const auto field = object.find(std::string{key});
  return field == object.end() ? nullptr : &*field;
}

const Json& required_field(const Json& object, std::string_view key) {
  const Json* field = find_field(object, key);
  if (field == nullptr) {
    bad_value(object, "missing field `" + std::string{key} + "`");
  }
  return *field;
}

} // namespace detail

} // namespace eros::core
