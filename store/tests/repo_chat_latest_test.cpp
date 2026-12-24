// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/scope.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
using eros::core::AffinityScope;
using eros::core::MemoryScope;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

using Scopes = std::optional<std::pair<MemoryScope, AffinityScope>>;

// User rows of `...d1` (two at one instant) and assistant rows carrying scopes: in `...d1` at
// 10:00, her life-choice ask at 11:00, and in the date sub-session `...d5` at 10:30.
constexpr std::string_view ROWS = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity');
INSERT INTO engine.activities (session_id, sub_session_id, duration, place, content) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000d5', 'short',
   'park', 'walk');
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, metadata) VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d1', 'user', 'a',
   '2026-12-01T09:00:00Z', NULL),
  ('00000000-0000-0000-0000-000000000002', '00000000-0000-0000-0000-0000000000d1', 'user', 'b',
   '2026-12-01T09:00:00Z', '{"user_timezone": "Asia/Tokyo"}'),
  ('00000000-0000-0000-0000-000000000003', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'c', '2026-12-01T10:00:00Z', '{"memory_scope": "none", "affinity_scope": {"warmth": false, "trust": true, "intrigue": false, "intimacy": false, "patience": false, "tension": false}}'),
  ('00000000-0000-0000-0000-000000000004', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'd', '2026-12-01T11:00:00Z',
   '{"memory_scope": "full", "affinity_scope": {"warmth": true, "trust": false, "intrigue": false, "intimacy": false, "patience": false, "tension": false}, "proactive": "life_choice"}'),
  ('00000000-0000-0000-0000-000000000005', '00000000-0000-0000-0000-0000000000d5', 'assistant',
   'e', '2026-12-01T10:30:00Z',
   '{"memory_scope": "relationship_only", "affinity_scope": {"warmth": false, "trust": false, "intrigue": false, "intimacy": true, "patience": false, "tension": true}}');
)";

asio::awaitable<Scopes> scopes(Pool pool, std::string_view session) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto read = co_await chat::latest_scopes(pool, id(session));
  REQUIRE(read.has_value());
  co_return *read;
}

asio::awaitable<void> latest(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const auto user =
      co_await chat::latest_user_message(pool, id("00000000-0000-0000-0000-0000000000d1"));
  REQUIRE(user.has_value());
  REQUIRE(user->has_value());
  CHECK(must(*user).id == id("00000000-0000-0000-0000-000000000002"));
  CHECK(must(*user).content == "b");
  const auto no_user =
      co_await chat::latest_user_message(pool, id("00000000-0000-0000-0000-0000000000d2"));
  REQUIRE(no_user.has_value());
  CHECK(*no_user == std::nullopt);

  // The date's row is the newest that counts; her life-choice ask is skipped.
  const Scopes found = co_await scopes(pool, "00000000-0000-0000-0000-0000000000d1");
  CHECK(found == Scopes(std::pair(MemoryScope::RelationshipOnly, AffinityScope{.warmth = false,
                                                                               .trust = false,
                                                                               .intrigue = false,
                                                                               .intimacy = true,
                                                                               .patience = false,
                                                                               .tension = true})));
  const Scopes none = co_await scopes(pool, "00000000-0000-0000-0000-0000000000d2");
  CHECK(none == std::nullopt);

  // A scope that does not parse reads as none.
  co_await run_script(pool, "UPDATE engine.chat_messages SET metadata = jsonb_set(metadata, "
                            "'{memory_scope}', '\"sometimes\"') WHERE id = "
                            "'00000000-0000-0000-0000-000000000005'");
  const Scopes unparsed = co_await scopes(pool, "00000000-0000-0000-0000-0000000000d1");
  CHECK(unparsed == std::nullopt);
  co_await run_script(pool, "DELETE FROM engine.chat_messages WHERE id = "
                            "'00000000-0000-0000-0000-000000000005'");
  const Scopes own = co_await scopes(pool, "00000000-0000-0000-0000-0000000000d1");
  CHECK(own == Scopes(std::pair(MemoryScope::None, AffinityScope{.warmth = false,
                                                                 .trust = true,
                                                                 .intrigue = false,
                                                                 .intimacy = false,
                                                                 .patience = false,
                                                                 .tension = false})));
}

// Only the session's user row is marked, and marking it again changes nothing.
asio::awaitable<void> ghosted(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const auto user = id("00000000-0000-0000-0000-000000000001");
  const auto assistant = id("00000000-0000-0000-0000-000000000003");
  for (const Uuid& marked : {user, user, assistant}) {
    const auto done = co_await chat::mark_user_message_ghosted(pool, marked);
    REQUIRE(done.has_value());
  }
  const auto rows = co_await scalar<std::string>(
      pool, "SELECT string_agg(id::text, ',') FROM engine.chat_messages WHERE ghost_decision");
  CHECK(rows == "00000000-0000-0000-0000-000000000001");
}

} // namespace

TEST_CASE("repo_chat::mark_user_message_ghosted", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, ghosted(database.url()));
}

TEST_CASE("repo_chat::latest_user_message_and_scopes", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, latest(database.url()));
}
