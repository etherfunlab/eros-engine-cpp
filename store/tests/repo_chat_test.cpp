// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/migrate.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

// Assertions never hold a `co_await`: GCC 14 keeps the awaited result of an assertion's operand
// past its lifetime. Each result is awaited into a local first.

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
using eros::core::Timestamp;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::run;
using eros::store::testing::TestDatabase;

Uuid id(std::string_view text) { return Uuid::parse(text).value_or(Uuid{}); }
Timestamp at(std::string_view text) {
  return eros::core::parse_rfc3339(text).value_or(Timestamp{});
}

// A genome and two of its instances: `...b1` owned by user `...c1`, `...b2` by another.
constexpr std::string_view SEED = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt)
VALUES ('00000000-0000-0000-0000-0000000000a1', 'Aria', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000a1',
   '00000000-0000-0000-0000-0000000000c1'),
  ('00000000-0000-0000-0000-0000000000b2', '00000000-0000-0000-0000-0000000000a1',
   '00000000-0000-0000-0000-0000000000c2');
)";

// Runs `sql` as a script on a connection from `pool`.
asio::awaitable<void> run_script(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  const auto done = co_await eros::store::execute_script(*connection, std::move(sql));
  INFO((done ? std::string() : to_string(done.error())));
  REQUIRE(done.has_value());
}

// A migrated database's pool, with `SEED` and `more_sql` run on it.
asio::awaitable<Pool> seeded_pool(std::string url, std::string more_sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto pool = (co_await eros::store::build(executor, std::move(url))).value();
  const auto migrated = co_await eros::store::migrate(pool);
  REQUIRE(migrated.has_value());
  co_await run_script(pool, std::string(SEED) + more_sql);
  co_return pool;
}

template <class T> asio::awaitable<T> scalar(Pool pool, std::string sql) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto acquired = co_await pool.acquire();
  auto connection = std::move(acquired).value();
  auto fetched = co_await eros::store::query_scalar<T>(std::move(sql)).fetch_one(*connection);
  co_return std::move(fetched).value();
}

std::vector<Uuid> ids_of(const std::vector<chat::ChatMessage>& rows) {
  std::vector<Uuid> ids;
  ids.reserve(rows.size());
  for (const auto& row : rows) {
    ids.push_back(row.id);
  }
  return ids;
}

// The id of `session`, or nil for none.
Uuid id_of(const std::optional<chat::ChatSession>& session) {
  return session.value_or(chat::ChatSession{}).id;
}

asio::awaitable<void> sessions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid instance = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid other_instance = id("00000000-0000-0000-0000-0000000000b2");

  const Value demo{{"is_demo", true}};
  const auto made =
      (co_await chat::create_session_with_metadata(pool, user, instance, demo, "text")).value();
  CHECK(made.user_id == user);
  CHECK(made.instance_id == instance);
  CHECK_FALSE(made.is_converted);
  CHECK(made.metadata == demo);
  CHECK(made.channel == "text");
  CHECK_FALSE(made.title.has_value());
  CHECK_FALSE(made.classified_at.has_value());
  CHECK_FALSE(made.classification_claimed_at.has_value());
  CHECK(made.created_at == made.last_active_at);
  const auto got = (co_await chat::get_session(pool, made.id)).value();
  CHECK(got == made);

  const auto older =
      (co_await chat::create_session_with_metadata(pool, user, instance, Value::object(), "text"))
          .value();
  const auto voice =
      (co_await chat::create_session_with_metadata(pool, user, instance, Value::object(), "voice"))
          .value();
  co_await run_script(pool, std::format("UPDATE engine.chat_sessions SET last_active_at = "
                                        "'2026-01-01T00:00:00Z' WHERE id = '{}';"
                                        "UPDATE engine.chat_sessions SET last_active_at = "
                                        "'2026-02-01T00:00:00Z' WHERE id = '{}';",
                                        older.id.to_string(), made.id.to_string()));

  const auto resumed = (co_await chat::resume_latest_session(pool, user, instance, "text")).value();
  const auto resumed_row = resumed.value_or(chat::ChatSession{});
  CHECK(resumed_row.id == made.id);
  CHECK(resumed_row.metadata == demo);
  CHECK(resumed_row.last_active_at > at("2026-02-01T00:00:00Z"));
  const auto resumed_voice =
      (co_await chat::resume_latest_session(pool, user, instance, "voice")).value();
  CHECK(id_of(resumed_voice) == voice.id);
  const auto none =
      (co_await chat::resume_latest_session(pool, user, other_instance, "text")).value();
  CHECK(none == std::nullopt);

  co_await run_script(pool, std::format("UPDATE engine.chat_sessions SET archived = true "
                                        "WHERE id = '{}'",
                                        made.id.to_string()));
  const auto archived = (co_await chat::get_session(pool, made.id)).value();
  CHECK(archived == std::nullopt);
  const auto after_archive =
      (co_await chat::resume_latest_session(pool, user, instance, "text")).value();
  CHECK(id_of(after_archive) == older.id);
}

