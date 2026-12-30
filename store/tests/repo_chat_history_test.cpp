// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat.hpp"

#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Assertions never hold a `co_await`: GCC 14 keeps the awaited result of an assertion's operand
// past its lifetime. Each result is awaited into a local first.

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
using eros::core::NeedLevel;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

// The message `...00NN`.
Uuid m(int n) { return id(std::format("00000000-0000-0000-0000-{:012}", n)); }
Uuid D1() { return id("00000000-0000-0000-0000-0000000000d1"); }
Uuid D2() { return id("00000000-0000-0000-0000-0000000000d2"); }

template <class Row> std::vector<Uuid> ids_of(const std::vector<Row>& rows) {
  std::vector<Uuid> ids;
  ids.reserve(rows.size());
  for (const auto& row : rows) {
    ids.push_back(row.id);
  }
  return ids;
}

// Six rows of `...d1`, `m2`, `m3` and `m4` sent at one instant, and one of `...d2`.
constexpr std::string_view ROWS = R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d1', 'user', 'a',
   '2026-12-01T00:00:01Z'),
  ('00000000-0000-0000-0000-000000000002', '00000000-0000-0000-0000-0000000000d1', 'user', 'b',
   '2026-12-01T00:00:02Z'),
  ('00000000-0000-0000-0000-000000000003', '00000000-0000-0000-0000-0000000000d1', 'user', 'c',
   '2026-12-01T00:00:02Z'),
  ('00000000-0000-0000-0000-000000000004', '00000000-0000-0000-0000-0000000000d1', 'user', 'd',
   '2026-12-01T00:00:02Z'),
  ('00000000-0000-0000-0000-000000000005', '00000000-0000-0000-0000-0000000000d1', 'user', 'e',
   '2026-12-01T00:00:03Z'),
  ('00000000-0000-0000-0000-000000000006', '00000000-0000-0000-0000-0000000000d1', 'user', 'f',
   '2026-12-01T00:00:04Z'),
  ('00000000-0000-0000-0000-000000000007', '00000000-0000-0000-0000-0000000000d2', 'user', 'g',
   '2026-12-01T00:00:02Z');
)";

using Page = std::optional<std::vector<Uuid>>;

Page page_of(const std::optional<std::vector<chat::ChatMessageSlim>>& rows) {
  return rows ? Page{ids_of(*rows)} : Page{};
}

asio::awaitable<Page> before(Pool pool, Uuid anchor, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto rows = co_await chat::history_slim_before(pool, D1(), anchor, limit);
  co_return page_of(rows.value());
}
asio::awaitable<Page> after(Pool pool, Uuid anchor, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto rows = co_await chat::history_slim_after(pool, D1(), anchor, limit);
  co_return page_of(rows.value());
}
asio::awaitable<Page> around(Pool pool, Uuid anchor, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto rows = co_await chat::history_slim_around(pool, D1(), anchor, limit);
  co_return page_of(rows.value());
}

