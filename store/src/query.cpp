// SPDX-License-Identifier: MIT
// sqlx-postgres 0.8.6's `PgConnection::run` for a query with arguments, over libpq: the statement
// is parsed, bound with binary arguments and executed in one round trip, its rows come back in
// binary, and the type of each column is resolved as `handle_row_description` resolves it.

#include "eros/store/query.hpp"

#include "connection_internal.hpp"
#include "eros/core/debug_str.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "types_internal.hpp"

#include <boost/asio/awaitable.hpp>

#include <libpq-fe.h>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eros::store {

namespace asio = boost::asio;

namespace detail {

struct ResultData {
  Result result;
  // `PgStatementMetadata::columns`, the type of each.
  std::vector<std::shared_ptr<const TypeInfo>> columns;
  // `column_names`: each name to its column, a later column replacing an earlier one of the name.
  std::unordered_map<std::string, std::size_t> names;
};

// What a statement gave back: its rows, and the number its command tag ends with.
struct Outcome {
  std::shared_ptr<const ResultData> data;
  std::uint64_t rows_affected = 0;
};

struct QueryAccess {
  // `first_row_only`: the rows come one result each, in libpq's single-row mode, and only the
  // first is kept; the rest are read and let go as they arrive.
  static asio::awaitable<std::expected<Outcome, Error>> run(Query query, Connection* connection,
                                                            bool first_row_only = false);

  static Row row(const std::shared_ptr<const ResultData>& data, int row) { return {data, row}; }

  // `.bind(oid)` with sqlx's `Oid`: OID, a big-endian `u32`.
  static void bind_oid(Query& query, Oid oid) {
    constexpr Oid OID = 26;
    for (int shift = 24; shift >= 0; shift -= 8) {
      query.values_.push_back(static_cast<char>((oid >> static_cast<unsigned>(shift)) & 0xFFU));
    }
    query.push(OID, 4);
  }
};

} // namespace detail