// Two sessions: `...d1` with five rows, `m3` and `m4` sent at the same instant, and `...d2` with
// one.
constexpr std::string_view HISTORY = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1'),
  ('00000000-0000-0000-0000-0000000000d2', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1');
INSERT INTO engine.llm_generations (generation_id, task, model) VALUES ('g-1', 'chat', 'm');
INSERT INTO engine.chat_messages
  (id, session_id, role, content, sent_at, client_msg_id, metadata, pre_filter_content)
VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d1', 'user', 'one',
   '2026-12-01T00:00:01Z', 'c-1', '{"tip": 2}', 'one, rewritten');
INSERT INTO engine.chat_messages
  (id, session_id, role, content, sent_at, user_message_id, truncated, generation_id,
   assistant_action_type, read_at, reaction, reacted_at)
VALUES
  ('00000000-0000-0000-0000-000000000002', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'two', '2026-12-01T00:00:02Z', '00000000-0000-0000-0000-000000000001', true, 'g-1', 'reply',
   '2026-12-01T00:00:09Z', '👍', '2026-12-01T00:00:08Z');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, channel) VALUES
  ('00000000-0000-0000-0000-000000000003', '00000000-0000-0000-0000-0000000000d1', 'user',
   'three', '2026-12-01T00:00:03Z', NULL),
  ('00000000-0000-0000-0000-000000000004', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'four', '2026-12-01T00:00:03Z', 'product_qa'),
  ('00000000-0000-0000-0000-000000000005', '00000000-0000-0000-0000-0000000000d1', 'user',
   'five', '2026-12-01T00:00:05Z', NULL),
  ('00000000-0000-0000-0000-000000000006', '00000000-0000-0000-0000-0000000000d2', 'user',
   'other', '2026-12-01T00:00:04Z', NULL);
)";