asio::awaitable<void> slim_pages(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));

  const auto newest = (co_await chat::history_slim(pool, D1(), 2, 0)).value();
  CHECK(ids_of(newest) == std::vector{m(5), m(6)});
  const auto in_tie = (co_await chat::history_slim(pool, D1(), 2, 3)).value();
  CHECK(ids_of(in_tie) == std::vector{m(2), m(3)});
  const auto past_end = (co_await chat::history_slim(pool, D1(), 2, 6)).value();
  CHECK(past_end.empty());

  const Page before_last = co_await before(pool, m(6), 10);
  CHECK(before_last == Page{{m(1), m(2), m(3), m(4), m(5)}});
  const Page before_tie_last = co_await before(pool, m(4), 1);
  CHECK(before_tie_last == Page{{m(3)}});
  const Page before_tie_middle = co_await before(pool, m(3), 10);
  CHECK(before_tie_middle == Page{{m(1), m(2)}});
  const Page before_first = co_await before(pool, m(1), 10);
  CHECK(before_first == Page{std::vector<Uuid>{}});

  const Page after_first = co_await after(pool, m(1), 2);
  CHECK(after_first == Page{{m(2), m(3)}});
  const Page after_tie_middle = co_await after(pool, m(3), 10);
  CHECK(after_tie_middle == Page{{m(4), m(5), m(6)}});
  const Page after_last = co_await after(pool, m(6), 10);
  CHECK(after_last == Page{std::vector<Uuid>{}});

  const Page around_middle = co_await around(pool, m(3), 5);
  CHECK(around_middle == Page{{m(1), m(2), m(3), m(4), m(5)}});
  // An even window has its odd row on the newer side.
  const Page around_even = co_await around(pool, m(3), 4);
  CHECK(around_even == Page{{m(2), m(3), m(4), m(5)}});
  const Page around_one = co_await around(pool, m(3), 1);
  CHECK(around_one == Page{{m(3)}});
  // A short side is not made up from the other.
  const Page around_first = co_await around(pool, m(1), 5);
  CHECK(around_first == Page{{m(1), m(2), m(3)}});
  const Page around_last = co_await around(pool, m(6), 5);
  CHECK(around_last == Page{{m(4), m(5), m(6)}});

  // Another session's row, and no row at all, are no anchor.
  const Page foreign_before = co_await before(pool, m(7), 10);
  CHECK(foreign_before == std::nullopt);
  const Page foreign_after = co_await after(pool, m(7), 10);
  CHECK(foreign_after == std::nullopt);
  const Page unknown_around = co_await around(pool, m(99), 10);
  CHECK(unknown_around == std::nullopt);
}

asio::awaitable<void> slim_columns(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.chat_messages
  (id, session_id, role, content, sent_at, client_msg_id, metadata)
VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d1', 'user', 'a',
   '2026-12-01T00:00:01Z', 'c-1',
   '{"reply_to_message_id": "not a uuid", "action": {"type": "kiss"}, "image_url": "x"}');
INSERT INTO engine.chat_messages
  (id, session_id, role, content, sent_at, channel, read_at, reaction, reacted_at, metadata,
   user_message_id, speaker_session_id)
VALUES
  ('00000000-0000-0000-0000-000000000002', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'b', '2026-12-01T00:00:02Z', 'product_qa', '2026-12-01T00:00:03Z', '👍',
   '2026-12-01T00:00:04Z', '{"image": null, "proactive": "holiday"}',
   '00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d2');
)");
  const auto rows = (co_await chat::history_slim(pool, D1(), 10, 0)).value();
  CHECK(rows == std::vector{
                    chat::ChatMessageSlim{
                        .id = m(1),
                        .role = "user",
                        .content = "a",
                        .sent_at = at("2026-12-01T00:00:01Z"),
                        .client_msg_id = "c-1",
                        .channel = std::nullopt,
                        .read_at = std::nullopt,
                        .reaction = std::nullopt,
                        .reacted_at = std::nullopt,
                        .image = false,
                        .reply_to_message_id = "not a uuid",
                        .action = Value{{"type", "kiss"}},
                        .proactive = std::nullopt,
                        .user_message_id = std::nullopt,
                        .speaker_session_id = std::nullopt,
                    },
                    chat::ChatMessageSlim{
                        .id = m(2),
                        .role = "assistant",
                        .content = "b",
                        .sent_at = at("2026-12-01T00:00:02Z"),
                        .client_msg_id = std::nullopt,
                        .channel = "product_qa",
                        .read_at = at("2026-12-01T00:00:03Z"),
                        .reaction = "👍",
                        .reacted_at = at("2026-12-01T00:00:04Z"),
                        .image = true,
                        .reply_to_message_id = std::nullopt,
                        .action = std::nullopt,
                        .proactive = "holiday",
                        .user_message_id = m(1),
                        .speaker_session_id = D2(),
                    },
                });
}

