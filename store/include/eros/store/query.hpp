// SPDX-License-Identifier: MIT
#pragma once

// Statements with parameters and the rows they return, as sqlx-postgres 0.8.6 runs them: `query`,
// `query_as`, `query_scalar`, `PgRow` and `FromRow`. Parameters are sent in binary with the OID
// sqlx binds each type with, results are read in binary, and a value is read through sqlx's
// `Type::compatible` and `Decode` for the C++ type asked for.
//
// Upstream's calls translate one for one, `c` being the connection:
//
//   sqlx::query(sql).bind(a).execute(c)         query(sql).bind(a).execute(c)
//   sqlx::query_scalar::<_, Uuid>(sql)          query_scalar<core::Uuid>(sql)
//   sqlx::query_as::<_, (Uuid, String)>(sql)    query_as<std::tuple<core::Uuid, std::string>>(sql)
//   sqlx::query_as::<_, MemoryRow>(sql)         query_as<MemoryRow>(sql)
//   row.try_get::<String, _>("name")            row.get<std::string>("name")
//   q = q.bind(x)                               q = std::move(q).bind(x)
//
// A struct that derives `FromRow` gets a `from_row`, found by argument-dependent lookup, that reads
// its fields in order with a `RowReader`:
//
//   std::expected<MemoryRow, Error> from_row(const Row& row, std::type_identity<MemoryRow>) {
//     RowReader r{row};
//     return r.finish(MemoryRow{.id = r.get<core::Uuid>("id"), .content = ...});
//   }
//
// The Rust types and their C++ counterparts: `bool`, `i16`, `i32`, `i64`, `f32`, `f64`, `String`
// (`std::string`; `std::string_view` binds as `&str`), `Vec<u8>` (`std::vector<std::uint8_t>`),
// `Uuid` (`core::Uuid`), `DateTime<Utc>` (`core::Timestamp`), `NaiveDate` (`core::NaiveDate`),
// `serde_json::Value` (`core::Value`), `sqlx::types::Json<T>` (`Json<T>`), `Vec<String>`,
// `Vec<Uuid>`, and `Option` of each (`std::optional`). `std::vector<float>` binds as upstream's
// `format_vector` text.

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store {

// A Postgres type's object identifier.
using Oid = std::uint32_t;

namespace detail {

// A column's type as sqlx's `PgTypeInfo` resolves it (see `types_internal.hpp`).
struct TypeInfo;
struct ResultData;
struct QueryAccess;

// One value of a row, as sqlx's `PgValueRef`: its bytes in binary format, none for NULL.
struct ColumnValue {
  std::optional<std::string_view> bytes;
  const TypeInfo* type = nullptr;
  // How sqlx writes the index it was read by, `{index:?}`: `0`, or `"name"`.
  std::string index;
};

bool has_oid(const TypeInfo& type, Oid oid);

// sqlx's `mismatched_types::<Postgres, T>(ty)`: `rust_name` is `type_name::<T>()`, wrapped in
// `core::option::Option<...>` when `optional`, and `sql_name` is `T::type_info().name()`.
std::string mismatched_types(std::string_view rust_name, bool optional, std::string_view sql_name,
                             const TypeInfo& type);

// `Error::ColumnDecode { index, source }`.
Error column_decode(std::string index, std::string_view source);

// sqlx's `value_size_int4_checked`: a value's length is an `i32` in the protocol, and a longer one
// is refused with this text.
std::expected<void, std::string> value_size_checked(std::size_t size);

// A JSON or JSONB value's JSON text: past JSONB's version byte, 1. A JSONB value without one
// throws `std::out_of_range` and one of another version `std::logic_error`, where sqlx panics.
std::string_view json_text(std::string_view bytes, const TypeInfo& type);

// `UnexpectedNullError`'s Display text.
inline constexpr std::string_view UNEXPECTED_NULL = "unexpected null; try decoding as an `Option`";

// The default `Type::compatible`: the type `OID` alone.
template <Oid O> struct ByOid {
  static constexpr Oid OID = O;
  static bool compatible(const TypeInfo& type) { return has_oid(type, O); }
};

} // namespace detail

// sqlx's `Type<Postgres>`, `Encode` and `Decode` for `T`:
//   `OID`: the type `T` binds as, `T::type_info()`;
//   `RUST_NAME`, `SQL_NAME`: `type_name::<T>()` and `T::type_info().name()`, for the error text;
//   `compatible`: `T::compatible`, whether a column of `type` may be read as `T`;
//   `encode`: appends the binary value, or gives the encode error's text, as `Encode::encode`
//   returns `BoxDynError`; `decode`: reads one, or gives the decode error's text.
// Only the specialisations below exist.
template <class T> struct PgType {};

template <> struct PgType<bool> : detail::ByOid<16> {
  static constexpr std::string_view RUST_NAME = "bool";
  static constexpr std::string_view SQL_NAME = "BOOL";
  static std::expected<void, std::string> encode(const bool& value, std::string& out);
  static std::expected<bool, std::string> decode(std::string_view bytes,
                                                 const detail::TypeInfo& type);
};

template <> struct PgType<std::int16_t> : detail::ByOid<21> {
  static constexpr std::string_view RUST_NAME = "i16";
  static constexpr std::string_view SQL_NAME = "INT2";
  static std::expected<void, std::string> encode(const std::int16_t& value, std::string& out);
  static std::expected<std::int16_t, std::string> decode(std::string_view bytes,
                                                         const detail::TypeInfo& type);
};

template <> struct PgType<std::int32_t> : detail::ByOid<23> {
  static constexpr std::string_view RUST_NAME = "i32";
  static constexpr std::string_view SQL_NAME = "INT4";
  static std::expected<void, std::string> encode(const std::int32_t& value, std::string& out);
  static std::expected<std::int32_t, std::string> decode(std::string_view bytes,
                                                         const detail::TypeInfo& type);
};

template <> struct PgType<std::int64_t> : detail::ByOid<20> {
  static constexpr std::string_view RUST_NAME = "i64";
  static constexpr std::string_view SQL_NAME = "INT8";
  static std::expected<void, std::string> encode(const std::int64_t& value, std::string& out);
  static std::expected<std::int64_t, std::string> decode(std::string_view bytes,
                                                         const detail::TypeInfo& type);
};

template <> struct PgType<float> : detail::ByOid<700> {
  static constexpr std::string_view RUST_NAME = "f32";
  static constexpr std::string_view SQL_NAME = "FLOAT4";
  static std::expected<void, std::string> encode(const float& value, std::string& out);
  static std::expected<float, std::string> decode(std::string_view bytes,
                                                  const detail::TypeInfo& type);
};

template <> struct PgType<double> : detail::ByOid<701> {
  static constexpr std::string_view RUST_NAME = "f64";
  static constexpr std::string_view SQL_NAME = "FLOAT8";
  static std::expected<void, std::string> encode(const double& value, std::string& out);
  static std::expected<double, std::string> decode(std::string_view bytes,
                                                   const detail::TypeInfo& type);
};

template <> struct PgType<std::string> {
  static constexpr Oid OID = 25;
  static constexpr std::string_view RUST_NAME = "alloc::string::String";
  static constexpr std::string_view SQL_NAME = "TEXT";
  // TEXT, NAME, BPCHAR, VARCHAR, UNKNOWN, and a type named `citext`.
  static bool compatible(const detail::TypeInfo& type);
  static std::expected<void, std::string> encode(const std::string& value, std::string& out);
  static std::expected<std::string, std::string> decode(std::string_view bytes,
                                                        const detail::TypeInfo& type);
};

template <> struct PgType<std::vector<std::uint8_t>> : detail::ByOid<17> {
  static constexpr std::string_view RUST_NAME = "alloc::vec::Vec<u8>";
  static constexpr std::string_view SQL_NAME = "BYTEA";
  static std::expected<void, std::string> encode(const std::vector<std::uint8_t>& value,
                                                 std::string& out);
  static std::expected<std::vector<std::uint8_t>, std::string> decode(std::string_view bytes,
                                                                      const detail::TypeInfo& type);
};

template <> struct PgType<core::Uuid> : detail::ByOid<2950> {
  static constexpr std::string_view RUST_NAME = "uuid::Uuid";
  static constexpr std::string_view SQL_NAME = "UUID";
  static std::expected<void, std::string> encode(const core::Uuid& value, std::string& out);
  static std::expected<core::Uuid, std::string> decode(std::string_view bytes,
                                                       const detail::TypeInfo& type);
};

template <> struct PgType<core::Timestamp> : detail::ByOid<1184> {
  static constexpr std::string_view RUST_NAME =
      "chrono::datetime::DateTime<chrono::offset::utc::Utc>";
  static constexpr std::string_view SQL_NAME = "TIMESTAMPTZ";
  // Microseconds since 2000-01-01, cut toward that instant. Decoding an instant outside chrono's
  // range throws `std::logic_error`, where chrono panics.
  static std::expected<void, std::string> encode(const core::Timestamp& value, std::string& out);
  static std::expected<core::Timestamp, std::string> decode(std::string_view bytes,
                                                            const detail::TypeInfo& type);
};

template <> struct PgType<core::NaiveDate> : detail::ByOid<1082> {
  static constexpr std::string_view RUST_NAME = "chrono::naive::date::NaiveDate";
  static constexpr std::string_view SQL_NAME = "DATE";
  // Days since 2000-01-01, an `i32`. Decoding a date outside chrono's range, `infinity` included,
  // throws `std::logic_error`, where chrono panics.
  static std::expected<void, std::string> encode(const core::NaiveDate& value, std::string& out);
  static std::expected<core::NaiveDate, std::string> decode(std::string_view bytes,
                                                            const detail::TypeInfo& type);
};

template <> struct PgType<core::Value> {
  static constexpr Oid OID = 3802;
  static constexpr std::string_view RUST_NAME = "serde_json::value::Value";
  static constexpr std::string_view SQL_NAME = "JSONB";
  // JSON and JSONB.
  static bool compatible(const detail::TypeInfo& type);
  // JSONB's version byte, 1, then the text.
  static std::expected<void, std::string> encode(const core::Value& value, std::string& out);
  static std::expected<core::Value, std::string> decode(std::string_view bytes,
                                                        const detail::TypeInfo& type);
};

template <> struct PgType<std::vector<std::string>> {
  static constexpr Oid OID = 1009;
  static constexpr std::string_view RUST_NAME = "alloc::vec::Vec<alloc::string::String>";
  static constexpr std::string_view SQL_NAME = "TEXT[]";
  // An array whose element `PgType<std::string>` is compatible with.
  static bool compatible(const detail::TypeInfo& type);
  static std::expected<void, std::string> encode(const std::vector<std::string>& value,
                                                 std::string& out);
  static std::expected<std::vector<std::string>, std::string> decode(std::string_view bytes,
                                                                     const detail::TypeInfo& type);
};

template <> struct PgType<std::vector<core::Uuid>> : detail::ByOid<2951> {
  static constexpr std::string_view RUST_NAME = "alloc::vec::Vec<uuid::Uuid>";
  static constexpr std::string_view SQL_NAME = "UUID[]";
  static std::expected<void, std::string> encode(const std::vector<core::Uuid>& value,
                                                 std::string& out);
  static std::expected<std::vector<core::Uuid>, std::string> decode(std::string_view bytes,
                                                                    const detail::TypeInfo& type);
};

// Upstream's `format_vector(&v)`, bound as a `String` for a `$n::vector` cast: pgvector's text,
// `[`, each float in Rust's `Display` (`core::f32_display`), `,` between them, `]`. Upstream binds
// no `Vec<f32>` itself, which sqlx would send as `FLOAT4[]`, and reads no vector column, so this
// type binds only.
template <> struct PgType<std::vector<float>> {
  static constexpr Oid OID = 25;
  static std::expected<void, std::string> encode(const std::vector<float>& value, std::string& out);
};

// `sqlx::types::Json<T>`: `T` as JSON, through serde's derived `Serialize` and `Deserialize`.
template <class T> struct Json {
  T _0;

  bool operator==(const Json&) const = default;
};

// What `Json<T>` asks of `T`, specialised for each `T`:
//   `RUST_NAME`: `type_name::<T>()`, for the error text;
//   `static void write(core::json::StructWriter&, const T&)`: serde's derived `Serialize`;
//   `static T read(core::json::JsonReader&)`: serde's derived `Deserialize`.
template <class T> struct JsonCodec {};

namespace detail {

// `type_name::<Json<T>>()`, its characters joined at compile time.
template <class T>
inline constexpr auto JSON_RUST_NAME = [] {
  constexpr std::string_view prefix = "sqlx_core::types::json::Json<";
  constexpr std::string_view inner = JsonCodec<T>::RUST_NAME;
  std::array<char, prefix.size() + inner.size() + 1> name{};
  std::ranges::copy(prefix, name.begin());
  std::ranges::copy(inner, name.begin() + static_cast<std::ptrdiff_t>(prefix.size()));
  name.back() = '>';
  return name;
}();

} // namespace detail

// `Json<T>` binds as JSONB: the version byte 1, then `serde_json::to_writer`'s text of `T`, its
// fields in declaration order. It reads JSON and JSONB with `serde_json::from_slice::<T>`, whose
// error is the decode error.
template <class T> struct PgType<Json<T>> {
  static constexpr Oid OID = 3802;
  static constexpr std::string_view RUST_NAME =
      std::string_view(detail::JSON_RUST_NAME<T>.data(), detail::JSON_RUST_NAME<T>.size());
  static constexpr std::string_view SQL_NAME = "JSONB";
  static bool compatible(const detail::TypeInfo& type) {
    return detail::has_oid(type, 114) || detail::has_oid(type, OID);
  }
  static std::expected<void, std::string> encode(const Json<T>& value, std::string& out) {
    core::json::StructWriter writer;
    JsonCodec<T>::write(writer, value._0);
    out.push_back('\1');
    out += std::move(writer).text();
    return {};
  }
  static std::expected<Json<T>, std::string> decode(std::string_view bytes,
                                                    const detail::TypeInfo& type) {
    // sqlx asks for serde_json's `raw_value` feature, so the store's reads have its key rule.
    auto value = core::json::from_slice(detail::json_text(bytes, type), &JsonCodec<T>::read,
                                        core::json::JsonReader::Options{.raw_value_key = true});
    if (!value) {
      return std::unexpected(to_string(value.error()));
    }
    return Json<T>{std::move(*value)};
  }
};

// A type `PgType` covers.
template <class T>
concept SqlType = requires(const T& value, std::string& out) {
  PgType<T>::OID;
  { PgType<T>::encode(value, out) } -> std::same_as<std::expected<void, std::string>>;
};

namespace detail {

template <class T> struct IsOptional : std::false_type {};
template <class T> struct IsOptional<std::optional<T>> : std::true_type {};

template <class T> std::expected<T, Error> decode_value(const ColumnValue& value, bool optional) {
  if (value.bytes && !PgType<T>::compatible(*value.type)) {
    return std::unexpected(
        column_decode(value.index, mismatched_types(PgType<T>::RUST_NAME, optional,
                                                    PgType<T>::SQL_NAME, *value.type)));
  }
  if (!value.bytes) {
    return std::unexpected(column_decode(value.index, UNEXPECTED_NULL));
  }
  auto decoded = PgType<T>::decode(*value.bytes, *value.type);
  if (!decoded) {
    return std::unexpected(column_decode(value.index, decoded.error()));
  }
  return std::move(*decoded);
}

// `Row::try_get`'s check and decode: a NULL is not checked against the type, and is none for an
// `Option`.
template <class T> std::expected<T, Error> decode_column(const ColumnValue& value) {
  if constexpr (IsOptional<T>::value) {
    using Inner = T::value_type;
    if (!value.bytes) {
      return T{};
    }
    auto inner = decode_value<Inner>(value, true);
    if (!inner) {
      return std::unexpected(std::move(inner.error()));
    }
    return T{std::move(*inner)};
  } else {
    return decode_value<T>(value, false);
  }
}

} // namespace detail

// A type a column can be read as: a `SqlType`, or an optional one.
template <class T>
concept Decodable = SqlType<T> || (detail::IsOptional<T>::value && SqlType<typename T::value_type>);

// One row of a result, as `PgRow`. A row keeps its result alive; copies share it.
class Row {
public:
  // No row: nothing may be read from it. Asio's `co_spawn` needs a result it can
  // default-construct.
  Row() = default;

  // `row.try_get::<T, _>(index)`.
  template <Decodable T> [[nodiscard]] std::expected<T, Error> get(std::size_t index) const {
    auto value = value_at(index);
    if (!value) {
      return std::unexpected(std::move(value.error()));
    }
    return detail::decode_column<T>(*value);
  }

  // `row.try_get::<T, _>(column)`: the column of that name, exactly as written. Of two columns
  // with one name, the last, as sqlx's map from names finds it.
  template <Decodable T> [[nodiscard]] std::expected<T, Error> get(std::string_view column) const {
    auto value = value_named(column);
    if (!value) {
      return std::unexpected(std::move(value.error()));
    }
    return detail::decode_column<T>(*value);
  }

private:
  friend struct detail::QueryAccess;
  Row(std::shared_ptr<const detail::ResultData> data, int row);

  [[nodiscard]] std::expected<detail::ColumnValue, Error> value_at(std::size_t index) const;
  [[nodiscard]] std::expected<detail::ColumnValue, Error>
  value_named(std::string_view column) const;

  std::shared_ptr<const detail::ResultData> data_;
  int row_ = 0;
};

// What `fetch_all` returns: `Vec<PgRow>`.
using QueryResult = std::vector<Row>;

class Query;

namespace detail {

// The operations `Query` hands itself to; each owns the query, and the connection must outlive it.
boost::asio::awaitable<std::expected<QueryResult, Error>> fetch_all(Query query,
                                                                    Connection* connection);
boost::asio::awaitable<std::expected<Row, Error>> fetch_one(Query query, Connection* connection);
boost::asio::awaitable<std::expected<std::optional<Row>, Error>>
fetch_optional(Query query, Connection* connection);
boost::asio::awaitable<std::expected<std::uint64_t, Error>> execute(Query query,
                                                                    Connection* connection);

} // namespace detail

// `sqlx::query(sql)` with its arguments. Bound values are encoded at once; the statement runs
// with `PQsendQueryParams`, as an unnamed statement. Text that holds a NUL is refused, as the
// server refuses sqlx's `Parse` of it, and nothing runs.
class Query {
public:
  explicit Query(std::string sql) : sql_(std::move(sql)) {}
  Query(Query&&) noexcept = default;
  // Safe when `other` is this query, so that Rust's `q = q.bind(x)` is `q = std::move(q).bind(x)`.
  Query& operator=(Query&& other) noexcept;
  Query(const Query&) = delete;
  Query& operator=(const Query&) = delete;
  ~Query() = default;

  // `.bind(value)`. A value that fails to encode, as one longer than the protocol's `i32` length
  // does, is not bound: the query keeps the failure, binds nothing more, and fails with it, as an
  // `Encode` error, before anything is sent.
  template <SqlType T> Query&& bind(const T& value) && {
    if (encode_error_) {
      return std::move(*this);
    }
    const std::size_t start = values_.size();
    auto encoded = PgType<T>::encode(value, values_);
    if (encoded) {
      encoded = detail::value_size_checked(values_.size() - start);
    }
    if (!encoded) {
      values_.resize(start);
      encode_failed(encoded.error());
      return std::move(*this);
    }
    push(PgType<T>::OID, values_.size() - start);
    return std::move(*this);
  }

  // `.bind(Option<T>)`: NULL of `T`'s type when absent.
  template <SqlType T> Query&& bind(const std::optional<T>& value) && {
    if (!value) {
      return std::move(*this).template bind<T>(std::nullopt);
    }
    return std::move(*this).bind(*value);
  }

  // `.bind(None::<T>)`.
  template <SqlType T> Query&& bind(std::nullopt_t /*none*/) && {
    push_null(PgType<T>::OID);
    return std::move(*this);
  }

  // `.bind(&str)`: TEXT.
  Query&& bind(std::string_view value) && { return std::move(*this).bind(std::string(value)); }

  // The caller owns the connection for the whole await, as sqlx's `&mut PgConnection`; the
  // returned operation owns the query.

  // `.fetch_all(conn)`.
  boost::asio::awaitable<std::expected<QueryResult, Error>> fetch_all(Connection& connection) && {
    return detail::fetch_all(std::move(*this), &connection);
  }
  // `.fetch_one(conn)`: `RowNotFound` without a row. As sqlx 0.8.6's `fetch_optional`, every row is
  // read and only the first is kept; an error after it, such as a later row's, is the answer.
  boost::asio::awaitable<std::expected<Row, Error>> fetch_one(Connection& connection) && {
    return detail::fetch_one(std::move(*this), &connection);
  }
  // `.fetch_optional(conn)`: as `fetch_one`, with no row for none.
  boost::asio::awaitable<std::expected<std::optional<Row>, Error>>
  fetch_optional(Connection& connection) && {
    return detail::fetch_optional(std::move(*this), &connection);
  }
  // `.execute(conn)`: `rows_affected`, the number the command tag ends with, else 0.
  boost::asio::awaitable<std::expected<std::uint64_t, Error>> execute(Connection& connection) && {
    return detail::execute(std::move(*this), &connection);
  }

private:
  friend struct detail::QueryAccess;
  void push(Oid oid, std::size_t length);
  void push_null(Oid oid);
  // sqlx's `Encoding argument ${n} failed: {error}` for the argument about to be bound.
  void encode_failed(std::string_view error);

  std::string sql_;
  std::vector<Oid> types_;
  // Each value's length, -1 for NULL; the values themselves follow one another in `values_`.
  std::vector<int> lengths_;
  std::string values_;
  // The first value that failed to encode, as sqlx's arguments hold it.
  std::optional<std::string> encode_error_;
};

// `sqlx::query(sql)`.
inline Query query(std::string sql) { return Query(std::move(sql)); }

// Reads columns one after another, as `#[derive(FromRow)]` and sqlx's `FromRow` for a tuple do:
// the first failure is kept, and every read after it gives `T{}` without touching the row, as the
// derived code stops at its first `?`. The reads must be sequenced, as the fields of a braced
// initialiser are.
class RowReader {
public:
  explicit RowReader(const Row& row) : row_(&row) {}

  // `row.try_get(index)`.
  template <Decodable T> T get(std::size_t index) {
    return error_ ? T{} : take(row_->get<T>(index));
  }

  // `row.try_get("column")`.
  template <Decodable T> T get(std::string_view column) {
    return error_ ? T{} : take(row_->get<T>(column));
  }

  // A field with `#[sqlx(default)]`: a missing column reads as `T{}`.
  template <Decodable T> T get_or_default(std::string_view column) {
    if (error_) {
      return T{};
    }
    auto value = row_->get<T>(column);
    if (!value && value.error().kind == ErrorKind::ColumnNotFound) {
      return T{};
    }
    return take(std::move(value));
  }

  // A field with `#[sqlx(flatten)]`: a struct read from the same row.
  template <class T> T flatten();

  // `value`, or the first failure.
  template <class T> [[nodiscard]] std::expected<T, Error> finish(T value) const {
    if (error_) {
      return std::unexpected(*error_);
    }
    return value;
  }

private:
  template <class T> T take(std::expected<T, Error> value) {
    if (!value) {
      error_ = std::move(value.error());
      return T{};
    }
    return std::move(*value);
  }

  const Row* row_;
  std::optional<Error> error_;
};

namespace detail {

template <class T> struct IsTuple : std::false_type {};
template <class... T> struct IsTuple<std::tuple<T...>> : std::true_type {};

template <class... T, std::size_t... I>
std::expected<std::tuple<T...>, Error> tuple_from_row(const Row& row,
                                                      std::index_sequence<I...> /*indices*/) {
  RowReader reader{row};
  return reader.finish(std::tuple<T...>{reader.get<T>(I)...});
}

// `T::from_row(row)`: a tuple by position, anything else through its own `from_row`.
template <class T> std::expected<T, Error> read_row(const Row& row) {
  if constexpr (IsTuple<T>::value) {
    return [&row]<class... E>(std::type_identity<std::tuple<E...>> /*type*/) {
      return tuple_from_row<E...>(row, std::index_sequence_for<E...>{});
    }(std::type_identity<T>{});
  } else {
    return from_row(row, std::type_identity<T>{});
  }
}

// How `query_as` and `query_scalar` read a row.
template <class T> struct ReadRow {
  static std::expected<T, Error> read(const Row& row) { return read_row<T>(row); }
};
template <class T> struct ReadScalar {
  static std::expected<T, Error> read(const Row& row) { return row.get<T>(0); }
};

template <class T, class Read>
boost::asio::awaitable<std::expected<std::vector<T>, Error>>
read_all(boost::asio::awaitable<std::expected<QueryResult, Error>> fetching) {
  // clang-tidy's analyzer follows a caller into this coroutine without modelling its frame, and
  // reads the first await of an awaitable as a call through an uninitialised pointer. Awaiting
  // the executor first, which completes at once, keeps it from that path.
  co_await boost::asio::this_coro::executor;
  auto rows = co_await std::move(fetching);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<T> values;
  values.reserve(rows->size());
  for (const Row& row : *rows) {
    auto value = Read::read(row);
    if (!value) {
      co_return std::unexpected(std::move(value.error()));
    }
    values.push_back(std::move(*value));
  }
  co_return values;
}

template <class T, class Read>
boost::asio::awaitable<std::expected<T, Error>>
read_one(boost::asio::awaitable<std::expected<Row, Error>> fetching) {
  // clang-tidy's analyzer follows a caller into this coroutine without modelling its frame, and
  // reads the first await of an awaitable as a call through an uninitialised pointer. Awaiting
  // the executor first, which completes at once, keeps it from that path.
  co_await boost::asio::this_coro::executor;
  auto row = co_await std::move(fetching);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  co_return Read::read(*row);
}

template <class T, class Read>
boost::asio::awaitable<std::expected<std::optional<T>, Error>>
read_optional(boost::asio::awaitable<std::expected<std::optional<Row>, Error>> fetching) {
  // clang-tidy's analyzer follows a caller into this coroutine without modelling its frame, and
  // reads the first await of an awaitable as a call through an uninitialised pointer. Awaiting
  // the executor first, which completes at once, keeps it from that path.
  co_await boost::asio::this_coro::executor;
  auto row = co_await std::move(fetching);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<T>{};
  }
  auto value = Read::read(**row);
  if (!value) {
    co_return std::unexpected(std::move(value.error()));
  }
  co_return std::optional<T>{std::move(*value)};
}

} // namespace detail

