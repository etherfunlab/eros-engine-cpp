// SPDX-License-Identifier: MIT
#include "eros/store/query.hpp"

#include "types_internal.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "support/test_database.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef __has_feature
#if __has_feature(address_sanitizer)
#define EROS_ASAN 1
#endif
#endif
#ifdef __SANITIZE_ADDRESS__
#define EROS_ASAN 1
#endif
#if EROS_ASAN
// compiler-rt ships the header; GCC's libsanitizer exports the function without installing it.
#if __has_include(<sanitizer/allocator_interface.h>)
#include <sanitizer/allocator_interface.h>
#else
// NOLINTNEXTLINE(bugprone-reserved-identifier,misc-use-internal-linkage)
extern "C" std::size_t __sanitizer_get_current_allocated_bytes();
#endif
#elifdef __APPLE__
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif

namespace asio = boost::asio;
namespace core = eros::core;
using namespace eros::store;
using eros::store::testing::run;
using eros::store::testing::TestDatabase;
using namespace std::chrono_literals;

namespace {

core::Uuid uuid(std::string_view text) { return core::Uuid::parse(text).value_or(core::Uuid{}); }

core::Timestamp at(std::string_view text) {
  return core::parse_rfc3339(text).value_or(core::Timestamp{});
}

// A connection to a fresh database, on an event loop that outlives it.
struct Session {
  explicit Session(const TestDatabase& database)
      : connection(run(io, Connection::connect(database.options())).value()) {}

  template <class T> T await(asio::awaitable<T> task) { return run(io, std::move(task)); }

  asio::io_context io;
  Connection connection;
};

// `SELECT $1` with `value` bound, read back as a `T`.
template <class T> std::expected<T, Error> echo(Session& session, const T& value) {
  auto row = session.await(query("SELECT $1").bind(value).fetch_one(session.connection));
  if (!row) {
    return std::unexpected(std::move(row.error()));
  }
  return row->template get<T>(0);
}

// The text of `SELECT <sql>` with `value` bound as `$1`.
template <class T> std::string text_of(Session& session, std::string sql, const T& value) {
  return session
      .await(query_scalar<std::string>(std::move(sql)).bind(value).fetch_one(session.connection))
      .value();
}

// The Display text of the error `result` holds.
template <class T> std::string error_text(const std::expected<T, Error>& result) {
  return result ? std::string("(no error)") : to_string(result.error());
}

// The bytes the allocator has handed out and not taken back.
std::size_t heap_in_use() {
#if EROS_ASAN
  return __sanitizer_get_current_allocated_bytes();
#elifdef __APPLE__
  malloc_statistics_t stats{};
  malloc_zone_statistics(nullptr, &stats);
  return stats.size_in_use;
#else
  const struct mallinfo2 info = mallinfo2();
  return info.uordblks + info.hblkhd;
#endif
}

// `sql` on `connection`, cancelled after `after`.
asio::awaitable<std::expected<QueryResult, Error>>
cancelled_fetch(Connection* connection, std::string sql, std::chrono::milliseconds after) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto [thrown, done] =
      co_await asio::co_spawn(executor, query(std::move(sql)).fetch_all(*connection),
                              asio::cancel_after(after, asio::as_tuple(asio::use_awaitable)));
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  co_return done;
}

struct Pair {
  std::int32_t number = 0;
  std::string label;
};

std::expected<Pair, Error> from_row(const Row& row, std::type_identity<Pair> /*type*/) {
  RowReader reader{row};
  return reader.finish(Pair{
      .number = reader.get<std::int32_t>("number"),
      .label = reader.get<std::string>("label"),
  });
}

struct Outer {
  Pair pair;
  std::optional<std::string> note;
  std::int64_t missing = 0;
};

std::expected<Outer, Error> from_row(const Row& row, std::type_identity<Outer> /*type*/) {
  RowReader reader{row};
  return reader.finish(Outer{
      .pair = reader.flatten<Pair>(),
      .note = reader.get<std::optional<std::string>>("note"),
      .missing = reader.get_or_default<std::int64_t>("missing"),
  });
}

// A value whose encoding is refused as one of 2^31 bytes is, without allocating them.
struct Oversized {};

// A struct read and written through `Json<T>`, as serde derives it.
struct Mood {
  std::string name;
  float level = 0;

  bool operator==(const Mood&) const = default;
};

} // namespace

template <> struct eros::store::JsonCodec<Mood> {
  static constexpr std::string_view RUST_NAME = "query_test::Mood";

  static void write(core::json::StructWriter& writer, const Mood& mood) {
    writer.begin_object().field("name").value(mood.name).field("level").value(mood.level);
    writer.end_object();
  }

  static Mood read(core::json::JsonReader& reader) {
    reader.begin_object("struct Mood");
    std::optional<std::string> name;
    std::optional<float> level;
    while (auto key = reader.next_key()) {
      if (*key == "name") {
        if (name) {
          reader.duplicate_field("name");
        }
        name = reader.read_string();
      } else if (*key == "level") {
        if (level) {
          reader.duplicate_field("level");
        }
        level = reader.read_f32();
      } else {
        reader.skip_value();
      }
    }
    if (!name) {
      reader.missing_field("name");
    }
    if (!level) {
      reader.missing_field("level");
    }
    return Mood{.name = std::move(*name), .level = *level};
  }
};

