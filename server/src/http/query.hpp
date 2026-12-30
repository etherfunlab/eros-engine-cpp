// SPDX-License-Identifier: MIT
#pragma once

// axum 0.8.9's `Query<T>` extractor for a struct whose fields are all `Option`: serde_urlencoded
// 0.7.1 over the request's query, under serde_path_to_error.
//
//     struct HistoryQuery {
//       std::optional<std::int64_t> limit;
//       std::optional<std::int64_t> offset;
//     };
//     auto query = read_query(request, query_field("limit", &HistoryQuery::limit),
//                             query_field("offset", &HistoryQuery::offset));

#include "http/rejection.hpp"
#include "http/router.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace eros::server::http {

// form_urlencoded's `parse` over the query of a request target (what follows its first `?`, up to a
// `#`): the pieces between `&`s that are not empty, each split at its first `=`, `+` a space, then
// percent-decoded, bytes that are not UTF-8 replaced by U+FFFD.
std::vector<std::pair<std::string, std::string>> query_pairs(std::string_view target);

// One value as serde reads it into the field's type; the error's text where it refuses.
std::optional<std::string> read_query_value(std::string_view text, std::optional<std::string>& out);
std::optional<std::string> read_query_value(std::string_view text,
                                            std::optional<std::int64_t>& out);
std::optional<std::string> read_query_value(std::string_view text,
                                            std::optional<std::uint64_t>& out);
std::optional<std::string> read_query_value(std::string_view text, std::optional<core::Uuid>& out);
std::optional<std::string> read_query_value(std::string_view text,
                                            std::optional<core::Timestamp>& out);

// A field of the struct `T`: its name in the query, and its member.
template <class T, class V> struct QueryField {
  std::string_view name;
  std::optional<V> T::* member;
};
template <class T, class V>
QueryField<T, V> query_field(std::string_view name, std::optional<V> T::* member) {
  return {.name = name, .member = member};
}

// `Query::<T>::from_request_parts`: the first key, in the query's order, that repeats a field or
// holds a value its type refuses is the rejection. Keys that name no field are passed over.
template <class T, class... V>
std::expected<T, Rejection> read_query(const Request& request, QueryField<T, V>... fields) {
  T out{};
  std::optional<Rejection> refused;
  for (const auto& [key, value] : query_pairs(request.head.target())) {
    const auto take = [&](const auto& field) {
      if (key != field.name) {
        return false;
      }
      auto& slot = out.*field.member;
      if (slot) {
        refused = query_rejection("", "duplicate field `" + key + "`");
      } else if (const auto error = read_query_value(value, slot)) {
        refused = query_rejection(key, *error);
      }
      return true;
    };
    std::ignore = (take(fields) || ...);
    if (refused) {
      return std::unexpected(std::move(*refused));
    }
  }
  return out;
}

} // namespace eros::server::http
