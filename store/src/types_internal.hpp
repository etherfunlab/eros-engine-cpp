// SPDX-License-Identifier: MIT
#pragma once

// The types of a result's columns as sqlx-postgres 0.8.6 resolves them, and Rust's text for a
// string written with `{:?}`.

#include "eros/store/query.hpp"

#include <memory>
#include <string>
#include <string_view>

namespace eros::store::detail {

// `PgTypeInfo`, as far as decoding reads it.
struct TypeInfo {
  Oid oid = 0;
  // `TypeInfo::name()`: the display name of a type sqlx knows by its OID (`INT8`, `TEXT[]`), else
  // the catalogue's `oid::regtype::text`.
  std::string name;
  // The element type of an array: `PgTypeKind::Array`. Null for every other kind.
  std::shared_ptr<const TypeInfo> element;
};

// `PgTypeInfo::try_from_oid`: a type sqlx knows without asking the server; null for any other.
std::shared_ptr<const TypeInfo> builtin_type(Oid oid);

// `format!("{text:?}")` for a `str`.
std::string debug_str(std::string_view text);

} // namespace eros::store::detail