template <> struct eros::store::PgType<Oversized> : detail::ByOid<25> {
  static std::expected<void, std::string> encode(const Oversized& /*value*/, std::string& out) {
    out += "partial";
    return detail::value_size_checked(std::size_t{1} << 31U);
  }
};

TEST_CASE("query::round_trip_each_type", "[db]") {
  const TestDatabase database;
  Session session{database};

  CHECK(echo(session, true) == true);
  CHECK(echo(session, false) == false);
  CHECK(echo(session, std::numeric_limits<std::int16_t>::min()) ==
        std::numeric_limits<std::int16_t>::min());
  CHECK(echo(session, std::numeric_limits<std::int16_t>::max()) ==
        std::numeric_limits<std::int16_t>::max());
  CHECK(echo(session, std::numeric_limits<std::int32_t>::min()) ==
        std::numeric_limits<std::int32_t>::min());
  CHECK(echo(session, std::numeric_limits<std::int64_t>::min()) ==
        std::numeric_limits<std::int64_t>::min());
  CHECK(echo(session, std::numeric_limits<std::int64_t>::max()) ==
        std::numeric_limits<std::int64_t>::max());

  const auto check_floats = [&session]<class F>(std::type_identity<F> /*type*/) {
    const auto negative_zero = echo(session, F{-0.0});
    REQUIRE(negative_zero.has_value());
    CHECK(*negative_zero == F{0});
    CHECK(std::signbit(*negative_zero));
    const auto nan = echo(session, std::numeric_limits<F>::quiet_NaN());
    REQUIRE(nan.has_value());
    CHECK(std::isnan(*nan));
    CHECK(echo(session, std::numeric_limits<F>::infinity()) == std::numeric_limits<F>::infinity());
    CHECK(echo(session, -std::numeric_limits<F>::infinity()) ==
          -std::numeric_limits<F>::infinity());
    CHECK(echo(session, std::numeric_limits<F>::denorm_min()) ==
          std::numeric_limits<F>::denorm_min());
    CHECK(echo(session, std::numeric_limits<F>::max()) == std::numeric_limits<F>::max());
    CHECK(echo(session, std::numeric_limits<F>::lowest()) == std::numeric_limits<F>::lowest());
  };
  check_floats(std::type_identity<float>{});
  check_floats(std::type_identity<double>{});

  CHECK(echo(session, std::string{}) == std::string{});
  CHECK(echo(session, std::vector<std::uint8_t>{}) == std::vector<std::uint8_t>{});
  CHECK(echo(session, std::vector<std::uint8_t>{0, 255, 0, 10}) ==
        std::vector<std::uint8_t>{0, 255, 0, 10});
  CHECK(echo(session, core::Uuid::nil()) == core::Uuid::nil());
  const core::Uuid id = uuid("67e55044-10b1-426f-9247-bb680e5fe0c8");
  CHECK(echo(session, id) == id);
  CHECK(text_of(session, "SELECT $1::text", id) == "67e55044-10b1-426f-9247-bb680e5fe0c8");

  // Timestamps travel as microseconds since 2000-01-01, so nanoseconds below a microsecond are
  // cut toward that instant, as chrono's `num_microseconds` cuts them.
  for (const std::string_view instant : {
           "1970-01-01T00:00:00Z",
           "0001-01-01T00:00:00Z",
           "2026-12-15T12:34:56.123456Z",
           "1999-12-31T23:59:59.999999Z",
           "2000-01-01T00:00:00Z",
       }) {
    INFO(instant);
    CHECK(echo(session, at(instant)) == at(instant));
  }
  CHECK(echo(session, at("2026-12-15T12:34:56.123456789Z")) == at("2026-12-15T12:34:56.123456Z"));
  CHECK(echo(session, at("1969-12-31T23:59:59.9999999Z")) == at("1970-01-01T00:00:00Z"));
  CHECK(echo(session, at("1999-12-31T23:59:59.9999995Z")) == at("2000-01-01T00:00:00Z"));
  CHECK(text_of(session, "SELECT $1::text", at("1970-01-01T00:00:00Z")) ==
        "1970-01-01 00:00:00+00");
  CHECK(text_of(session, "SELECT $1::text", at("0001-01-01T00:00:00Z")) ==
        "0001-01-01 00:00:00+00");
  CHECK(text_of(session, "SELECT $1::text", at("2026-12-15T12:34:56.123456Z")) ==
        "2026-12-15 12:34:56.123456+00");

  // JSON with nested objects: jsonb orders keys shorter first, and `serde_json::Value` reads them
  // back in byte order.
  const auto value = core::Value::parse(R"({"b":{"y":[1,2,{"z":null}],"x":"é"},"aa":3,"c":1.5})");
  CHECK(echo(session, value) == value);
  CHECK(text_of(session, "SELECT $1::text", value) ==
        R"({"b": {"x": "é", "y": [1, 2, {"z": null}]}, "c": 1.5, "aa": 3})");
  CHECK(echo(session, value)->dump() == R"({"aa":3,"b":{"x":"é","y":[1,2,{"z":null}]},"c":1.5})");
  CHECK(echo(session, core::Value(nullptr)) == core::Value(nullptr));

  CHECK(echo(session, std::vector<std::string>{}) == std::vector<std::string>{});
  CHECK(text_of(session, "SELECT $1::text", std::vector<std::string>{}) == "{}");
  const std::vector<std::string> words{"a", "", "héllo", "with,comma"};
  CHECK(echo(session, words) == words);
  CHECK(echo(session, std::vector<core::Uuid>{}) == std::vector<core::Uuid>{});
  const std::vector<core::Uuid> ids{id, core::Uuid::nil()};
  CHECK(echo(session, ids) == ids);

  // Each type binds with the OID sqlx binds it with.
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", true) == "boolean");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::int16_t{1}) == "smallint");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::int32_t{1}) == "integer");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::int64_t{1}) == "bigint");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", 1.0F) == "real");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", 1.0) == "double precision");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::string{"x"}) == "text");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::string_view{"x"}) == "text");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::vector<std::uint8_t>{}) == "bytea");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", id) == "uuid");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", at("2000-01-01T00:00:00Z")) ==
        "timestamp with time zone");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", value) == "jsonb");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", words) == "text[]");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", ids) == "uuid[]");

  // An absent value binds NULL with its type's OID.
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::optional<core::Uuid>{}) == "uuid");
  auto typed_null = session.await(query_scalar<std::string>("SELECT pg_typeof($1)::text")
                                      .bind<core::Timestamp>(std::nullopt)
                                      .fetch_one(session.connection));
  CHECK(typed_null == "timestamp with time zone");
  CHECK(echo(session, std::optional<std::int64_t>{}).value() == std::nullopt);
  CHECK(echo(session, std::optional<std::int64_t>{7}).value() == 7);
  CHECK(session.connection.is_clean());
}

