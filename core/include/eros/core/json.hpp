// SPDX-License-Identifier: MIT
#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::core {

// Objects keep insertion order, so serialised output follows field declaration order.
using Json = nlohmann::ordered_json;

// `dump()` of a deep copy whose object keys are sorted, recursively, by their bytes.
std::string sorted_dump(const Json& value);

namespace detail {

// Throws Json::type_error: `at` is not of the `expected` type.
[[noreturn]] void bad_type(const Json& at, std::string_view expected);

// Throws Json::other_error: `at` has the right type but a value the caller does not accept.
[[noreturn]] void bad_value(const Json& at, const std::string& message);

// The string `j` holds; throws Json::type_error for any other type.
const std::string& string_value(const Json& j);

} // namespace detail

// Fieldless enums travel as their wire string, looked up in a table of {value, "wire"} pairs.
template <class E, std::size_t N>
void enum_to_json(Json& j, E value, const std::array<std::pair<E, std::string_view>, N>& table) {
  const auto entry = std::ranges::find(table, value, &std::pair<E, std::string_view>::first);
  if (entry == table.end()) {
    throw std::logic_error("enum value has no wire string");
  }
  j = std::string{entry->second};
}

// Throws Json::type_error for a non-string and Json::other_error, naming the string, for an
// unknown one.
template <class E, std::size_t N>
void enum_from_json(const Json& j, E& value,
                    const std::array<std::pair<E, std::string_view>, N>& table) {
  const std::string& wire = detail::string_value(j);
  const auto entry =
      std::ranges::find(table, std::string_view{wire}, &std::pair<E, std::string_view>::second);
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

} // namespace eros::core