asio::awaitable<void> history(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(HISTORY));
  const Uuid s = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid t = id("00000000-0000-0000-0000-0000000000d2");
  const Uuid m1 = id("00000000-0000-0000-0000-000000000001");
  const Uuid m2 = id("00000000-0000-0000-0000-000000000002");
  const Uuid m3 = id("00000000-0000-0000-0000-000000000003");
  const Uuid m4 = id("00000000-0000-0000-0000-000000000004");
  const Uuid m5 = id("00000000-0000-0000-0000-000000000005");
  const Uuid m6 = id("00000000-0000-0000-0000-000000000006");

  const auto newest = (co_await chat::history(pool, s, 1, 0)).value();
  CHECK(ids_of(newest) == std::vector{m5});
  const auto paged = (co_await chat::history(pool, s, 2, 3)).value();
  CHECK(ids_of(paged) == std::vector{m1, m2});
  const auto past_end = (co_await chat::history(pool, s, 10, 5)).value();
  CHECK(past_end.empty());

  const auto up_to_m3 = (co_await chat::history_up_to(pool, s, m3, 2)).value();
  CHECK(ids_of(up_to_m3) == std::vector{m2, m3});
  const auto up_to_m4 = (co_await chat::history_up_to(pool, s, m4, 10)).value();
  CHECK(ids_of(up_to_m4) == std::vector{m1, m2, m3, m4});
  const auto foreign_anchor = (co_await chat::history_up_to(pool, s, m6, 10)).value();
  CHECK(foreign_anchor.empty());

  const auto one = (co_await chat::message_by_id_in_session(pool, s, m1)).value();
  CHECK(one == chat::ChatMessage{
                   .id = m1,
                   .session_id = s,
                   .role = "user",
                   .content = "one",
                   .sent_at = at("2026-12-01T00:00:01Z"),
                   .client_msg_id = "c-1",
                   .ghost_decision = false,
                   .user_message_id = std::nullopt,
                   .continues_from_message_id = std::nullopt,
                   .truncated = false,
                   .generation_id = std::nullopt,
                   .assistant_action_type = std::nullopt,
                   .channel = std::nullopt,
                   .pre_filter_content = "one, rewritten",
                   .metadata = Value{{"tip", 2}},
                   .read_at = std::nullopt,
                   .speaker_session_id = std::nullopt,
                   .reaction = std::nullopt,
                   .reacted_at = std::nullopt,
               });
  const auto two = (co_await chat::message_by_id_in_session(pool, s, m2)).value();
  CHECK(two == chat::ChatMessage{
                   .id = m2,
                   .session_id = s,
                   .role = "assistant",
                   .content = "two",
                   .sent_at = at("2026-12-01T00:00:02Z"),
                   .client_msg_id = std::nullopt,
                   .ghost_decision = false,
                   .user_message_id = m1,
                   .continues_from_message_id = std::nullopt,
                   .truncated = true,
                   .generation_id = "g-1",
                   .assistant_action_type = "reply",
                   .channel = std::nullopt,
                   .pre_filter_content = std::nullopt,
                   .metadata = std::nullopt,
                   .read_at = at("2026-12-01T00:00:09Z"),
                   .speaker_session_id = std::nullopt,
                   .reaction = "👍",
                   .reacted_at = at("2026-12-01T00:00:08Z"),
               });
  const auto elsewhere = (co_await chat::message_by_id_in_session(pool, t, m2)).value();
  CHECK(elsewhere == std::nullopt);
}

// `...e1`: user rows `u1`, `u2` and `u3`; the user's reaction on `a1` and hers on `u1` fall before
// `u2`, `a2`'s is on a `product_qa` row, and `a3`'s falls before `u3`.
constexpr std::string_view REACTIONS = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1');
INSERT INTO engine.chat_messages
  (id, session_id, role, content, sent_at, channel, pre_filter_content, metadata, reaction,
   reacted_at)
VALUES
  ('00000000-0000-0000-0000-000000000011', '00000000-0000-0000-0000-0000000000e1', 'user', 'u1',
   '2026-12-01T10:00:01Z', NULL, 'u1, rewritten', '{"action": {}, "image_url": "x"}', '😂',
   '2026-12-01T10:00:04Z'),
  ('00000000-0000-0000-0000-000000000012', '00000000-0000-0000-0000-0000000000e1', 'assistant',
   'a1', '2026-12-01T10:00:02Z', NULL, ' ', '{"image": {}}', '❤️', '2026-12-01T10:00:03Z'),
  ('00000000-0000-0000-0000-000000000013', '00000000-0000-0000-0000-0000000000e1', 'assistant',
   'a2', '2026-12-01T10:00:03Z', 'product_qa', NULL, NULL, '👍', '2026-12-01T10:00:04.5Z'),
  ('00000000-0000-0000-0000-000000000014', '00000000-0000-0000-0000-0000000000e1', 'user', 'u2',
   '2026-12-01T10:00:05Z', NULL, ' ', NULL, NULL, NULL),
  ('00000000-0000-0000-0000-000000000015', '00000000-0000-0000-0000-0000000000e1', 'assistant',
   'a3', '2026-12-01T10:00:06Z', NULL, NULL, NULL, '🔥', '2026-12-01T10:00:07Z'),
  ('00000000-0000-0000-0000-000000000016', '00000000-0000-0000-0000-0000000000e1', 'user', 'u3',
   '2026-12-01T10:00:08Z', NULL, NULL, NULL, NULL, NULL);
)";