TEST_CASE("query::string_compatible_types", "[db]") {
  const TestDatabase database;
  Session session{database};
  auto row = session.await(
      query("SELECT 'a'::varchar, 'b'::char(2), 'c'::name, ARRAY['d', 'e']::varchar[], "
            "'{\"k\": 1}'::json")
          .fetch_one(session.connection));
  REQUIRE(row.has_value());
  CHECK(row->get<std::string>(0) == "a");
  CHECK(row->get<std::string>(1) == "b ");
  CHECK(row->get<std::string>(2) == "c");
  CHECK(row->get<std::vector<std::string>>(3) == std::vector<std::string>{"d", "e"});
  CHECK(row->get<core::Value>(4) == core::Value::parse(R"({"k":1})"));

  // An element of an array is never read as an absent string.
  auto with_null =
      session.await(query("SELECT ARRAY['a', NULL]::text[]").fetch_one(session.connection));
  REQUIRE(with_null.has_value());
  const auto read = with_null->get<std::vector<std::string>>(0);
  REQUIRE(!read.has_value());
  CHECK(to_string(read.error()) ==
        "error occurred while decoding column 0: unexpected null; try decoding as an `Option`");
}

TEST_CASE("query::utf8_and_nul", "[db]") {
  const TestDatabase database;
  Session session{database};
  const std::string text = "héllo 🙂 中文";
  CHECK(echo(session, text) == text);
  CHECK(session
            .await(query_scalar<std::int32_t>("SELECT octet_length($1)")
                       .bind(text)
                       .fetch_one(session.connection))
            .value() == 18);

  const auto refused = echo(session, std::string("a\0b", 3));
  REQUIRE(!refused.has_value());
  CHECK(refused.error().kind == ErrorKind::Database);
  REQUIRE(refused.error().database.has_value());
  const DatabaseError database_error = refused.error().database.value_or(DatabaseError{});
  CHECK(database_error.code == "22021");
  CHECK(database_error.message == "invalid byte sequence for encoding \"UTF8\": 0x00");
  CHECK(to_string(refused.error()) ==
        "error returned from database: invalid byte sequence for encoding \"UTF8\": 0x00");
  CHECK(session.connection.is_clean());
}

