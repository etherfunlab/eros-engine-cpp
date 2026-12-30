// SPDX-License-Identifier: MIT
#include "eros/store/repo/video_events.hpp"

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
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace video_events = eros::store::repo::video_events;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

// What `operation` answers; its error fails the test.
template <class T>
asio::awaitable<T> ok(asio::awaitable<std::expected<T, eros::store::Error>> operation) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await std::move(operation);
  if (!answer) {
    FAIL(eros::store::to_string(answer.error()));
  }
  co_return std::move(*answer);
}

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

constexpr std::string_view ARCHIVE_D1 =
    "UPDATE engine.chat_sessions SET archived = true WHERE id = "
    "'00000000-0000-0000-0000-0000000000d1'";

video_events::VideoEventFinish turns() {
  return {.status = "ok", .prompt = "she turns", .generation_id = "gen-1", .attempts = 1};
}

// The status of the job `job` of message `...f1`, read by `get`.
asio::awaitable<std::string> status(Pool pool, Uuid job) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto event =
      co_await ok(video_events::get(pool, job, id("00000000-0000-0000-0000-0000000000f1")));
  co_return event ? event->status : "none";
}

using Outcome = std::tuple<Value, std::optional<std::string>, std::int16_t, std::optional<Value>,
                           std::optional<Value>, bool>;
constexpr std::string_view OUTCOME =
    "SELECT inputs, generation_id, attempts, llm_attempts, gateway_errors, "
    "COALESCE(finished_at >= created_at, false) FROM engine.chat_video_events";

asio::awaitable<void> finishes_once(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid other = id("00000000-0000-0000-0000-0000000000d2");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  const Value inputs{{"said", "看我"}, {"image_attached", true}};
  const auto inserted =
      co_await ok(video_events::insert_pending_if_live(pool, session, message, inputs));
  const Uuid job = must(inserted);

  const auto pending = co_await ok(video_events::get(pool, job, message));
  CHECK(must(pending).id == job);
  CHECK(must(pending).message_id == message);
  CHECK(must(pending).status == "pending");
  CHECK(must(pending).prompt == std::nullopt);
  CHECK(must(pending).last_failure == std::nullopt);
  CHECK(must(pending).finished_at == std::nullopt);
  const auto of_another =
      co_await ok(video_events::get(pool, job, id("00000000-0000-0000-0000-0000000000f2")));
  CHECK_FALSE(of_another.has_value());

  // Another live session does not end it.
  const bool through_another = co_await ok(video_events::finish_if_live(pool, other, job, turns()));
  CHECK_FALSE(through_another);
  const auto still = co_await status(pool, job);
  CHECK(still == "pending");

  const bool finished = co_await ok(video_events::finish_if_live(pool, session, job, turns()));
  CHECK(finished);
  // The first outcome stands.
  const bool again = co_await ok(video_events::finish_if_live(pool, session, job,
                                                              video_events::VideoEventFinish{
                                                                  .status = "exhausted",
                                                                  .attempts = 2,
                                                                  .last_failure = "empty",
                                                              }));
  CHECK_FALSE(again);
  const auto done = co_await ok(video_events::get(pool, job, message));
  CHECK(must(done).status == "ok");
  CHECK(must(done).prompt == std::optional<std::string>("she turns"));
  CHECK(must(done).last_failure == std::nullopt);
  CHECK(must(done).created_at == must(pending).created_at);
  const auto stored = co_await row<Outcome>(pool, std::string(OUTCOME));
  CHECK(stored == Outcome{inputs, "gen-1", std::int16_t{1}, std::nullopt, std::nullopt, true});

  // The job goes with its message, and a late end lands on nothing.
  co_await run_script(pool, "DELETE FROM engine.chat_messages WHERE id = "
                            "'00000000-0000-0000-0000-0000000000f1'");
  const auto gone = co_await status(pool, job);
  CHECK(gone == "none");
  const bool late = co_await ok(video_events::finish_if_live(pool, session, job, turns()));
  CHECK_FALSE(late);
}

asio::awaitable<void> exhausts(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  const Value attempts = Value::array({Value{{"status", 503}}});
  const Value gateway = Value::array({Value{{"code", 502}}});
  const auto inserted =
      co_await ok(video_events::insert_pending_if_live(pool, session, message, Value::object()));
  const Uuid job = must(inserted);
  const bool finished =
      co_await ok(video_events::finish_if_live(pool, session, job,
                                               video_events::VideoEventFinish{
                                                   .status = "exhausted",
                                                   .attempts = 2,
                                                   .last_failure = "upstream_error",
                                                   .llm_attempts = std::optional<Value>(attempts),
                                                   .gateway_errors = std::optional<Value>(gateway),
                                               }));
  CHECK(finished);
  const auto event = co_await ok(video_events::get(pool, job, message));
  CHECK(must(event).status == "exhausted");
  CHECK(must(event).prompt == std::nullopt);
  CHECK(must(event).last_failure == std::optional<std::string>("upstream_error"));
  CHECK(must(event).finished_at.has_value());
  const auto stored = co_await row<Outcome>(pool, std::string(OUTCOME));
  CHECK(stored == Outcome{Value::object(), std::nullopt, std::int16_t{2},
                          std::optional<Value>(attempts), std::optional<Value>(gateway), true});
}

asio::awaitable<void> skips_a_session_that_is_not_live(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid other = id("00000000-0000-0000-0000-0000000000d2");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  // The message must be the session's.
  const auto misplaced =
      co_await ok(video_events::insert_pending_if_live(pool, other, message, Value::object()));
  CHECK(misplaced == std::nullopt);
  const auto inserted =
      co_await ok(video_events::insert_pending_if_live(pool, session, message, Value::object()));
  const Uuid job = must(inserted);

  co_await run_script(pool, std::string(ARCHIVE_D1));
  const bool archived = co_await ok(video_events::finish_if_live(pool, session, job, turns()));
  CHECK_FALSE(archived);
  const auto refused =
      co_await ok(video_events::insert_pending_if_live(pool, session, message, Value::object()));
  CHECK(refused == std::nullopt);

  // The owner's erasure closes it as well.
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = false; "
                            "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', now())");
  const bool erased = co_await ok(video_events::finish_if_live(pool, session, job, turns()));
  CHECK_FALSE(erased);
  const auto erased_insert =
      co_await ok(video_events::insert_pending_if_live(pool, session, message, Value::object()));
  CHECK(erased_insert == std::nullopt);

  const auto still = co_await status(pool, job);
  CHECK(still == "pending");
  const auto count =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.chat_video_events");
  CHECK(count == 1);
}

} // namespace

TEST_CASE("repo_video_events::a_job_is_inserted_pending_and_finished_once", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, finishes_once(database.url()));
}

TEST_CASE("repo_video_events::an_exhausted_job_keeps_its_failures", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, exhausts(database.url()));
}

TEST_CASE("repo_video_events::writes_nothing_on_a_session_that_is_not_live", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, skips_a_session_that_is_not_live(database.url()));
}
