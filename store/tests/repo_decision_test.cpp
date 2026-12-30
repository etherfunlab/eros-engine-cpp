// SPDX-License-Identifier: MIT
#include "eros/store/repo/decision.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace decision = eros::store::repo::decision;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

constexpr std::string_view SEEDS = R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user', 'hi',
   '2026-12-01T12:00:00Z'),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000d1', 'user', 'yes',
   '2026-12-01T12:01:00Z'),
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000d1', 'user', 'so',
   '2026-12-01T12:10:00Z');
INSERT INTO engine.llm_generations (generation_id, task) VALUES ('gen-1', 'seed');
)";

using Stored = std::tuple<Uuid, Uuid, std::optional<Uuid>, std::optional<Uuid>, std::string,
                          std::optional<std::string>, std::optional<std::string>,
                          std::optional<Value>, std::optional<Value>, std::optional<std::string>,
                          std::optional<Value>, std::optional<Value>>;

asio::awaitable<void> records(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid run_id = id("00000000-0000-0000-0000-000000000e01");
  const Uuid bare_id = id("00000000-0000-0000-0000-000000000e02");
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  const Value payload{{"action", "ghost"}, {"inner_state", "想躲"}};
  const Value inputs{{"v", 1}, {"intimacy_rung", 2}, {"patience_band", "mid"}, {"bond", 0.41}};
  const Value attempts = Value::array({Value{{"model", "a"}, {"status", 503}}});
  const Value gateway = Value::array({Value{{"code", 502}}});
  const auto full =
      co_await decision::record(pool, decision::DecisionEventInsert{
                                          .run_id = run_id,
                                          .user_id = user,
                                          .session_id = session,
                                          .message_id = message,
                                          .status = "ok",
                                          .action = "reply_text",
                                          .proposed_action = "ghost",
                                          .payload = std::optional<Value>(payload),
                                          .inputs = std::optional<Value>(inputs),
                                          .generation_id = "gen-1",
                                          .llm_attempts = std::optional<Value>(attempts),
                                          .gateway_errors = std::optional<Value>(gateway),
                                      });
  REQUIRE(full.has_value());
  // A parse error keeps the raw text, and the rest is NULL.
  const Value raw("garbage from model");
  const auto bare = co_await decision::record(pool, decision::DecisionEventInsert{
                                                        .run_id = bare_id,
                                                        .user_id = user,
                                                        .status = "parse_error",
                                                        .payload = std::optional<Value>(raw),
                                                    });
  REQUIRE(bare.has_value());

  const std::string columns =
      "SELECT run_id, user_id, session_id, message_id, status, action, proposed_action, payload, "
      "inputs, generation_id, llm_attempts, gateway_errors FROM engine.companion_decision_events ";
  const auto stored = co_await row<Stored>(pool, columns + "WHERE session_id IS NOT NULL");
  CHECK(stored == Stored{run_id, user, session, message, "ok", "reply_text", "ghost",
                         std::optional<Value>(payload), std::optional<Value>(inputs), "gen-1",
                         std::optional<Value>(attempts), std::optional<Value>(gateway)});
  const auto nulls = co_await row<Stored>(pool, columns + "WHERE session_id IS NULL");
  CHECK(nulls == Stored{bare_id, user, std::nullopt, std::nullopt, "parse_error", std::nullopt,
                        std::nullopt, std::optional<Value>(raw), std::nullopt, std::nullopt,
                        std::nullopt, std::nullopt});

  for (const std::string_view status :
       {"ok", "empty", "parse_error", "timeout", "error", "upstream_error", "gateway_error"}) {
    INFO(status);
    const auto accepted = co_await decision::record(pool, decision::DecisionEventInsert{
                                                              .run_id = run_id,
                                                              .user_id = user,
                                                              .status = std::string(status),
                                                          });
    CHECK(accepted.has_value());
  }
  const auto refused = co_await decision::record(pool, decision::DecisionEventInsert{
                                                           .run_id = run_id,
                                                           .user_id = user,
                                                           .status = "other",
                                                       });
  REQUIRE_FALSE(refused.has_value());
  CHECK(refused.error().kind == eros::store::ErrorKind::Database);
  const auto count =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.companion_decision_events");
  CHECK(count == 9);
}

} // namespace

TEST_CASE("repo_decision::record", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, records(database.url()));
}