TEST_CASE("query::sql_with_nul", "[db]") {
  const TestDatabase database;
  Session session{database};
  REQUIRE(session.await(execute_script(session.connection, "CREATE TABLE t(x int)")).has_value());

  // sqlx's `Parse` carries the whole text, then its parameter count and type OIDs. The server
  // reads the query up to the NUL and the count from the bytes after it: here `; ` asks for 15136
  // OIDs, more than the message holds.
  const auto short_of_data =
      session.await(query(std::string("INSERT INTO t VALUES ($1)\0; DROP TABLE t", 40))
                        .bind(std::int32_t{1})
                        .execute(session.connection));
  REQUIRE(!short_of_data.has_value());
  CHECK(short_of_data.error().kind == ErrorKind::Database);
  const DatabaseError database_error = short_of_data.error().database.value_or(DatabaseError{});
  CHECK(database_error.code == "08P01");
  CHECK(database_error.message == "insufficient data left in message");
  CHECK(database_error.severity == "ERROR");
  CHECK(error_text(short_of_data) ==
        "error returned from database: insufficient data left in message");
  CHECK(session.connection.is_clean());

  // A NUL at the end: the count read is 0, and bytes are left over.
  const auto left_over = session.await(query(std::string("INSERT INTO t VALUES ($1)\0", 26))
                                           .bind(std::int32_t{1})
                                           .execute(session.connection));
  CHECK(error_text(left_over) == "error returned from database: invalid message format");
  CHECK(
      session
          .await(query_scalar<std::int64_t>("SELECT count(*) FROM t").fetch_one(session.connection))
          .value() == 0);

  // The server's error aborts a transaction block it lands in.
  REQUIRE(session.await(begin(session.connection)).has_value());
  const auto in_block =
      session.await(query(std::string("SELECT 1\0", 9)).execute(session.connection));
  CHECK(error_text(in_block) == "error returned from database: invalid message format");
  const auto after = session.await(query("SELECT 1").execute(session.connection));
  REQUIRE(!after.has_value());
  CHECK(after.error().database.value_or(DatabaseError{}).code == "25P02");
  REQUIRE(session.await(rollback(session.connection)).has_value());
  CHECK(session.connection.is_clean());
}

TEST_CASE("query::mismatched_type", "[db]") {
  const TestDatabase database;
  Session session{database};
  auto row = session.await(
      query("SELECT 1::int8 AS n, '[1,2]'::vector AS v").fetch_one(session.connection));
  REQUIRE(row.has_value());

  const auto by_index = row->get<std::int32_t>(0);
  REQUIRE(!by_index.has_value());
  CHECK(by_index.error().kind == ErrorKind::ColumnDecode);
  CHECK(to_string(by_index.error()) ==
        "error occurred while decoding column 0: mismatched types; Rust type `i32` (as SQL type "
        "`INT4`) is not compatible with SQL type `INT8`");

  const auto by_name = row->get<std::optional<std::int32_t>>("n");
  REQUIRE(!by_name.has_value());
  CHECK(to_string(by_name.error()) ==
        "error occurred while decoding column \"n\": mismatched types; Rust type "
        "`core::option::Option<i32>` (as SQL type `INT4`) is not compatible with SQL type `INT8`");

  // A type sqlx does not know by its OID is named as the catalogue names it.
  const auto custom = row->get<std::string>(1);
  REQUIRE(!custom.has_value());
  CHECK(to_string(custom.error()) ==
        "error occurred while decoding column 1: mismatched types; Rust type "
        "`alloc::string::String` (as SQL type `TEXT`) is not compatible with SQL type `vector`");

  auto stamp =
      session.await(query("SELECT now()::timestamp, '{}'::jsonb").fetch_one(session.connection));
  REQUIRE(stamp.has_value());
  CHECK(error_text(stamp->get<core::Timestamp>(0)) ==
        "error occurred while decoding column 0: mismatched types; Rust type "
        "`chrono::datetime::DateTime<chrono::offset::utc::Utc>` (as SQL type `TIMESTAMPTZ`) is "
        "not compatible with SQL type `TIMESTAMP`");
  CHECK(error_text(stamp->get<std::vector<core::Uuid>>(1)) ==
        "error occurred while decoding column 1: mismatched types; Rust type "
        "`alloc::vec::Vec<uuid::Uuid>` (as SQL type `UUID[]`) is not compatible with SQL type "
        "`JSONB`");
}

TEST_CASE("query::null_into_non_optional", "[db]") {
  const TestDatabase database;
  Session session{database};
  auto row = session.await(query("SELECT NULL::text, NULL::int8").fetch_one(session.connection));
  REQUIRE(row.has_value());
  const auto plain = row->get<std::string>(0);
  REQUIRE(!plain.has_value());
  CHECK(plain.error().kind == ErrorKind::ColumnDecode);
  CHECK(to_string(plain.error()) ==
        "error occurred while decoding column 0: unexpected null; try decoding as an `Option`");
  CHECK(row->get<std::optional<std::string>>(0).value() == std::nullopt);
  // A NULL is not checked against the type it is read as.
  CHECK(row->get<std::optional<std::int32_t>>(1).value() == std::nullopt);
}

TEST_CASE("query::by_name", "[db]") {
  const TestDatabase database;
  Session session{database};
  auto row = session.await(query("SELECT 1 AS a, 'x' AS b").fetch_one(session.connection));
  REQUIRE(row.has_value());
  CHECK(row->get<std::int32_t>("a") == 1);
  CHECK(row->get<std::string>("b") == "x");

  const auto unknown = row->get<std::int32_t>("c");
  REQUIRE(!unknown.has_value());
  CHECK(unknown.error().kind == ErrorKind::ColumnNotFound);
  CHECK(to_string(unknown.error()) == "no column found for name: c");
  CHECK(error_text(row->get<std::int32_t>("A")) == "no column found for name: A");

  const auto beyond = row->get<std::int32_t>(2);
  REQUIRE(!beyond.has_value());
  CHECK(beyond.error().kind == ErrorKind::ColumnIndexOutOfBounds);
  CHECK(to_string(beyond.error()) ==
        "column index out of bounds: the len is 2, but the index is 2");

  // sqlx maps each name to its column in order, so a repeated name finds the last.
  auto repeated = session.await(query("SELECT 1 AS a, 2 AS a").fetch_one(session.connection));
  REQUIRE(repeated.has_value());
  CHECK(repeated->get<std::int32_t>("a") == 2);
}

