// SPDX-License-Identifier: MIT
#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace eros::core {

// Objects keep insertion order, so serialised output follows field declaration order.
using Json = nlohmann::ordered_json;

// Upstream's `serde_json::Value` (and `Map<String, Value>`): objects are sorted by key bytes at
// every depth, and equality ignores the order they were read in.
using Value = nlohmann::json;

// `dump()` of a deep copy whose object keys are sorted, recursively, by their bytes.
std::string sorted_dump(const Json& value);

namespace detail {

// Throws Json::type_error: `at` is not of the `expected` type.
[[noreturn]] void bad_type(const Json& at, std::string_view expected);

// Throws Json::other_error: `at` has the right type but a value the caller does not accept.
[[noreturn]] void bad_value(const Json& at, const std::string& message);

// The string `j` holds; throws Json::type_error for any other type.
const std::string& string_value(const Json& j);

// The wire string of a fieldless variant, as serde reads it: `"variant"` or `{"variant": null}`.
// Throws Json::type_error for any other type of value, or a key that holds data, and
// Json::other_error for an object of any other size.
const std::string& unit_variant_name(const Json& j);

// Throws Json::type_error unless `j` is an object.
void require_object(const Json& j);

// The member `key` of `object` (a `Json` or a `Value`), or nullptr when it has none.
template <class J> const J* find_field(const J& object, std::string_view key) {
  const auto field = object.find(std::string{key});
  return field == object.end() ? nullptr : &*field;
}

// The member `key` of `object`; throws Json::other_error ("missing field `key`") when it has none.
const Json& required_field(const Json& object, std::string_view key);

} // namespace detail

// One row of a wire-string table: a variant and its wire string.
template <class E> using Wire = std::pair<E, std::string_view>;

// Fieldless enums travel as their wire string, looked up in a table of {value, "wire"} pairs.
template <class E, std::size_t N>
void enum_to_json(Json& j, E value, const std::array<Wire<E>, N>& table) {
  const auto entry = std::ranges::find(table, value, &Wire<E>::first);
  if (entry == table.end()) {
    throw std::logic_error("enum value has no wire string");
  }
  j = std::string{entry->second};
}

// Throws Json::type_error for a value that is not a wire string or `{"wire": null}`, and
// Json::other_error, naming the string, for an unknown one.
template <class E, std::size_t N>
void enum_from_json(const Json& j, E& value, const std::array<Wire<E>, N>& table) {
  const std::string& wire = detail::unit_variant_name(j);
  const auto entry = std::ranges::find(table, std::string_view{wire}, &Wire<E>::second);
  if (entry == table.end()) {
    detail::bad_value(j, "unknown variant `" + wire + "`");
  }
  value = entry->first;
}

// The integer `j` holds, as `I`. A float, even a whole one, is not an integer.
// Throws Json::type_error for a non-integer and Json::other_error for a value outside `I`'s range.
template <std::integral I> I json_int(const Json& j) {
  if (j.is_number_unsigned()) {
    const auto value = j.get<std::uint64_t>();
    if (!std::in_range<I>(value)) {
      detail::bad_value(j, "integer out of range");
    }
    return static_cast<I>(value);
  }
  if (j.is_number_integer()) {
    const auto value = j.get<std::int64_t>();
    if (!std::in_range<I>(value)) {
      detail::bad_value(j, "integer out of range");
    }
    return static_cast<I>(value);
  }
  detail::bad_type(j, "integer");
}

namespace detail {

// A type `get<T>()` reads with a bool or a float where serde takes only an integer: a float type
// other than `double`, or a sequence of integers.
template <class T>
concept ReadsLeniently = (std::is_floating_point_v<T> && !std::is_same_v<T, double>) ||
                         (std::ranges::range<T> && !std::is_same_v<T, std::string> &&
                          std::integral<std::ranges::range_value_t<T>> &&
                          !std::is_same_v<std::ranges::range_value_t<T>, bool>);

// `j` as a `T`, as serde reads it: an integer through `json_int`, anything else through `get<T>()`.
template <class T> T read_value(const Json& j) {
  if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
    return json_int<T>(j);
  } else {
    static_assert(!ReadsLeniently<T>,
                  "get<T>() takes a bool or a float here; read each integer through json_int");
    return j.get<T>();
  }
}

// A field without a default: absent is an error.
template <class T> T read_required(const Json& object, std::string_view key) {
  return read_value<T>(required_field(object, key));
}

// An `Option` field: absent and null are both none.
template <class T> std::optional<T> read_optional(const Json& object, std::string_view key) {
  const Json* field = find_field(object, key);
  if (field == nullptr || field->is_null()) {
    return std::nullopt;
  }
  return read_value<T>(*field);
}

// A field with `#[serde(default)]`: absent is `fallback`.
template <class T> T read_default(const Json& object, std::string_view key, T fallback) {
  const Json* field = find_field(object, key);
  if (field == nullptr) {
    return fallback;
  }
  return read_value<T>(*field);
}

// A field with `skip_serializing_if = "Option::is_none"`: written only when it holds a value.
template <class T>
void put_optional(Json& object, std::string_view key, const std::optional<T>& value) {
  if (value) {
    object[std::string{key}] = *value;
  }
}

} // namespace detail

} // namespace eros::core