asio::awaitable<void> reactions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(REACTIONS));
  const Uuid r = id("00000000-0000-0000-0000-0000000000e1");
  const Uuid u1 = id("00000000-0000-0000-0000-000000000011");
  const Uuid u2 = id("00000000-0000-0000-0000-000000000014");
  const Uuid u3 = id("00000000-0000-0000-0000-000000000016");
  const Uuid unknown = id("00000000-0000-0000-0000-0000000000d1");

  const auto before_u2 = (co_await chat::reactions_since_previous_user_row(pool, r, u2)).value();
  CHECK(before_u2 == std::vector<chat::ReactedMessage>{
                         {
                             .role = "assistant",
                             .content = "a1",
                             .is_image = true,
                             .is_action = false,
                             .has_image_url = false,
                             .reaction = "❤️",
                         },
                         {
                             .role = "user",
                             .content = "u1, rewritten",
                             .is_image = false,
                             .is_action = true,
                             .has_image_url = true,
                             .reaction = "😂",
                         },
                     });
  const auto before_u3 = (co_await chat::reactions_since_previous_user_row(pool, r, u3)).value();
  CHECK(before_u3 == std::vector<chat::ReactedMessage>{
                         {
                             .role = "assistant",
                             .content = "a3",
                             .is_image = false,
                             .is_action = false,
                             .has_image_url = false,
                             .reaction = "🔥",
                         },
                     });
  const auto before_u1 = (co_await chat::reactions_since_previous_user_row(pool, r, u1)).value();
  CHECK(before_u1.empty());
  const auto foreign =
      (co_await chat::reactions_since_previous_user_row(pool, unknown, u2)).value();
  CHECK(foreign.empty());
}

// `...f1` with a date whose sub-session is `...f2`; `...f3` is another session.
constexpr std::string_view ACTIONS = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text'),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity'),
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text');
INSERT INTO engine.activities (session_id, sub_session_id, duration, place, content) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000f2', 'short',
   'park', 'walk');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, channel, metadata)
VALUES
  ('00000000-0000-0000-0000-000000000021', '00000000-0000-0000-0000-0000000000f1', 'user', 'p1',
   '2026-12-01T00:00:01Z', NULL, '{"n": 1}'),
  ('00000000-0000-0000-0000-000000000022', '00000000-0000-0000-0000-0000000000f1', 'assistant',
   'p2', '2026-12-01T00:00:02Z', NULL, '{"n": 9}'),
  ('00000000-0000-0000-0000-000000000023', '00000000-0000-0000-0000-0000000000f2', 'user', 'q1',
   '2026-12-01T00:00:03Z', NULL, '{"n": 2}'),
  ('00000000-0000-0000-0000-000000000024', '00000000-0000-0000-0000-0000000000f1', 'user', 'p3',
   '2026-12-01T00:00:04Z', 'voice', '{"n": 9}'),
  ('00000000-0000-0000-0000-000000000025', '00000000-0000-0000-0000-0000000000f1', 'user', 'p4',
   '2026-12-01T00:00:05Z', NULL, NULL),
  ('00000000-0000-0000-0000-000000000026', '00000000-0000-0000-0000-0000000000f3', 'user', 't1',
   '2026-12-01T00:00:00Z', NULL, '{"n": 9}');
)";