TEST_CASE("query::vector_as_text", "[db]") {
  const TestDatabase database;
  Session session{database};
  REQUIRE(
      session.await(query("CREATE TABLE items (embedding vector(3))").execute(session.connection))
          .has_value());
  const auto inserted = session.await(query("INSERT INTO items (embedding) VALUES ($1::vector)")
                                          .bind(std::string("[1,2,3]"))
                                          .execute(session.connection));
  CHECK(inserted == 1U);
  const auto text = session.await(
      query_scalar<std::string>("SELECT embedding::text FROM items").fetch_one(session.connection));
  CHECK(text == "[1,2,3]");
}

TEST_CASE("query::fetch_and_execute", "[db]") {
  const TestDatabase database;
  Session session{database};
  REQUIRE(session.await(query("CREATE TABLE t (x int8)").execute(session.connection)) == 0U);
  CHECK(session.await(
            query("INSERT INTO t SELECT generate_series(1, 3)").execute(session.connection)) == 3U);
  CHECK(session.await(
            query("UPDATE t SET x = x + $1").bind(std::int64_t{10}).execute(session.connection)) ==
        3U);

  const auto all = session.await(query("SELECT x FROM t ORDER BY x").fetch_all(session.connection));
  REQUIRE(all.has_value());
  REQUIRE(all->size() == 3);
  CHECK((*all)[2].get<std::int64_t>(0) == 13);

  const auto none =
      session.await(query("SELECT x FROM t WHERE x < 0").fetch_one(session.connection));
  REQUIRE(!none.has_value());
  CHECK(none.error().kind == ErrorKind::RowNotFound);
  CHECK(to_string(none.error()) ==
        "no rows returned by a query that expected to return at least one row");
  const auto absent =
      session.await(query("SELECT x FROM t WHERE x < 0").fetch_optional(session.connection));
  REQUIRE(absent.has_value());
  CHECK(!absent->has_value());
  const auto first =
      session.await(query("SELECT x FROM t ORDER BY x DESC").fetch_optional(session.connection));
  REQUIRE(first.has_value());
  CHECK(first->transform([](const Row& row) { return row.get<std::int64_t>(0).value_or(0); }) ==
        13);
  CHECK(session.await(query("SELECT x FROM t").execute(session.connection)) == 3U);

  const auto failed = session.await(
      query("SELECT 1 / x FROM (SELECT 0::int8 AS x) s").fetch_all(session.connection));
  REQUIRE(!failed.has_value());
  CHECK(failed.error().database.value_or(DatabaseError{}).code == "22012");
  CHECK(session.connection.is_clean());

  const auto unbound = session.await(query("SELECT $1::int8").fetch_one(session.connection));
  REQUIRE(!unbound.has_value());
  CHECK(unbound.error().database.value_or(DatabaseError{}).message ==
        "bind message supplies 0 parameters, but prepared statement \"\" requires 1");
}

TEST_CASE("query::typed_rows", "[db]") {
  const TestDatabase database;
  Session session{database};
  const core::Uuid id = uuid("67e55044-10b1-426f-9247-bb680e5fe0c8");

  const auto pairs =
      session.await(query_as<std::tuple<core::Uuid, std::string>>(
                        "SELECT $1, label FROM (VALUES ('one'), ('two')) v(label) ORDER BY label")
                        .bind(id)
                        .fetch_all(session.connection));
  REQUIRE(pairs.has_value());
  CHECK(*pairs == std::vector<std::tuple<core::Uuid, std::string>>{{id, "one"}, {id, "two"}});

  CHECK(session.await(query_scalar<std::int64_t>("SELECT count(*) FROM pg_class WHERE false")
                          .fetch_one(session.connection)) == 0);
  const auto nothing = session.await(query_scalar<core::Uuid>("SELECT $1 WHERE false")
                                         .bind(id)
                                         .fetch_optional(session.connection));
  REQUIRE(nothing.has_value());
  CHECK(!nothing->has_value());
  const auto absent = session.await(
      query_scalar<std::optional<core::Uuid>>("SELECT NULL::uuid").fetch_one(session.connection));
  CHECK(absent.value() == std::nullopt);

  const auto outer =
      session.await(query_as<Outer>("SELECT 7 AS number, 'seven' AS label, NULL AS note")
                        .fetch_one(session.connection));
  REQUIRE(outer.has_value());
  CHECK(outer->pair.number == 7);
  CHECK(outer->pair.label == "seven");
  CHECK(outer->note == std::nullopt);
  CHECK(outer->missing == 0);

  // The first column that fails is the answer.
  const auto broken = session.await(
      query_as<Pair>("SELECT 7::int8 AS number, 1 AS label").fetch_one(session.connection));
  REQUIRE(!broken.has_value());
  CHECK(to_string(broken.error()) ==
        "error occurred while decoding column \"number\": mismatched types; Rust type `i32` (as "
        "SQL type `INT4`) is not compatible with SQL type `INT8`");
  const auto missing =
      session.await(query_as<Pair>("SELECT 7 AS number").fetch_one(session.connection));
  REQUIRE(!missing.has_value());
  CHECK(to_string(missing.error()) == "no column found for name: label");
  const auto short_tuple = session.await(
      query_as<std::tuple<std::int32_t, std::int32_t>>("SELECT 1").fetch_one(session.connection));
  REQUIRE(!short_tuple.has_value());
  CHECK(short_tuple.error().kind == ErrorKind::ColumnIndexOutOfBounds);
}

