// SPDX-License-Identifier: MIT
#include "eros/store/repo/image_events.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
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
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace image_events = eros::store::repo::image_events;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using image_events::LastWorn;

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
   '2026-11-28T12:00:00Z');
INSERT INTO engine.llm_generations (generation_id, task) VALUES ('gen-1', 'seed');
)";

// The moment the `last_worn` tests count back from, the `sent_at` of message `...f1`.
constexpr std::string_view NOON = "2026-11-28T12:00:00Z";

// A picture of instance `...{instance}` in session `...{session}`, `minutes` before noon.
asio::awaitable<void> picture(Pool pool, std::string_view instance, std::string_view session,
                              std::string minutes, std::string inputs) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await run_script(
      pool, std::format("INSERT INTO engine.chat_images_events (source, user_id, instance_id, "
                        "session_id, status, inputs, attempts, created_at) VALUES "
                        "('chat_reply_image', '00000000-0000-0000-0000-0000000000c1', "
                        "'00000000-0000-0000-0000-0000000000{}', "
                        "'00000000-0000-0000-0000-0000000000{}', 'ok', '{}', 1, "
                        "'2026-11-28T12:00:00Z'::timestamptz - interval '{} minutes')",
                        instance, session, inputs, minutes));
}

asio::awaitable<std::optional<LastWorn>> worn_at_noon(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await ok(image_events::last_worn(pool, id("00000000-0000-0000-0000-0000000000b1"),
                                                std::nullopt, at(NOON), 45));
}

asio::awaitable<void> last_worn(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  const Uuid unknown = id("00000000-0000-0000-0000-0000000000ff");

  // Outside the window, at the moment itself and after it: nothing.
  co_await picture(pool, "b1", "d1", "45.02", R"({"clothing": "coat"})");
  co_await picture(pool, "b1", "d1", "0", R"({"clothing": "robe"})");
  co_await picture(pool, "b1", "d1", "-5", R"({"clothing": "pyjamas"})");
  const auto outside = co_await worn_at_noon(pool);
  CHECK(outside == std::nullopt);

  // The lower edge is inclusive; a row without a source reads without one.
  co_await picture(pool, "b1", "d1", "45", R"({"clothing": "毛衣"})");
  const auto edge = co_await worn_at_noon(pool);
  CHECK(edge ==
        std::optional<LastWorn>(LastWorn{
            .clothing = "毛衣", .source = std::nullopt, .wear = std::nullopt, .minutes = 45}));

  // The newest wins, in any session of the instance; whole minutes, rounded down. A newer picture
  // of another instance is not hers, and a newer one with an empty slot is skipped.
  co_await picture(pool, "b1", "d2", "20.9",
                   R"({"clothing": "dress", "clothing_source": "steward"})");
  co_await picture(pool, "b1", "d1", "30", R"({"clothing": "shirt"})");
  co_await picture(pool, "b2", "d1", "10", R"({"clothing": "suit"})");
  co_await picture(pool, "b1", "d1", "5", R"({"clothing": "", "clothing_source": "engine"})");
  co_await picture(pool, "b1", "d1", "4", R"({"instruction": "no clothing key"})");
  const LastWorn dress{
      .clothing = "dress",
      .source = "steward",
      .wear = std::nullopt,
      .minutes = 20,
  };
  const auto newest = co_await worn_at_noon(pool);
  CHECK(newest == std::optional<LastWorn>(dress));

  // The message gives the moment, whatever `now` is; an unknown one falls back to `now`.
  const auto by_message =
      co_await ok(image_events::last_worn(pool, b1, message, at("2026-11-28T13:30:00Z"), 45));
  CHECK(by_message == std::optional<LastWorn>(dress));
  const auto no_now = co_await ok(image_events::last_worn(pool, b1, message, std::nullopt, 45));
  CHECK(no_now == std::optional<LastWorn>(dress));
  const auto fallback = co_await ok(image_events::last_worn(pool, b1, unknown, at(NOON), 45));
  CHECK(fallback == std::optional<LastWorn>(dress));
  // With no `now` either there is no moment, so no row.
  const auto gone = co_await ok(image_events::last_worn(pool, b1, unknown, std::nullopt, 45));
  CHECK(gone == std::nullopt);
  const auto neither =
      co_await ok(image_events::last_worn(pool, b1, std::nullopt, std::nullopt, 45));
  CHECK(neither == std::nullopt);

  // A `wear` row is the last picture even with its slot empty.
  co_await picture(pool, "b1", "d1", "3", R"({"clothing": "", "wear": "favorite"})");
  const auto wear = co_await worn_at_noon(pool);
  CHECK(wear == std::optional<LastWorn>(LastWorn{
                    .clothing = "", .source = std::nullopt, .wear = "favorite", .minutes = 3}));
}

using Composed =
    std::tuple<std::string, Uuid, std::optional<Uuid>, std::optional<Uuid>, std::string, Value,
               std::optional<std::string>, std::optional<std::string>, std::optional<std::string>,
               std::optional<std::string>, std::optional<std::string>, std::int16_t,
               std::optional<std::string>, std::optional<Value>, std::optional<Value>>;