asio::awaitable<void> actions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ACTIONS));
  const Uuid p = id("00000000-0000-0000-0000-0000000000f1");
  const Uuid q1 = id("00000000-0000-0000-0000-000000000023");
  const Uuid t1 = id("00000000-0000-0000-0000-000000000026");
  using Rows = std::vector<std::optional<Value>>;

  const auto newest = (co_await chat::user_action_metadata(pool, p, std::nullopt, 10)).value();
  CHECK(newest == Rows{std::nullopt, Value{{"n", 2}}, Value{{"n", 1}}});
  const auto limited = (co_await chat::user_action_metadata(pool, p, std::nullopt, 2)).value();
  CHECK(limited == Rows{std::nullopt, Value{{"n", 2}}});
  const auto before_q1 = (co_await chat::user_action_metadata(pool, p, q1, 10)).value();
  CHECK(before_q1 == Rows{Value{{"n", 1}}});
  const auto foreign_anchor = (co_await chat::user_action_metadata(pool, p, t1, 10)).value();
  CHECK(foreign_anchor.empty());
}

// `upsert_user_message_in_tx` of "hi" from a user, in a transaction of its own.
asio::awaitable<chat::UpsertUserOutcome> upsert(Pool pool, Uuid session, std::string client_msg_id,
                                                std::optional<Value> metadata) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*connection);
  REQUIRE(begun.has_value());
  auto outcome =
      (co_await chat::upsert_user_message_in_tx(
           *connection, session, "hi", std::move(client_msg_id), "user", std::move(metadata)))
          .value();
  const auto committed = co_await eros::store::commit(*connection);
  REQUIRE(committed.has_value());
  co_return outcome;
}

// Sessions `...d1` and `...d2`, last active long ago, and a generation `g-1`.
constexpr std::string_view SESSION_D1 = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, last_active_at) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', '2026-01-01T00:00:00Z'),
  ('00000000-0000-0000-0000-0000000000d2', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', '2026-01-01T00:00:00Z');
INSERT INTO engine.llm_generations (generation_id, task, model, usage)
VALUES ('g-1', 'chat', 'vendor/model', '{"total_tokens": 3}');
)";

// Whether session `...d1` was active since its seeded `last_active_at`.
constexpr std::string_view BUMPED = "SELECT last_active_at > '2026-01-01T00:00:00Z' FROM "
                                    "engine.chat_sessions WHERE id = "
                                    "'00000000-0000-0000-0000-0000000000d1'";

chat::AssistantInsert reply(Uuid row, std::string content) {
  return chat::AssistantInsert{
      .id = row,
      .content = std::move(content),
      .assistant_action_type = "reply",
      .continues_from_message_id = std::nullopt,
      .truncated = false,
      .generation_id = std::nullopt,
      .filter_audit = std::nullopt,
      .metadata = std::nullopt,
      .llm_attempts = std::nullopt,
      .gateway_errors = std::nullopt,
      .speaker_session_id = std::nullopt,
  };
}