TEST_CASE("query::large_parameter", "[db]") {
  const TestDatabase database;
  Session session{database};
  constexpr std::size_t SIZE = std::size_t{32} << 20U;
  std::vector<std::uint8_t> bytes(SIZE);
  for (std::size_t i = 0; i < SIZE; ++i) {
    bytes[i] = static_cast<std::uint8_t>(i * 31U);
  }
  const auto back = echo(session, bytes);
  REQUIRE(back.has_value());
  CHECK(*back == bytes);
  CHECK(session.connection.is_clean());
}

TEST_CASE("query::too_many_parameters", "[db]") {
  const TestDatabase database;
  Session session{database};
  // A loop binds as Rust's `q = q.bind(x)` does.
  Query many = query("SELECT 1");
  for (int i = 0; i < 65536; ++i) {
    many = std::move(many).bind(true);
  }
  const auto refused = session.await(std::move(many).execute(session.connection));
  REQUIRE(!refused.has_value());
  CHECK(refused.error().kind == ErrorKind::Protocol);
  CHECK(to_string(refused.error()) == "encountered unexpected or invalid data: "
                                      "PgConnection::run(): too many arguments for query: 65536 "
                                      "(sqlx_postgres::connection::executor:220)");
  CHECK(session.connection.is_clean());
}

// A JSON number Postgres accepts and `f64` cannot hold is a decode error of the column, as
// serde_json's `number out of range` is.
TEST_CASE("query::json_number_out_of_range", "[db]") {
  const TestDatabase database;
  Session session{database};
  for (const std::string_view sql : {"SELECT '1e400'::json", "SELECT '1e400'::jsonb"}) {
    INFO(sql);
    const auto read =
        session.await(query_scalar<core::Value>(std::string(sql)).fetch_one(session.connection));
    REQUIRE(!read.has_value());
    CHECK(read.error().kind == ErrorKind::ColumnDecode);
  }
  CHECK(session.connection.is_clean());
}

// sqlx binds a `serde_json::Value` as the version byte 1 and `serde_json::to_writer`'s text:
// keys in byte order, floats in zmij's shortest form. Postgres keeps the decimal it is given, so
// digits that are not the shortest would be stored and read back as they were written.
TEST_CASE("query::jsonb_writes_shortest_floats", "[db]") {
  const auto grisu_long = std::bit_cast<double>(std::uint64_t{0x2470000000000001});
  core::Value value = core::Value::object();
  value["b"] = 1e-7;
  value["a"] = 0.1;
  value["c"] = grisu_long;
  std::string bound;
  REQUIRE(PgType<core::Value>::encode(value, bound).has_value());
  CHECK(bound == "\x01{\"a\":0.1,\"b\":1e-7,\"c\":3.522101828684135e-133}");

  const TestDatabase database;
  Session session{database};
  CHECK(text_of(session, "SELECT $1::text", value) ==
        R"({"a": 0.1, "b": 0.0000001, "c": 0.)" + std::string(132, '0') + "3522101828684135}");
  CHECK(session.connection.is_clean());
}

// sqlx decodes a JSON column with `serde_json::from_slice`, so its errors are serde_json's, with
// their line and column.
TEST_CASE("query::jsonb_decode_error_is_serde_text", "[db]") {
  for (const auto* type : {detail::builtin_type(114).get(), detail::builtin_type(3802).get()}) {
    REQUIRE(type != nullptr);
    const std::string bytes = type->oid == 114 ? "[1,]" : std::string{"\x01[1,]"};
    const auto decoded = PgType<core::Value>::decode(bytes, *type);
    CHECK(decoded.error_or("") == "trailing comma at line 1 column 4");
  }

  const TestDatabase database;
  Session session{database};
  const auto read = session.await(
      query_scalar<core::Value>("SELECT '1e400'::json").fetch_one(session.connection));
  CHECK(error_text(read) ==
        "error occurred while decoding column 0: number out of range at line 1 column 5");
  CHECK(session.connection.is_clean());
}

