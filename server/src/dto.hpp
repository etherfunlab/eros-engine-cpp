// SPDX-License-Identifier: MIT
#pragma once

// What serde's derived `Deserialize` does for a struct, shared by the request readers: the struct
// from a map, its fields by name, or from a sequence, its fields in declaration order.

#include "eros/core/json_read.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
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

// `Option<String>` and `Option<bool>`.
std::optional<std::string> read_optional_string(core::json::JsonReader& reader);
std::optional<bool> read_optional_bool(core::json::JsonReader& reader);

// An untagged enum (`T` holds the variant in `value`): the value buffered as serde's `Content`
// (`buffer_value`), then each of `reads` tried in order on it with a fresh reader, the first that
// takes it winning; none when no variant takes it. The caller raises serde's `data did not match
// any variant of untagged enum <T>` with `fail_unplaced`.
template <class T, class... Reads>
std::optional<T> first_variant(std::string_view content, Reads... reads) {
  const auto attempt = [content](auto read) -> std::optional<T> {
    core::json::JsonReader sub(content, core::json::JsonReader::Source::Str,
                               {.raw_value_key = false});
    try {
      return T{.value = read(sub)};
    } catch (const core::json::DecodeFailure&) {
      return std::nullopt;
    }
  };
  std::optional<T> out;
  const auto next = [&](auto read) {
    if (!out) {
      out = attempt(read);
    }
  };
  (next(reads), ...);
  return out;
}

} // namespace eros::server::dto
