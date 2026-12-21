// SPDX-License-Identifier: MIT
#pragma once

// What serde's derived `Deserialize` does for a struct, shared by the request readers: the struct
// from a map, its fields by name, or from a sequence, its fields in declaration order.

#include "eros/core/json_read.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string_view>

namespace eros::server::dto {

// A struct serde derives, named `expecting` (`"struct T"`), with `fields` in declaration order.
// `field(i)` reads the value of field `i`. From a map, a field named twice is `duplicate field`; an
// unknown key is skipped, or refused when `deny_unknown`. From a sequence, a missing element takes
// its default where `has_default` says it has one, else is `invalid length`. Fields missing from a
// map are the caller's to check once this returns, in declaration order.
void read_struct(core::json::JsonReader& reader, std::string_view expecting,
                 std::span<const std::string_view> fields, std::span<const bool> has_default,
                 bool deny_unknown, const std::function<void(std::size_t)>& field);

// `Option<T>`: `null` is none, anything else is read by `read`.
template <class Read>
auto optional(core::json::JsonReader& reader, Read read) -> std::optional<decltype(read(reader))> {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return read(reader);
}

} // namespace eros::server::dto