// sqlx 0.8.6's `fetch_optional`, on which `fetch_one` builds, keeps the first row and reads the
// rest of the response to its end: a later row's error is the answer, as a deferred constraint's
// would be.
TEST_CASE("query::fetch_one_reads_to_the_end", "[db]") {
  const TestDatabase database;
  Session session{database};
  const std::string sql = "SELECT 10 / x FROM generate_series(1, 0, -1) AS g(x)";
  const auto one = session.await(query(sql).fetch_one(session.connection));
  REQUIRE(!one.has_value());
  CHECK(one.error().database.value_or(DatabaseError{}).code == "22012");
  const auto optional = session.await(query(sql).fetch_optional(session.connection));
  REQUIRE(!optional.has_value());
  CHECK(optional.error().database.value_or(DatabaseError{}).code == "22012");
  CHECK(session.connection.is_clean());

  // Every row after the first is read and let go; the connection is ready for the next statement.
  const auto first = session.await(
      query_scalar<std::int32_t>("SELECT g FROM generate_series(1, 1000) g ORDER BY g")
          .fetch_one(session.connection));
  CHECK(first == 1);
  CHECK(session.connection.is_clean());
  const auto all =
      session.await(query("SELECT g FROM generate_series(1, 3) g").fetch_all(session.connection));
  REQUIRE(all.has_value());
  CHECK(all->size() == 3);
  CHECK(session.connection.is_clean());
}

// sqlx keeps the first row and lets every later one go as it arrives; so does the port.
TEST_CASE("query::fetch_one_keeps_one_row", "[db]") {
  const TestDatabase database;
  Session session{database};
  const std::string sql = "SELECT repeat('x', 1000) FROM generate_series(1, 20000)";
  // libpq's buffers grow to their working size on the first run.
  REQUIRE(session.await(query(sql).fetch_one(session.connection)).has_value());
  const std::size_t before = heap_in_use();
  const auto one = session.await(query(sql).fetch_one(session.connection));
  const auto optional = session.await(query(sql).fetch_optional(session.connection));
  const std::size_t after = heap_in_use();
  REQUIRE(one.has_value());
  REQUIRE(optional.has_value());
  CHECK(one->get<std::string>(0) == std::string(1000, 'x'));
  // The rows came to 20 MB; the two kept are a few kilobytes.
  CHECK(after < before + (std::size_t{2} << 20U));
  CHECK(session.connection.is_clean());
}

// A cancellation after the first row arrived, while the rest is still being read, cancels the
// statement and leaves the connection unclean; another connection goes on.
TEST_CASE("query::fetch_one_cancelled_while_draining", "[db]") {
  const TestDatabase database;
  Session session{database};
  const auto started = std::chrono::steady_clock::now();
  const auto cancelled =
      session.await([](Connection* connection) -> asio::awaitable<std::expected<Row, Error>> {
        // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads
        // as uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
        const auto executor = co_await asio::this_coro::executor;
        auto [thrown, done] = co_await asio::co_spawn(
            executor,
            query("SELECT CASE WHEN g = 1 THEN repeat('x', 200000) ELSE (SELECT 'y' FROM "
                  "pg_sleep(30) WHERE g = 2) END FROM generate_series(1, 2) g")
                .fetch_one(*connection),
            asio::cancel_after(1s, asio::as_tuple(asio::use_awaitable)));
        if (thrown) {
          std::rethrow_exception(thrown);
        }
        co_return done;
      }(&session.connection));
  CHECK(std::chrono::steady_clock::now() - started < 10s);
  REQUIRE(!cancelled.has_value());
  CHECK(cancelled.error().kind == ErrorKind::Io);
  CHECK(!session.connection.is_clean());
  session.connection.close();

  Session next{database};
  CHECK(next.await(query_scalar<std::int32_t>("SELECT 1").fetch_one(next.connection)) == 1);
  CHECK(next.connection.is_clean());
}

// sqlx's `value_size_int4_checked`: a value's length is an `i32` in the protocol.
TEST_CASE("query::value_size_checked") {
  CHECK(detail::value_size_checked(2147483647).has_value());
  const auto over = detail::value_size_checked(2147483648);
  REQUIRE(!over.has_value());
  CHECK(over.error() ==
        "value size would overflow in the binary protocol encoding: 2147483648 > 2147483647");
}

// sqlx's `Query::bind` keeps the first encoding failure, binds nothing after it, and the query
// fails with it before anything is sent.
TEST_CASE("query::oversized_parameter", "[db]") {
  const TestDatabase database;
  Session session{database};
  const auto refused = session.await(query("SELECT $1::int8, $2, $3")
                                         .bind(std::int64_t{1})
                                         .bind(Oversized{})
                                         .bind(Oversized{})
                                         .bind(std::string("x"))
                                         .fetch_all(session.connection));
  REQUIRE(!refused.has_value());
  CHECK(refused.error().kind == ErrorKind::Encode);
  CHECK(error_chain(refused.error()) ==
        std::vector<std::string>{
            "error occurred while encoding a value: Encoding argument $2 failed: value size would "
            "overflow in the binary protocol encoding: 2147483648 > 2147483647",
            "Encoding argument $2 failed: value size would overflow in the binary protocol "
            "encoding: 2147483648 > 2147483647",
        });
  CHECK(session.connection.is_clean());
  CHECK(session.await(query_scalar<std::int32_t>("SELECT 1").fetch_one(session.connection)) == 1);
}