asio::awaitable<void> windows(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));

  const auto through =
      (co_await chat::history_through(pool, D1(), at("2026-12-01T00:00:02Z"), 3)).value();
  CHECK(ids_of(through) == std::vector{m(2), m(3), m(4)});
  const auto before_all =
      (co_await chat::history_through(pool, D1(), at("2026-12-01T00:00:00Z"), 3)).value();
  CHECK(before_all.empty());

  // `m3`'s turn: one reply at its own instant, one after a newer user row, and a reply to `m5`.
  co_await run_script(pool, R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, user_message_id) VALUES
  ('00000000-0000-0000-0000-000000000008', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'h', '2026-12-01T00:00:05Z', '00000000-0000-0000-0000-000000000003'),
  ('00000000-0000-0000-0000-000000000009', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'i', '2026-12-01T00:00:02Z', '00000000-0000-0000-0000-000000000003'),
  ('00000000-0000-0000-0000-000000000010', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'j', '2026-12-01T00:00:06Z', '00000000-0000-0000-0000-000000000005');
)");
  const auto turn = (co_await chat::group_history_for_turn(pool, D1(), m(3), 2)).value();
  CHECK(ids_of(turn) == std::vector{m(2), m(3), m(9), m(8)});
  const auto foreign = (co_await chat::group_history_for_turn(pool, D1(), m(7), 2)).value();
  CHECK(foreign.empty());
}

asio::awaitable<void> needs(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(ROWS));
  const Uuid instance = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid other = id("00000000-0000-0000-0000-0000000000b2");
  const eros::core::Needs low{
      .social = NeedLevel::Low,
      .emotional = NeedLevel::Mid,
      .outing = NeedLevel::High,
      .indulgence = NeedLevel::Mid,
  };
  const eros::core::Needs high{
      .social = NeedLevel::High,
      .emotional = NeedLevel::High,
      .outing = NeedLevel::High,
      .indulgence = NeedLevel::High,
  };

  const auto unrated = (co_await chat::latest_needs(pool, instance, std::nullopt)).value();
  CHECK(unrated == std::nullopt);
  // `m7` is of the instance's other session, sent with the tie of `...d1`.
  const auto rated_low = co_await chat::set_needs(pool, m(1), low);
  REQUIRE(rated_low.has_value());
  const auto rated_high = co_await chat::set_needs(pool, m(7), high);
  REQUIRE(rated_high.has_value());

  const auto newest = (co_await chat::latest_needs(pool, instance, std::nullopt)).value();
  CHECK(newest == chat::NeedsRating{
                      .needs = high,
                      .rated_at = at("2026-12-01T00:00:02Z"),
                      .anchor_at = std::nullopt,
                  });
  const auto anchored = (co_await chat::latest_needs(pool, instance, m(4))).value();
  CHECK(anchored == chat::NeedsRating{
                        .needs = low,
                        .rated_at = at("2026-12-01T00:00:01Z"),
                        .anchor_at = at("2026-12-01T00:00:02Z"),
                    });
  const auto own_rating = (co_await chat::latest_needs(pool, instance, m(1))).value();
  CHECK(own_rating == std::nullopt);
  const auto unknown_anchor = (co_await chat::latest_needs(pool, instance, m(99))).value();
  CHECK(unknown_anchor == std::nullopt);
  const auto elsewhere = (co_await chat::latest_needs(pool, other, std::nullopt)).value();
  CHECK(elsewhere == std::nullopt);

  // The newest rating decides, though it does not parse.
  co_await run_script(pool,
                      std::format("UPDATE engine.chat_messages SET metadata = "
                                  "'{{\"needs\": {{\"social\": \"starving\"}}}}' WHERE id = '{}'",
                                  m(6).to_string()));
  const auto malformed = (co_await chat::latest_needs(pool, instance, std::nullopt)).value();
  CHECK(malformed == std::nullopt);
}

asio::awaitable<void> sessions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, last_active_at, archived)
VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity', now(), false),
  ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text', now(), true),
  ('00000000-0000-0000-0000-0000000000e3', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2', 'text', now(), false);
UPDATE engine.chat_sessions SET last_active_at = '2026-12-01T00:00:00Z'
WHERE id = '00000000-0000-0000-0000-0000000000d1';
UPDATE engine.chat_sessions SET last_active_at = '2026-12-02T00:00:00Z'
WHERE id = '00000000-0000-0000-0000-0000000000d2';
)");
  const auto listed =
      (co_await chat::list_sessions(pool, id("00000000-0000-0000-0000-0000000000c1"))).value();
  CHECK(ids_of(listed) == std::vector{D2(), D1()});
}