template <class T> T RowReader::flatten() {
  return error_ ? T{} : take(detail::read_row<T>(*row_));
}

// A query whose rows are read as `T` by `Read`: `query_as` and `query_scalar`.
template <class T, class Read> class TypedQuery {
public:
  explicit TypedQuery(std::string sql) : query_(std::move(sql)) {}

  // `.bind(value)`, as `Query::bind`.
  template <class V>
    requires requires(Query q, const V& v) { std::move(q).bind(v); }
  TypedQuery&& bind(const V& value) && {
    std::move(query_).bind(value);
    return std::move(*this);
  }

  // `.bind(None::<V>)`.
  template <SqlType V> TypedQuery&& bind(std::nullopt_t none) && {
    std::move(query_).template bind<V>(none);
    return std::move(*this);
  }

  boost::asio::awaitable<std::expected<std::vector<T>, Error>>
  fetch_all(Connection& connection) && {
    return detail::read_all<T, Read>(std::move(query_).fetch_all(connection));
  }
  boost::asio::awaitable<std::expected<T, Error>> fetch_one(Connection& connection) && {
    return detail::read_one<T, Read>(std::move(query_).fetch_one(connection));
  }
  boost::asio::awaitable<std::expected<std::optional<T>, Error>>
  fetch_optional(Connection& connection) && {
    return detail::read_optional<T, Read>(std::move(query_).fetch_optional(connection));
  }

private:
  Query query_;
};

// `sqlx::query_as::<_, T>(sql)`: each row read as `T`, a `std::tuple` by position or a type with a
// `from_row(const Row&, std::type_identity<T>)` found by argument-dependent lookup.
template <class T> using QueryAs = TypedQuery<T, detail::ReadRow<T>>;
template <class T> QueryAs<T> query_as(std::string sql) { return QueryAs<T>(std::move(sql)); }

// `sqlx::query_scalar::<_, T>(sql)`: the first column of each row, read as `T`.
template <Decodable T> using QueryScalar = TypedQuery<T, detail::ReadScalar<T>>;
template <Decodable T> QueryScalar<T> query_scalar(std::string sql) {
  return QueryScalar<T>(std::move(sql));
}

} // namespace eros::store