// sqlx binds a `NaiveDate` as DATE, the days since 2000-01-01, and reads one back in binary;
// `Json<T>` as JSONB, the version byte and serde's text of `T` with its fields in declaration
// order; and upstream binds `format_vector`'s text, Rust's `Display` of each `f32`, as TEXT for a
// `::vector` cast.
TEST_CASE("query::date_vector_json_round_trip", "[db]") {
  using core::NaiveDate;
  const auto date = [](std::int32_t year, std::uint32_t month, std::uint32_t day) {
    return NaiveDate::from_ymd_opt(year, month, day).value();
  };
  std::string bound;
  REQUIRE(PgType<NaiveDate>::encode(date(2000, 1, 1), bound).has_value());
  CHECK(bound == std::string(4, '\0'));
  bound.clear();
  REQUIRE(PgType<NaiveDate>::encode(date(1999, 12, 31), bound).has_value());
  CHECK(bound == std::string(4, '\xff'));

  const std::vector<float> embedding{0.1F, -2.5F, 1e-7F, 3.0F, 1e20F, -0.0F};
  bound.clear();
  REQUIRE(PgType<std::vector<float>>::encode(embedding, bound).has_value());
  CHECK(bound == "[0.1,-2.5,0.0000001,3,100000000000000000000,-0]");
  bound.clear();
  REQUIRE(PgType<std::vector<float>>::encode({}, bound).has_value());
  CHECK(bound == "[]");

  const Json<Mood> mood{Mood{.name = "calm", .level = 0.1F}};
  bound.clear();
  REQUIRE(PgType<Json<Mood>>::encode(mood, bound).has_value());
  CHECK(bound == "\x01{\"name\":\"calm\",\"level\":0.1}");

  const TestDatabase database;
  Session session{database};
  for (const auto& [day, text] : {
           std::pair{date(2026, 12, 20), "2026-12-20"},
           std::pair{date(2000, 1, 1), "2000-01-01"},
           std::pair{date(1999, 12, 31), "1999-12-31"},
           std::pair{date(1, 1, 1), "0001-01-01"},
           std::pair{date(262'142, 12, 31), "262142-12-31"},
       }) {
    INFO(text);
    CHECK(echo(session, day) == day);
    CHECK(text_of(session, "SELECT $1::text", day) == text);
  }
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", date(2026, 12, 20)) == "date");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::optional<NaiveDate>{}) == "date");
  // A date chrono cannot hold panics in chrono's `NaiveDate + TimeDelta`.
  for (const std::string_view sql : {"SELECT 'infinity'::date", "SELECT '262143-01-01'::date"}) {
    INFO(sql);
    CHECK_THROWS_WITH(std::ignore = session.await(
                          query_scalar<NaiveDate>(std::string(sql)).fetch_one(session.connection)),
                      "`NaiveDate + TimeDelta` overflowed");
  }
  CHECK(error_text(session.await(query_scalar<NaiveDate>("SELECT '2026-12-20'::timestamptz")
                                     .fetch_one(session.connection))) ==
        "error occurred while decoding column 0: mismatched types; Rust type "
        "`chrono::naive::date::NaiveDate` (as SQL type `DATE`) is not compatible with SQL type "
        "`TIMESTAMPTZ`");

  CHECK(text_of(session, "SELECT pg_typeof($1)::text", embedding) == "text");
  CHECK(text_of(session, "SELECT $1::vector::text", embedding) == "[0.1,-2.5,1e-07,3,1e+20,-0]");
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", std::optional<std::vector<float>>{}) ==
        "text");

  CHECK(echo(session, mood) == mood);
  CHECK(text_of(session, "SELECT pg_typeof($1)::text", mood) == "jsonb");
  CHECK(text_of(session, "SELECT $1::text", mood) == R"({"name": "calm", "level": 0.1})");
  const auto from_json = session.await(
      query_scalar<Json<Mood>>(R"(SELECT '{"level": 2, "name": "x", "other": []}'::json)")
          .fetch_one(session.connection));
  CHECK(from_json == Json<Mood>{Mood{.name = "x", .level = 2.0F}});
  CHECK(error_text(session.await(query_scalar<Json<Mood>>(R"(SELECT '{"name": 1}'::jsonb)")
                                     .fetch_one(session.connection))) ==
        "error occurred while decoding column 0: invalid type: integer `1`, expected a string at "
        "line 1 column 10");
  CHECK(error_text(session.await(
            query_scalar<Json<Mood>>("SELECT 'x'::text").fetch_one(session.connection))) ==
        "error occurred while decoding column 0: mismatched types; Rust type "
        "`sqlx_core::types::json::Json<query_test::Mood>` (as SQL type `JSONB`) is not "
        "compatible with SQL type `TEXT`");
  CHECK(session.connection.is_clean());
}

TEST_CASE("query::cancel_discards", "[db]") {
  const TestDatabase database;
  Session session{database};
  const auto started = std::chrono::steady_clock::now();
  const auto cancelled =
      session.await(cancelled_fetch(&session.connection, "SELECT pg_sleep(30)", 200ms));
  CHECK(std::chrono::steady_clock::now() - started < 5s);
  REQUIRE(!cancelled.has_value());
  CHECK(cancelled.error().kind == ErrorKind::Io);
  CHECK(!session.connection.is_clean());
}
