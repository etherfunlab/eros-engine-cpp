// SPDX-License-Identifier: MIT
#pragma once

// What the repository tests share: ids and instants from text, a migrated pool seeded with a
// genome, two of its instances and their sessions, and reads of single values. Assertions never
// hold a `co_await`: GCC 14 keeps the awaited result of an assertion's operand past its lifetime,
// so each result is awaited into a local first.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/migrate.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::store::testing {

inline core::Uuid id(std::string_view text) {
  return core::Uuid::parse(text).value_or(core::Uuid{});
}

// The value `value` holds; a test that finds none fails here.
template <class T> const T& must(const std::optional<T>& value) {
  if (!value) {
    throw std::runtime_error("expected a value, found none");
  }
  return *value;
}
template <class T> const T& must(const std::optional<T>&&) = delete;

inline core::Timestamp at(std::string_view text) {
  return core::parse_rfc3339(text).value_or(core::Timestamp{});
}

// A genome; its instance `...b1` owned by user `...c1` and `...b2` by user `...c2`; the text
// session `...d1` of `...b1` and the voice session `...d2` of it, both `...c1`'s.
inline constexpr std::string_view SEED = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt)
VALUES ('00000000-0000-0000-0000-0000000000a1', 'Aria', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000a1',
   '00000000-0000-0000-0000-0000000000c1'),
  ('00000000-0000-0000-0000-0000000000b2', '00000000-0000-0000-0000-0000000000a1',
   '00000000-0000-0000-0000-0000000000c2');
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text'),
  ('00000000-0000-0000-0000-0000000000d2', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'voice');
)";

// Runs `sql` as a script on a connection from `pool`.
inline boost::asio::awaitable<void> run_script(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  const auto done = co_await execute_script(*connection, std::move(sql));
  INFO((done ? std::string() : to_string(done.error())));
  REQUIRE(done.has_value());
}

// A migrated database's pool, with `SEED` and `more_sql` run on it.
inline boost::asio::awaitable<Pool> seeded_pool(std::string url, std::string more_sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await boost::asio::this_coro::executor;
  auto pool = (co_await build(executor, std::move(url))).value();
  const auto migrated = co_await migrate(pool);
  REQUIRE(migrated.has_value());
  co_await run_script(pool, std::string(SEED) + more_sql);
  co_return pool;
}

// The first column of the one row `sql` returns, as `T`. In a template GCC 14 rejects a member call
// on a parenthesised `co_await`, so each result has a name first.
template <class T> boost::asio::awaitable<T> scalar(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto acquired = co_await pool.acquire();
  auto connection = std::move(acquired).value();
  auto value = co_await query_scalar<T>(std::move(sql)).fetch_one(*connection);
  if (!value) {
    FAIL(to_string(value.error()));
  }
  co_return std::move(*value);
}

// The one row `sql` returns, read as the tuple `T`.
template <class T> boost::asio::awaitable<T> row(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto acquired = co_await pool.acquire();
  auto connection = std::move(acquired).value();
  auto value = co_await query_as<T>(std::move(sql)).fetch_one(*connection);
  if (!value) {
    FAIL(to_string(value.error()));
  }
  co_return std::move(*value);
}

} // namespace eros::store::testing
