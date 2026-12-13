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

// The string `j` holds; throws Json::type_error for any other type. The string is `j`'s own, so a
// temporary is refused.
const std::string& string_value(const Json& j);
const std::string& string_value(const Json&&) = delete;

// The wire string of a fieldless variant, as serde reads it: `"variant"` or `{"variant": null}`.
// Throws Json::type_error for any other type of value, or a key that holds data, and
// Json::other_error for an object of any other size.
const std::string& unit_variant_name(const Json& j);
const std::string& unit_variant_name(const Json&&) = delete;

// The member `key` of `object` (a `Json` or a `Value`), or nullptr when it has none. The pointer
// is into `object`, so a temporary is refused.
template <class J> const J* find_field(const J& object, std::string_view key) {
  const auto field = object.find(std::string{key});
  return field == object.end() ? nullptr : &*field;
}
template <class J> const J* find_field(const J&&, std::string_view) = delete;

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

// Where serde reads a struct's fields from: the input as it is, or the `Content` it buffers for an
// internally tagged enum, whose fields are read out of that buffer. The buffer reads a unit as
// `null` or as an empty map, so a unit variant is `"v"`, `{"v": null}` and, there only, `{"v":
// {}}`.
enum class Reading : std::uint8_t { Direct, Buffered };

// The fields of a struct, read as serde's derived `Deserialize` reads them: by name from a JSON
// object, or by position from a JSON array. The caller asks for the fields in declaration order,
// once each. The order is the position in an array and has no effect on an object; an object's
// unknown members are ignored.
class Fields {
public:
  // Throws Json::type_error unless `source` is an object or an array. `source` must outlive the
  // `Fields`, which refers to it; a temporary is refused.
  explicit Fields(const Json& source, Reading reading = Reading::Direct);
  explicit Fields(const Json&&, Reading = Reading::Direct) = delete;

  // The next field: the member `key` of an object, the next element of an array. nullptr when
  // there is none.
  const Json* next(std::string_view key);

  // Throws Json::other_error when an array has elements left: serde reads no more than the
  // struct's fields.
  void end() const;

  // A field without an attribute: absent is an error.
  template <class T> T required(std::string_view key) {
    const Json* field = next(key);
    if (field == nullptr) {
      missing(key);
    }
    return read<T>(*field);
  }

  // An `Option<T>` field without `default`: null is none, and an object may leave it out. An array
  // may not: its element is a position like any other.
  template <class T> std::optional<T> option(std::string_view key) {
    const Json* field = next(key);
    if (field == nullptr && source_.is_array()) {
      missing(key);
    }
    return none_or<T>(field);
  }

  // An `Option<T>` field with `#[serde(default)]`: absent and null are both none.
  template <class T> std::optional<T> defaulted_option(std::string_view key) {
    return none_or<T>(next(key));
  }

  // A field with `#[serde(default)]`: absent is `fallback`.
  template <class T> T defaulted(std::string_view key, T fallback) {
    const Json* field = next(key);
    return field == nullptr ? std::move(fallback) : read<T>(*field);
  }

private:
  // `field` as a `T`; an enum in buffered content also reads `{"v": {}}` as `{"v": null}`.
  template <class T> [[nodiscard]] T read(const Json& field) const {
    if constexpr (std::is_enum_v<T>) {
      if (reading_ == Reading::Buffered && is_unit_in_empty_map(field)) {
        Json unit = Json::object();
        unit[field.begin().key()] = nullptr;
        return read_value<T>(unit);
      }
    }
    return read_value<T>(field);
  }

  template <class T> std::optional<T> none_or(const Json* field) const {
    if (field == nullptr || field->is_null()) {
      return std::nullopt;
    }
    return read<T>(*field);
  }

  static bool is_unit_in_empty_map(const Json& field);
  [[noreturn]] void missing(std::string_view key) const;

  const Json& source_;
  Reading reading_;
  std::size_t position_ = 0;
};

// What `read` builds from the fields of `source`, then the check that an array has no element
// left over.
template <class Read>
auto read_struct(const Json& source, Read&& read, Reading reading = Reading::Direct) {
  Fields fields{source, reading};
  auto value = std::forward<Read>(read)(fields);
  fields.end();
  return value;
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
