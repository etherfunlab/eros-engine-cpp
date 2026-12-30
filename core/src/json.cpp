// SPDX-License-Identifier: MIT
#include "eros/core/json.hpp"

#include <string>
#include <string_view>

namespace eros::core::detail {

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

Fields::Fields(const Json& source, Reading reading) : source_(source), reading_(reading) {
  if (!source.is_object() && !source.is_array()) {
    bad_type(source, "object or array");
  }
}

bool Fields::is_unit_in_empty_map(const Json& field) {
  return field.is_object() && field.size() == 1 && field.begin().value().is_object() &&
         field.begin().value().empty();
}

const Json* Fields::next(std::string_view key) {
  if (source_.is_object()) {
    return find_field(source_, key);
  }
  return position_ < source_.size() ? &source_[position_++] : nullptr;
}

void Fields::end() const {
  if (source_.is_array() && position_ < source_.size()) {
    bad_value(source_, "invalid length " + std::to_string(source_.size()) + ", expected " +
                           std::to_string(position_) + " elements in sequence");
  }
}

void Fields::missing(std::string_view key) const {
  bad_value(source_, "missing field `" + std::string{key} + "`");
}

} // namespace eros::core::detail