asio::awaitable<void> upserts(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SESSION_D1));
  const Uuid s = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid t = id("00000000-0000-0000-0000-0000000000d2");

  const std::optional<Value> tip{Value{{"tip", 1}}};
  const auto inserted = co_await upsert(pool, s, "c-1", tip);
  const auto* fresh = std::get_if<chat::UpsertUserOutcome::Inserted>(&inserted.value);
  REQUIRE(fresh != nullptr);
  const Uuid user_row = fresh->message_id;
  const auto stored = (co_await chat::message_by_id_in_session(pool, s, user_row)).value();
  const auto stored_row = stored.value_or(chat::ChatMessage{});
  CHECK(stored_row.id == user_row);
  CHECK(stored_row.role == "user");
  CHECK(stored_row.content == "hi");
  CHECK(stored_row.client_msg_id == "c-1");
  CHECK(stored_row.metadata == tip);
  const bool bumped = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK(bumped);

  const auto without_metadata = co_await upsert(pool, s, "c-2", std::nullopt);
  const auto* second = std::get_if<chat::UpsertUserOutcome::Inserted>(&without_metadata.value);
  REQUIRE(second != nullptr);
  const auto second_row =
      (co_await chat::message_by_id_in_session(pool, s, second->message_id)).value();
  CHECK(second_row.value_or(chat::ChatMessage{}).id == second->message_id);
  CHECK(second_row.value_or(chat::ChatMessage{}).metadata == std::nullopt);

  const bool has_first = (co_await chat::has_user_message(pool, s, "c-1")).value();
  CHECK(has_first);
  const bool has_unsent = (co_await chat::has_user_message(pool, s, "c-3")).value();
  CHECK_FALSE(has_unsent);
  const bool has_elsewhere = (co_await chat::has_user_message(pool, t, "c-1")).value();
  CHECK_FALSE(has_elsewhere);

  const std::optional<Value> other_tip{Value{{"tip", 5}}};
  const auto in_progress = co_await upsert(pool, s, "c-1", other_tip);
  CHECK(in_progress ==
        chat::UpsertUserOutcome{chat::UpsertUserOutcome::DuplicateInProgress{user_row}});

  co_await run_script(pool, std::format("UPDATE engine.chat_messages SET ghost_decision = true "
                                        "WHERE id = '{}'",
                                        user_row.to_string()));
  const auto ghost = co_await upsert(pool, s, "c-1", std::nullopt);
  CHECK(ghost == chat::UpsertUserOutcome{chat::UpsertUserOutcome::Replay{
                     .user_message_id = user_row,
                     .ghost = true,
                     .assistant_chain = {},
                 }});

  const Uuid first = id("00000000-0000-0000-0000-00000000aa01");
  const Uuid second_reply = id("00000000-0000-0000-0000-00000000aa02");
  std::vector<chat::AssistantInsert> replies{reply(first, "hello"), reply(second_reply, "again")};
  replies[0].generation_id = "g-1";
  replies[0].metadata = Value{{"prompt_traits", Value::array()}};
  replies[1].continues_from_message_id = first;
  replies[1].truncated = true;
  const auto batch = co_await chat::insert_assistant_batch(pool, s, user_row, std::move(replies));
  REQUIRE(batch.has_value());

  // A replay answers from the assistant rows even when the user row carries the ghost flag.
  auto replay = co_await upsert(pool, s, "c-1", std::nullopt);
  auto* replayed = std::get_if<chat::UpsertUserOutcome::Replay>(&replay.value);
  REQUIRE(replayed != nullptr);
  CHECK(replayed->user_message_id == user_row);
  CHECK_FALSE(replayed->ghost);
  auto& chain = replayed->assistant_chain;
  REQUIRE(chain.size() == 2);
  // Both rows were stamped in one transaction, so `sent_at` does not order them.
  std::ranges::sort(chain, {}, [](const chat::ReplayMessage& m) { return m.msg.id; });
  const auto first_row = (co_await chat::message_by_id_in_session(pool, s, first)).value();
  CHECK(first_row == chain[0].msg);
  CHECK(chain[0].msg.content == "hello");
  CHECK(chain[0].msg.user_message_id == user_row);
  CHECK(chain[0].msg.generation_id == "g-1");
  CHECK(chain[0].msg.metadata == Value{{"prompt_traits", Value::array()}});
  CHECK(chain[0].model == "vendor/model");
  CHECK(chain[0].usage == Value{{"total_tokens", 3}});
  CHECK(chain[1].msg.continues_from_message_id == first);
  CHECK(chain[1].msg.truncated);
  CHECK(chain[1].model == std::nullopt);
  CHECK(chain[1].usage == std::nullopt);
}

using Audit = std::tuple<std::string, std::optional<std::string>, std::optional<std::string>,
                         std::optional<Value>, std::optional<std::string>,
                         std::optional<std::string>, std::optional<Value>, std::optional<Value>,
                         std::optional<Uuid>, std::optional<Uuid>>;