namespace {

using detail::ConnectionAccess;
using detail::ConnectionState;
using detail::Outcome;
using detail::QueryAccess;
using detail::ResultData;
using detail::TypeInfo;

// The protocol counts parameters in a `u16`.
constexpr std::size_t MAX_PARAMETERS = 65535;

// `CommandComplete::rows_affected`: the digits after the tag's last space, else 0.
std::uint64_t rows_affected(std::string_view tag) {
  const auto space = tag.rfind(' ');
  if (space == std::string_view::npos) {
    return 0;
  }
  const std::string_view word = tag.substr(space + 1);
  std::uint64_t value = 0;
  const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
  return error == std::errc{} ? value : 0;
}

// One byte of a `"char"` column, or the big-endian `u32` of an OID column, of row 0.
char char_at(const PGresult* result, int column) { return *PQgetvalue(result, 0, column); }

Oid oid_at(const PGresult* result, int column) {
  const auto* bytes = reinterpret_cast<const unsigned char*>(PQgetvalue(result, 0, column));
  Oid value = 0;
  for (int i = 0; i < 4; ++i) {
    value = (value << 8U) | bytes[i];
  }
  return value;
}

// `maybe_fetch_type_info_by_oid(oid, true)`: a type sqlx knows, else one this connection has
// looked up, else `fetch_type_by_oid`, whose answer is kept.
asio::awaitable<std::expected<std::shared_ptr<const TypeInfo>, Error>>
resolve(Connection* connection, Oid oid) {
  if (auto known = detail::builtin_type(oid)) {
    co_return known;
  }
  ConnectionState* state = ConnectionAccess::state(*connection);
  if (const auto cached = state->types.find(oid); cached != state->types.end()) {
    co_return cached->second;
  }
  Query lookup("SELECT oid::regtype::text, typtype, typcategory, typrelid, typelem, typbasetype "
               "FROM pg_catalog.pg_type WHERE oid = $1");
  QueryAccess::bind_oid(lookup, oid);
  auto found = co_await QueryAccess::run(std::move(lookup), connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  const PGresult* result = found->data->result.get();
  if (PQntuples(result) == 0) {
    co_return std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  }
  auto type = std::make_shared<TypeInfo>();
  type->oid = oid;
  type->name = PQgetvalue(result, 0, 0);
  const char typ_type = char_at(result, 1);
  const char category = char_at(result, 2);
  if (typ_type == 'd') {
    // `fetch_domain_by_oid`: the base type is resolved, and its kind is the domain's own.
    auto base = co_await resolve(connection, oid_at(result, 5));
    if (!base) {
      co_return std::unexpected(std::move(base.error()));
    }
  } else if (typ_type == 'b' && category == 'A') {
    auto element = co_await resolve(connection, oid_at(result, 4));
    if (!element) {
      co_return std::unexpected(std::move(element.error()));
    }
    type->element = std::move(*element);
  }
  state->types.insert_or_assign(oid, type);
  co_return type;
}

// The server's refusal of sqlx's `Parse` for `sql` holding a NUL. It reads the query up to the NUL,
// then a parameter count and that many type OIDs from the bytes after it: the rest of the text, its
// terminator, and sqlx's own count and OIDs. Bytes that happen to hold a count and exactly that
// many OIDs would pass, and the server would parse the text before the NUL; the port refuses
// those too.
std::string_view parse_refusal(std::string_view sql, std::size_t parameters) {
  std::string after(sql.substr(sql.find('\0') + 1));
  after.push_back('\0');
  after.push_back(static_cast<char>(parameters >> 8U));
  after.push_back(static_cast<char>(parameters & 0xFFU));
  const std::size_t read = (static_cast<std::size_t>(static_cast<unsigned char>(after[0])) << 8U) |
                           static_cast<unsigned char>(after[1]);
  const std::size_t left = after.size() - 2 + (4 * parameters);
  return 4 * read > left ? "insufficient data left in message" : "invalid message format";
}

std::vector<Row> rows_of(const std::shared_ptr<const ResultData>& data) {
  const int count = PQntuples(data->result.get());
  std::vector<Row> rows;
  rows.reserve(static_cast<std::size_t>(count));
  for (int row = 0; row < count; ++row) {
    rows.push_back(QueryAccess::row(data, row));
  }
  return rows;
}

} // namespace

namespace detail {

asio::awaitable<std::expected<Outcome, Error>> QueryAccess::run(Query query, Connection* connection,
                                                                bool first_row_only) {
  ConnectionState* state = ConnectionAccess::state(*connection);
  // `fetch_many`'s `take_arguments().map_err(Error::Encode)`, before `run` checks anything.
  if (query.encode_error_) {
    co_return std::unexpected(Error{.kind = ErrorKind::Encode, .message = *query.encode_error_});
  }
  const std::size_t count = query.types_.size();
  if (count > MAX_PARAMETERS) {
    co_return std::unexpected(too_many_arguments(count));
  }
  if (query.sql_.contains('\0')) {
    co_return std::unexpected(
        co_await refuse_nul(connection, std::string(parse_refusal(query.sql_, count))));
  }
  std::vector<const char*> values(count);
  std::size_t offset = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const int length = query.lengths_[i];
    if (length >= 0) {
      values[i] = query.values_.data() + offset;
      offset += static_cast<std::size_t>(length);
    }
  }
  const std::vector<int> formats(count, 1);
  if (PQsendQueryParams(state->conn, query.sql_.c_str(), static_cast<int>(count),
                        query.types_.data(), values.data(), query.lengths_.data(), formats.data(),
                        1) == 0) {
    state->dirty = true;
    co_return std::unexpected(libpq_error(PQerrorMessage(state->conn)));
  }
  // Set before any result is read, it holds for this statement only.
  if (first_row_only && PQsetSingleRowMode(state->conn) == 0) {
    state->dirty = true;
    co_return std::unexpected(libpq_error(PQerrorMessage(state->conn)));
  }
  if (auto failed = co_await flush(state)) {
    co_return std::unexpected(std::move(*failed));
  }
  // Every result is read, so that none is left for the next user; the first error is the answer.
  // In single-row mode the first row's result is the answer, and the zero-row result that ends a
  // statement is the answer only when no row came before it.
  std::optional<Error> first_error;
  Result answer;
  while (true) {
    auto result = co_await next_result(state);
    if (!result) {
      co_return std::unexpected(first_error ? std::move(*first_error) : std::move(result.error()));
    }
    if (!*result) {
      break;
    }
    const ExecStatusType status = PQresultStatus(result->get());
    if (status == PGRES_COPY_IN || status == PGRES_COPY_OUT || status == PGRES_COPY_BOTH) {
      // sqlx has no answer to a `COPY`, and the connection is left in it.
      state->dirty = true;
      co_return std::unexpected(unexpected_copy(status));
    }
    if (status == PGRES_FATAL_ERROR) {
      if (!first_error) {
        first_error = result_error(result->get());
      }
    } else if (!answer) {
      answer = std::move(*result);
    }
  }
  if (first_error) {
    co_return std::unexpected(std::move(*first_error));
  }
  auto data = std::make_shared<ResultData>();
  const int columns = PQnfields(answer.get());
  for (int column = 0; column < columns; ++column) {
    auto type = co_await resolve(connection, PQftype(answer.get(), column));
    if (!type) {
      co_return std::unexpected(std::move(type.error()));
    }
    data->columns.push_back(std::move(*type));
    data->names.insert_or_assign(PQfname(answer.get(), column), static_cast<std::size_t>(column));
  }
  const std::uint64_t affected = rows_affected(PQcmdStatus(answer.get()));
  data->result = std::move(answer);
  co_return Outcome{.data = std::move(data), .rows_affected = affected};
}

asio::awaitable<std::expected<QueryResult, Error>> fetch_all(Query query, Connection* connection) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto outcome = co_await QueryAccess::run(std::move(query), connection);
  if (!outcome) {
    co_return std::unexpected(std::move(outcome.error()));
  }
  co_return rows_of(outcome->data);
}