asio::awaitable<void> product_qa(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.chat_messages (session_id, role, content, sent_at, channel, truncated)
SELECT '00000000-0000-0000-0000-0000000000d1', r.role, r.content,
       '2026-12-01T00:00:00Z'::timestamptz + r.n * interval '1 second', r.channel, r.truncated
FROM (VALUES
  (1, 'user', 'q1', 'product_qa', false), (2, 'assistant', 'a1', 'product_qa', false),
  (3, 'user', 'chat', NULL, false), (4, 'assistant', 'chat back', NULL, false),
  (5, 'user', 'unanswered', 'product_qa', false),
  (6, 'user', 'q2', 'product_qa', false), (7, 'assistant', 'a2', 'product_qa', false),
  (8, 'user', 'q3', 'product_qa', false), (9, 'assistant', 'cut', 'product_qa', true),
  (10, 'user', 'q4', 'product_qa', false), (11, 'assistant', 'a4', 'product_qa', false)
) AS r(n, role, content, channel, truncated);
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000d1', 'user', 'now',
   '2026-12-01T00:00:11Z');
)");
  using Pairs = std::vector<std::pair<std::string, std::string>>;
  // `a4` shares the cutoff's instant, so its question has no answer yet.
  const auto pairs = (co_await chat::recent_product_qa_pairs(pool, D1(), m(1), 3)).value();
  CHECK(pairs == Pairs{{"q1", "a1"}, {"q2", "a2"}});
  const auto one = (co_await chat::recent_product_qa_pairs(pool, D1(), m(1), 1)).value();
  // The four rows it reads are `q2`, `a2`, `q3` and `q4`.
  CHECK(one == Pairs{{"q2", "a2"}});
  const auto none = (co_await chat::recent_product_qa_pairs(pool, D1(), m(1), 0)).value();
  CHECK(none.empty());
}

asio::awaitable<void> strips(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), R"(
INSERT INTO engine.chat_messages (session_id, role, content, sent_at, metadata) VALUES
  ('00000000-0000-0000-0000-0000000000d2', 'user', 'a', '2026-12-01T00:00:01Z',
   '{"action": {"type": "ask_strip", "response": "accept"}}'),
  ('00000000-0000-0000-0000-0000000000d1', 'user', 'b', '2026-12-01T00:00:05Z',
   '{"action": {"type": "strip", "response": "refuse"}}'),
  ('00000000-0000-0000-0000-0000000000d1', 'user', 'c', '2026-12-01T00:00:06Z',
   '{"action": {"type": "kiss", "response": "accept"}}');
)");
  const Uuid instance = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid other = id("00000000-0000-0000-0000-0000000000b2");
  const auto first = at("2026-12-01T00:00:01Z");
  const auto second = at("2026-12-01T00:00:02Z");
  const auto last = at("2026-12-01T00:00:09Z");
  const bool both_ends =
      (co_await chat::strip_accepted_between(pool, instance, first, first)).value();
  CHECK(both_ends);
  const bool later = (co_await chat::strip_accepted_between(pool, instance, second, last)).value();
  CHECK_FALSE(later);
  const bool elsewhere = (co_await chat::strip_accepted_between(pool, other, first, last)).value();
  CHECK_FALSE(elsewhere);
}

} // namespace

TEST_CASE("repo_chat_history::slim_pages_walk_equal_sent_at_once_each", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, slim_pages(database.url()));
}

TEST_CASE("repo_chat_history::slim_columns_project_metadata", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, slim_columns(database.url()));
}

TEST_CASE("repo_chat_history::history_through_and_group_turn", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, windows(database.url()));
}

TEST_CASE("repo_chat_history::latest_needs_across_sessions_and_before_an_anchor", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, needs(database.url()));
}

TEST_CASE("repo_chat_history::list_sessions_leaves_out_dates_and_archived", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, sessions(database.url()));
}

TEST_CASE("repo_chat_history::recent_product_qa_pairs_before_the_message", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, product_qa(database.url()));
}

TEST_CASE("repo_chat_history::strip_accepted_between_includes_both_ends", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, strips(database.url()));
}