// The columns of an assistant row that `ChatMessage` leaves out, and its speaker and driver.
asio::awaitable<Audit> audit_of(Pool pool, Uuid row) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = (co_await pool.acquire()).value();
  co_return (co_await eros::store::query_as<Audit>(
                 "SELECT role, pre_filter_content, filter_model, filter_triggers, "
                 "f_client_msg_id, f_generation_id, llm_attempts, gateway_errors, "
                 "speaker_session_id, user_message_id FROM engine.chat_messages WHERE id = $1")
                 .bind(row)
                 .fetch_one(*connection))
      .value();
}

asio::awaitable<void> assistant_batch(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SESSION_D1));
  const Uuid s = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid t = id("00000000-0000-0000-0000-0000000000d2");
  const auto inserted = co_await upsert(pool, s, "c-1", std::nullopt);
  const auto* fresh = std::get_if<chat::UpsertUserOutcome::Inserted>(&inserted.value);
  REQUIRE(fresh != nullptr);
  const Uuid user_row = fresh->message_id;
  const std::string reset = "UPDATE engine.chat_sessions SET last_active_at = "
                            "'2026-01-01T00:00:00Z' WHERE id = "
                            "'00000000-0000-0000-0000-0000000000d1'";

  co_await run_script(pool, reset);
  std::vector<chat::AssistantInsert> none;
  const auto empty = co_await chat::insert_assistant_batch(pool, s, user_row, std::move(none));
  REQUIRE(empty.has_value());
  const bool bumped_by_nothing = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK_FALSE(bumped_by_nothing);

  const Uuid filtered = id("00000000-0000-0000-0000-00000000bb01");
  const Uuid triggered = id("00000000-0000-0000-0000-00000000bb02");
  std::vector<chat::AssistantInsert> rows{reply(filtered, "kept"), reply(triggered, "cut")};
  rows[0].generation_id = "g-1";
  rows[0].filter_audit = chat::FilterAudit{
      .pre_filter_content = "raw",
      .filter_model = "filter/model",
      .filter_triggers = Value(nullptr),
      .f_client_msg_id = "f-1",
      .f_generation_id = std::nullopt,
  };
  rows[0].llm_attempts = Value::array({Value{{"model", "a"}}});
  rows[0].gateway_errors = Value::array({Value{{"status", 502}}});
  rows[1].filter_audit = chat::FilterAudit{
      .pre_filter_content = "raw 2",
      .filter_model = "filter/model",
      .filter_triggers = Value{{"rule", 1}},
      .f_client_msg_id = "f-2",
      .f_generation_id = "g-1",
  };
  rows[1].speaker_session_id = t;
  const auto batch = co_await chat::insert_assistant_batch(pool, s, user_row, std::move(rows));
  REQUIRE(batch.has_value());
  const bool bumped = co_await scalar<bool>(pool, std::string(BUMPED));
  CHECK(bumped);

  const Audit filtered_audit = co_await audit_of(pool, filtered);
  CHECK(filtered_audit == Audit{"assistant", "raw", "filter/model", std::nullopt, "f-1",
                                std::nullopt, Value::array({Value{{"model", "a"}}}),
                                Value::array({Value{{"status", 502}}}), std::nullopt, user_row});
  const Audit triggered_audit = co_await audit_of(pool, triggered);
  CHECK(triggered_audit == Audit{"assistant", "raw 2", "filter/model", Value{{"rule", 1}}, "f-2",
                                 "g-1", std::nullopt, std::nullopt, t, user_row});
}

} // namespace

TEST_CASE("repo_chat::create_get_and_resume_sessions", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, sessions(database.url()));
}

TEST_CASE("repo_chat::history_windows_and_lookup", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, history(database.url()));
}

TEST_CASE("repo_chat::reactions_since_previous_user_row", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reactions(database.url()));
}

TEST_CASE("repo_chat::user_action_metadata_spans_sub_sessions", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, actions(database.url()));
}

TEST_CASE("repo_chat::upsert_user_message_in_tx_outcomes", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, upserts(database.url()));
}

TEST_CASE("repo_chat::insert_assistant_batch_writes_rows", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, assistant_batch(database.url()));
}