asio::awaitable<std::expected<std::optional<Row>, Error>> fetch_optional(Query query,
                                                                         Connection* connection) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto outcome = co_await QueryAccess::run(std::move(query), connection, true);
  if (!outcome) {
    co_return std::unexpected(std::move(outcome.error()));
  }
  if (PQntuples(outcome->data->result.get()) == 0) {
    co_return std::optional<Row>{};
  }
  co_return std::optional<Row>{QueryAccess::row(outcome->data, 0)};
}

asio::awaitable<std::expected<Row, Error>> fetch_one(Query query, Connection* connection) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto outcome = co_await QueryAccess::run(std::move(query), connection, true);
  if (!outcome) {
    co_return std::unexpected(std::move(outcome.error()));
  }
  if (PQntuples(outcome->data->result.get()) == 0) {
    co_return std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  }
  co_return QueryAccess::row(outcome->data, 0);
}

asio::awaitable<std::expected<std::uint64_t, Error>> execute(Query query, Connection* connection) {
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto outcome = co_await QueryAccess::run(std::move(query), connection);
  if (!outcome) {
    co_return std::unexpected(std::move(outcome.error()));
  }
  co_return outcome->rows_affected;
}

} // namespace detail

Row::Row(std::shared_ptr<const detail::ResultData> data, int row)
    : data_(std::move(data)), row_(row) {}

namespace {

detail::ColumnValue column_value(const ResultData& data, int row, std::size_t index,
                                 std::string label) {
  const PGresult* result = data.result.get();
  const int column = static_cast<int>(index);
  std::optional<std::string_view> bytes;
  if (PQgetisnull(result, row, column) == 0) {
    bytes = std::string_view(PQgetvalue(result, row, column),
                             static_cast<std::size_t>(PQgetlength(result, row, column)));
  }
  return detail::ColumnValue{
      .bytes = bytes,
      .type = data.columns[index].get(),
      .index = std::move(label),
  };
}

} // namespace

std::expected<detail::ColumnValue, Error> Row::value_at(std::size_t index) const {
  const std::size_t len = data_->columns.size();
  if (index >= len) {
    return std::unexpected(Error{
        .kind = ErrorKind::ColumnIndexOutOfBounds,
        .message =
            "the len is " + std::to_string(len) + ", but the index is " + std::to_string(index),
    });
  }
  return column_value(*data_, row_, index, std::to_string(index));
}

std::expected<detail::ColumnValue, Error> Row::value_named(std::string_view column) const {
  const auto found = data_->names.find(std::string(column));
  if (found == data_->names.end()) {
    return std::unexpected(
        Error{.kind = ErrorKind::ColumnNotFound, .message = std::string(column)});
  }
  return column_value(*data_, row_, found->second, core::json::debug_str(column));
}

Query& Query::operator=(Query&& other) noexcept {
  if (this != &other) {
    sql_ = std::move(other.sql_);
    types_ = std::move(other.types_);
    lengths_ = std::move(other.lengths_);
    values_ = std::move(other.values_);
    encode_error_ = std::move(other.encode_error_);
  }
  return *this;
}

void Query::push(Oid oid, std::size_t length) {
  types_.push_back(oid);
  lengths_.push_back(static_cast<int>(length));
}

void Query::encode_failed(std::string_view error) {
  encode_error_ = std::format("Encoding argument ${} failed: {}", types_.size() + 1, error);
}

void Query::push_null(Oid oid) {
  types_.push_back(oid);
  lengths_.push_back(-1);
}

} // namespace eros::store