asio::awaitable<void> composes(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid instance = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid other = id("00000000-0000-0000-0000-0000000000d2");
  const Value inputs{{"current_state", "在坐火车"}, {"intimacy", ""}};
  const Value attempts = Value::array({Value{{"status", 503}}});
  const Uuid full =
      co_await ok(image_events::record(pool, image_events::ImageComposeEventInsert{
                                                 .source = "chat_reply_text_image",
                                                 .user_id = user,
                                                 .instance_id = instance,
                                                 .session_id = session,
                                                 .status = "ok",
                                                 .inputs = inputs,
                                                 .subject = "she waves",
                                                 .caption = "火车上",
                                                 .composed_prompt = "photo, she waves",
                                                 .variant = "raw",
                                                 .generation_id = "gen-1",
                                                 .attempts = 2,
                                                 .last_failure = std::nullopt,
                                                 .llm_attempts = std::optional<Value>(attempts),
                                                 .gateway_errors = std::nullopt,
                                             }));
  const Uuid bare = co_await ok(image_events::record(pool, image_events::ImageComposeEventInsert{
                                                               .source = "event",
                                                               .user_id = user,
                                                               .session_id = session,
                                                               .status = "exhausted",
                                                               .inputs = Value::object(),
                                                               .attempts = 1,
                                                               .last_failure = "timeout",
                                                           }));

  const std::string columns =
      "SELECT source, user_id, instance_id, session_id, status, inputs, subject, caption, "
      "composed_prompt, variant, generation_id, attempts, last_failure, llm_attempts, "
      "gateway_errors FROM engine.chat_images_events WHERE id = '";
  const auto stored = co_await row<Composed>(pool, columns + full.to_string() + "'");
  CHECK(stored == Composed{"chat_reply_text_image", user, instance, session, "ok", inputs,
                           "she waves", "火车上", "photo, she waves", "raw", "gen-1",
                           std::int16_t{2}, std::nullopt, std::optional<Value>(attempts),
                           std::nullopt});
  const auto failed = co_await row<Composed>(pool, columns + bare.to_string() + "'");
  CHECK(failed == Composed{"event", user, std::nullopt, session, "exhausted", Value::object(),
                           std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                           std::int16_t{1}, "timeout", std::nullopt, std::nullopt});

  // Both reads are scoped to the session that owns the event.
  const auto prompt = co_await ok(image_events::composed_prompt_in_session(pool, full, session));
  CHECK(prompt == std::optional<std::string>("photo, she waves"));
  const auto elsewhere = co_await ok(image_events::composed_prompt_in_session(pool, full, other));
  CHECK(elsewhere == std::nullopt);
  const auto unset = co_await ok(image_events::composed_prompt_in_session(pool, bare, session));
  CHECK(unset == std::nullopt);
  const auto given = co_await ok(image_events::inputs_in_session(pool, full, session));
  CHECK(must(given) == inputs);
  const auto not_given = co_await ok(image_events::inputs_in_session(pool, full, other));
  CHECK_FALSE(not_given.has_value());
  const auto unknown = co_await ok(
      image_events::inputs_in_session(pool, id("00000000-0000-0000-0000-0000000000ff"), session));
  CHECK_FALSE(unknown.has_value());

  const auto refused = co_await image_events::record(pool, image_events::ImageComposeEventInsert{
                                                               .source = "not_a_real_source",
                                                               .user_id = user,
                                                               .status = "ok",
                                                               .inputs = Value::object(),
                                                           });
  REQUIRE_FALSE(refused.has_value());
  CHECK(refused.error().kind == eros::store::ErrorKind::Database);
}

using Described =
    std::tuple<Uuid, std::optional<Uuid>, std::optional<Uuid>, std::string, std::string,
               std::optional<Value>, std::optional<std::string>, std::int16_t,
               std::optional<std::string>, std::optional<Value>, std::optional<Value>>;

asio::awaitable<void> describes(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(SEEDS));
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid session = id("00000000-0000-0000-0000-0000000000d1");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  const Value vision{{"description", "a cat on a sofa"}};
  const Value gateway = Value::array({Value{{"code", 502}}});
  const auto done =
      co_await image_events::record(pool, image_events::ChatVisionEventInsert{
                                              .user_id = user,
                                              .session_id = session,
                                              .message_id = message,
                                              .status = "ok",
                                              .image_url = "https://example.invalid/a.jpg",
                                              .vision = std::optional<Value>(vision),
                                              .generation_id = "gen-1",
                                              .attempts = 1,
                                              .last_failure = std::nullopt,
                                              .llm_attempts = std::nullopt,
                                              .gateway_errors = std::optional<Value>(gateway),
                                          });
  REQUIRE(done.has_value());
  const auto none =
      co_await image_events::record(pool, image_events::ChatVisionEventInsert{
                                              .user_id = user,
                                              .session_id = session,
                                              .message_id = message,
                                              .status = "not_configured",
                                              .image_url = "https://example.invalid/b.jpg",
                                          });
  REQUIRE(none.has_value());

  const std::string columns =
      "SELECT user_id, session_id, message_id, status, image_url, vision, generation_id, attempts, "
      "last_failure, llm_attempts, gateway_errors FROM engine.chat_vision_events ";
  const auto stored = co_await row<Described>(pool, columns + "WHERE status = 'ok'");
  CHECK(stored == Described{user, session, message, "ok", "https://example.invalid/a.jpg",
                            std::optional<Value>(vision), "gen-1", std::int16_t{1}, std::nullopt,
                            std::nullopt, std::optional<Value>(gateway)});
  const auto bare = co_await row<Described>(pool, columns + "WHERE status <> 'ok'");
  CHECK(bare == Described{user, session, message, "not_configured", "https://example.invalid/b.jpg",
                          std::nullopt, std::nullopt, std::int16_t{0}, std::nullopt, std::nullopt,
                          std::nullopt});
}

} // namespace

TEST_CASE("repo_image_events::last_worn", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, last_worn(database.url()));
}

TEST_CASE("repo_image_events::record_and_reads_in_session", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, composes(database.url()));
}

TEST_CASE("repo_image_events::record_vision", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, describes(database.url()));
}
