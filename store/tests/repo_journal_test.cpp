// SPDX-License-Identifier: MIT
#include "eros/store/repo/journal.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "support/background.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace journal = eros::store::repo::journal;
using eros::core::Affinity;
using eros::core::AffinityLine;
using eros::core::NaiveDate;
using eros::core::Uuid;
using eros::core::Value;
using eros::store::Pool;
using eros::store::testing::at;
using eros::store::testing::finish;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::row;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::start;
using eros::store::testing::TestDatabase;
using eros::store::testing::wait_for_lock_wait;

NaiveDate date(int y, unsigned m, unsigned d) {
  return NaiveDate::from_ymd_opt(y, m, d).value_or(NaiveDate{});
}

eros::core::tz::Zone zone(std::string_view name) {
  return eros::core::tz::Zone::from_name(name).value();
}

std::vector<float> axis(std::size_t i) {
  std::vector<float> v(512, 0.0F);
  v[i] = 1.0F;
  return v;
}

asio::awaitable<std::optional<Uuid>> store_row(Pool pool, journal::JournalInsert j) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto inserted = co_await journal::insert(pool, std::move(j));
  REQUIRE(inserted.has_value());
  co_return *inserted;
}

void dates_and_rows() {
  // 2026-12-01T16:30Z is already 2 December in Tokyo, still 1 December in UTC.
  CHECK(journal::local_date(at("2026-12-01T16:30:00Z"), std::nullopt) == date(2026, 12, 1));
  CHECK(journal::local_date(at("2026-12-01T16:30:00Z"), zone("Asia/Tokyo")) == date(2026, 12, 2));
  CHECK(journal::local_date(at("2026-12-01T03:00:00Z"), zone("America/Chicago")) ==
        date(2026, 11, 30));

  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  CHECK(journal::first_meet(b1, date(2026, 12, 1)) == journal::JournalInsert{
                                                          .instance_id = b1,
                                                          .occurred_on = date(2026, 12, 1),
                                                          .kind = "first_meet",
                                                          .realm = "real",
                                                          .summary = "你们第一次聊天",
                                                          .source = "engine",
                                                          .message_id = std::nullopt,
                                                          .affinity_event_id = std::nullopt,
                                                          .dedup_key = "first_meet",
                                                          .due_on = std::nullopt,
                                                          .recurrence = "monthly_then_yearly",
                                                          .embedding = std::nullopt,
                                                      });
  const Uuid event = id("00000000-0000-0000-0000-0000000000ee");
  CHECK(journal::tier_reached(b1, AffinityLine::Chemistry, "crush", "心动", event,
                              date(2026, 12, 2)) == journal::JournalInsert{
                                                        .instance_id = b1,
                                                        .occurred_on = date(2026, 12, 2),
                                                        .kind = "tier_reached",
                                                        .realm = "real",
                                                        .summary = "你们的关系到了「心动」",
                                                        .source = "engine",
                                                        .message_id = std::nullopt,
                                                        .affinity_event_id = event,
                                                        .dedup_key = "chemistry:crush",
                                                        .due_on = std::nullopt,
                                                        .recurrence = "none",
                                                        .embedding = std::nullopt,
                                                    });
}

using Stored = std::tuple<NaiveDate, std::string, std::string, std::string, std::string,
                          std::optional<std::string>, std::string, bool>;

asio::awaitable<void> writes_and_reads(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), "");
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");

  const auto first = co_await store_row(pool, journal::first_meet(b1, date(2026, 12, 1)));
  REQUIRE(first.has_value());
  // The key is taken: dropped.
  const auto again = co_await store_row(pool, journal::first_meet(b1, date(2026, 12, 9)));
  CHECK(again == std::nullopt);
  const auto stored = co_await row<Stored>(
      pool, "SELECT occurred_on, kind, realm, summary, source, dedup_key, recurrence, "
            "embedding IS NULL FROM engine.relationship_journal WHERE id = '" +
                must(first).to_string() + "'");
  CHECK(stored == Stored{date(2026, 12, 1), "first_meet", "real", "你们第一次聊天", "engine",
                         "first_meet", "monthly_then_yearly", true});

  // Repeatable rows with embeddings, one roleplay, one due.
  auto moment = [&](std::string summary, std::string realm, std::string recurrence,
                    std::size_t embedding_axis) {
    return journal::JournalInsert{
        .instance_id = b1,
        .occurred_on = date(2026, 11, 20),
        .kind = "moment",
        .realm = std::move(realm),
        .summary = std::move(summary),
        .source = "llm",
        .message_id = std::nullopt,
        .affinity_event_id = std::nullopt,
        .dedup_key = std::nullopt,
        .due_on = recurrence == "on_due" ? std::optional(date(2027, 1, 5)) : std::nullopt,
        .recurrence = std::move(recurrence),
        .embedding = axis(embedding_axis),
    };
  };
  const auto due = co_await store_row(pool, moment("exam", "real", "on_due", 1));
  co_await store_row(pool, moment("pirates", "roleplay", "on_due", 2));
  co_await store_row(pool, moment("walk", "real", "none", 3));
  const auto vector_text = co_await scalar<std::string>(
      pool, "SELECT left(embedding::text, 8) FROM engine.relationship_journal WHERE id = '" +
                due.value_or(Uuid{}).to_string() + "'");
  CHECK(vector_text == "[0,1,0,0");

  const auto recurring = co_await journal::recurring(pool, b1);
  REQUIRE(recurring.has_value());
  REQUIRE(recurring->size() == 2);
  CHECK(recurring->at(0).summary == "exam");
  CHECK(recurring->at(0).due_on == std::optional(date(2027, 1, 5)));
  CHECK(recurring->at(1).summary == "你们第一次聊天");
  CHECK(recurring->at(1).occurred_on == date(2026, 12, 1));

  const auto near = co_await journal::search(pool, b1, axis(3), 2);
  REQUIRE(near.has_value());
  REQUIRE(near->size() == 2);
  CHECK(near->at(0).summary == "walk");
  const auto other =
      co_await journal::search(pool, id("00000000-0000-0000-0000-0000000000b2"), axis(3), 2);
  REQUIRE(other.has_value());
  CHECK(other->empty());

  // The earliest chat row: product Q&A rows and archived sessions do not count.
  const auto none = co_await journal::first_meet_date(pool, b1, std::nullopt);
  REQUIRE(none.has_value());
  CHECK(*none == std::nullopt);
  co_await run_script(
      pool,
      "INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, archived) VALUES "
      "('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c1', "
      "'00000000-0000-0000-0000-0000000000b1', 'text', true);"
      "INSERT INTO engine.chat_messages (session_id, role, content, sent_at, channel) VALUES "
      "('00000000-0000-0000-0000-0000000000d3', 'user', 'gone', '2026-10-01T00:00:00Z', NULL),"
      "('00000000-0000-0000-0000-0000000000d1', 'user', 'qa', '2026-10-02T00:00:00Z', "
      "'product_qa'),"
      "('00000000-0000-0000-0000-0000000000d2', 'user', 'voice', '2026-11-30T20:00:00Z', "
      "'voice'),"
      "('00000000-0000-0000-0000-0000000000d1', 'user', 'text', '2026-12-01T00:00:00Z', NULL)");
  const auto utc = co_await journal::first_meet_date(pool, b1, std::nullopt);
  REQUIRE(utc.has_value());
  CHECK(*utc == std::optional(date(2026, 11, 30)));
  const auto tokyo = co_await journal::first_meet_date(pool, b1, zone("Asia/Tokyo"));
  REQUIRE(tokyo.has_value());
  CHECK(*tokyo == std::optional(date(2026, 12, 1)));
}

// `instance_id` b1 with both bond axes at `bond`.
Affinity bonded(double bond) {
  Affinity a = Affinity::unrecorded();
  a.instance_id = id("00000000-0000-0000-0000-0000000000b1");
  a.trust = bond;
  a.intrigue = bond;
  return a;
}

constexpr std::string_view AFFINITY_EVENT = R"(
INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id) VALUES
  ('00000000-0000-0000-0000-0000000000aa', '00000000-0000-0000-0000-0000000000d1',
   '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1');
INSERT INTO engine.companion_affinity_events (id, affinity_id, event_type) VALUES
  ('00000000-0000-0000-0000-0000000000ee', '00000000-0000-0000-0000-0000000000aa', 'message');
)";

using TierRow = std::tuple<NaiveDate, std::string, std::optional<Uuid>, std::string>;

asio::awaitable<void> label_moves(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url), std::string(AFFINITY_EVENT));
  const Uuid event = id("00000000-0000-0000-0000-0000000000ee");
  const Affinity start = bonded(0.0);
  const Affinity tier3 = bonded(eros::core::tier_floor(3) + 0.01);
  REQUIRE(tier3.bond_tier() == 3);
  const std::string key3{as_key(tier3.bond_label())};
  const std::string zh3{zh(tier3.bond_label())};

  auto connection = (co_await pool.acquire()).value();
  const auto rose =
      co_await journal::record_label_moves(*connection, start, tier3, event, date(2026, 12, 3));
  REQUIRE(rose.has_value());
  const auto reached = co_await row<TierRow>(
      pool, "SELECT occurred_on, summary, affinity_event_id, recurrence FROM "
            "engine.relationship_journal WHERE kind = 'tier_reached' AND dedup_key = 'bond:" +
                key3 + "'");
  CHECK(reached == TierRow{date(2026, 12, 3), "你们的关系到了「" + zh3 + "」", event, "none"});

  // A climb within the start label and a move of a line that did not change write nothing.
  const auto flat =
      co_await journal::record_label_moves(*connection, tier3, tier3, event, date(2026, 12, 4));
  REQUIRE(flat.has_value());
  const auto count_after_flat =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.relationship_journal");
  CHECK(count_after_flat == 1);

  // A fall takes back the rows under 24 hours old above the new label; an old one stays.
  co_await run_script(pool, "INSERT INTO engine.relationship_journal (instance_id, occurred_on, "
                            "kind, realm, summary, source, dedup_key, recurrence, created_at) "
                            "VALUES ('00000000-0000-0000-0000-0000000000b1', '2026-01-01', "
                            "'tier_reached', 'real', 'old', 'engine', 'bond:soulmate', 'none', "
                            "now() - interval '2 days')");
  const auto fell =
      co_await journal::record_label_moves(*connection, tier3, start, event, date(2026, 12, 5));
  REQUIRE(fell.has_value());
  const auto left = co_await scalar<std::string>(
      pool, "SELECT string_agg(dedup_key, ',') FROM engine.relationship_journal");
  CHECK(left == "bond:soulmate");

  // A negative label is no first reach.
  const auto down = co_await journal::record_label_moves(
      *connection, start, bonded(eros::core::BOND_FLOOR), event, date(2026, 12, 6));
  REQUIRE(down.has_value());
  const auto count_after_down =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.relationship_journal");
  CHECK(count_after_down == 1);
}

void moments() {
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const Uuid message = id("00000000-0000-0000-0000-0000000000f1");
  const NaiveDate on = date(2026, 12, 1);
  const journal::JournalInsert named{
      .instance_id = b1,
      .occurred_on = on,
      .kind = "gift",
      .realm = "real",
      .summary = "用户送了你玫瑰",
      .source = "engine",
      .message_id = message,
      .affinity_event_id = std::nullopt,
      .dedup_key = "gift:00000000-0000-0000-0000-0000000000f1",
      .due_on = std::nullopt,
      .recurrence = "none",
      .embedding = std::nullopt,
  };
  CHECK(journal::gift(b1, message, on, "玫瑰", false) == named);
  CHECK(journal::gift(b1, message, on, std::nullopt, false).summary == "用户送了你一份礼物");
  // A tip, whatever it is called.
  CHECK(journal::gift(b1, message, on, "玫瑰", true).summary == "用户给了你打赏");

  const auto kiss = journal::first_kiss(b1, message, on);
  CHECK(kiss.kind == "first_intimacy");
  CHECK(kiss.dedup_key == std::optional<std::string>("first_intimacy:real"));
  CHECK(kiss.message_id == std::optional(message));

  const Uuid activity = id("00000000-0000-0000-0000-0000000000a1");
  const auto went = journal::date(b1, activity, std::nullopt, on, "公园", "散步");
  CHECK(went.kind == "date");
  CHECK(went.summary == "约会：在公园，散步");
  CHECK(went.dedup_key == std::optional<std::string>("date:" + activity.to_string()));
  CHECK(went.message_id == std::nullopt);

  std::string long_text;
  for (int i = 0; i < 250; ++i) {
    long_text += "天";
  }
  const auto due = journal::date_moment(b1, on, "promise", "好\n" + long_text, date(2027, 1, 1));
  CHECK(due.summary == "好 " + long_text.substr(0, std::string("天").size() *
                                                       (journal::JOURNAL_SUMMARY_MAX_CHARS - 2)));
  CHECK(due.source == "llm");
  CHECK(due.dedup_key == std::nullopt);
  CHECK(due.recurrence == "on_due");
  CHECK(due.due_on == std::optional(date(2027, 1, 1)));
  const auto intimate = journal::date_moment(b1, on, "first_intimacy", "x", std::nullopt);
  CHECK(intimate.dedup_key == std::optional<std::string>("first_intimacy:real"));
  CHECK(intimate.recurrence == "none");

  // What a stored, answered action leaves.
  const auto left = [&](const Value& action) {
    return journal::accepted_moment(action, b1, message, on);
  };
  CHECK(left(Value{{"type", "kiss"}, {"response", "accept"}}) == std::optional(kiss));
  CHECK(left(Value{{"type", "french_kiss"}, {"response", "accept"}}) == std::optional(kiss));
  CHECK(left(Value{{"type", "gift"}, {"kind", "item"}, {"name", "玫瑰"}, {"response", "accept"}}) ==
        std::optional(named));
  const Value nameless{{"type", "give"}, {"item", "cigarette"}, {"quantity", 1}};
  CHECK(left(nameless) == std::optional(journal::gift(b1, message, on, std::nullopt, false)));
  const Value empty_name{{"type", "gift"}, {"kind", "item"}, {"name", ""}};
  CHECK(left(empty_name) == std::optional(journal::gift(b1, message, on, std::nullopt, false)));
  const Value tip{{"type", "tip"}, {"amount_usd", 5.0}};
  CHECK(left(tip) == std::optional(journal::gift(b1, message, on, std::nullopt, true)));
  CHECK(left(Value{{"type", "hug"}, {"response", "accept"}}) == std::nullopt);
  CHECK(left(Value{{"type", "unheard_of"}}) == std::nullopt);
  CHECK(left(Value(nullptr)) == std::nullopt);
}

asio::awaitable<void> claims_and_embeddings(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await seeded_pool(std::move(url),
                                         "INSERT INTO engine.relationship_scan_state (instance_id, "
                                         "scanned_through_at, live_from_at) VALUES "
                                         "('00000000-0000-0000-0000-0000000000b1', now(), now());");
  const Uuid b1 = id("00000000-0000-0000-0000-0000000000b1");
  const auto unclaimed =
      co_await journal::insert_if_claimed(pool, journal::first_meet(b1, date(2026, 12, 1)));
  REQUIRE(unclaimed.has_value());
  CHECK(*unclaimed == std::nullopt);
  co_await run_script(pool, "UPDATE engine.relationship_scan_state SET claimed_at = now()");
  const auto claimed =
      co_await journal::insert_if_claimed(pool, journal::first_meet(b1, date(2026, 12, 1)));
  REQUIRE(claimed.has_value());
  REQUIRE(claimed->has_value());
  const auto second = co_await store_row(
      pool, journal::first_meet(id("00000000-0000-0000-0000-0000000000b2"), date(2026, 12, 2)));
  co_await run_script(pool, "UPDATE engine.relationship_journal SET created_at = "
                            "'2026-12-01T00:00:00Z' WHERE id = '" +
                                must(second).to_string() + "'");

  // Oldest first, across relationships.
  const auto waiting = co_await journal::pending_embeddings(pool, 10);
  REQUIRE(waiting.has_value());
  using Waiting = std::vector<std::pair<Uuid, std::string>>;
  CHECK(*waiting == Waiting{{must(second), "你们第一次聊天"}, {must(*claimed), "你们第一次聊天"}});
  const auto one = co_await journal::pending_embeddings(pool, 1);
  REQUIRE(one.has_value());
  CHECK(one->size() == 1);

  // All or none: a vector of the wrong width fails the good one with it.
  std::vector<std::pair<Uuid, std::vector<float>>> bad;
  bad.emplace_back(must(second), axis(1));
  bad.emplace_back(must(*claimed), std::vector<float>{1.0F});
  const auto failed = co_await journal::set_embeddings(pool, bad);
  CHECK_FALSE(failed.has_value());
  const auto still = co_await journal::pending_embeddings(pool, 10);
  REQUIRE(still.has_value());
  CHECK(still->size() == 2);
  std::vector<std::pair<Uuid, std::vector<float>>> good;
  good.emplace_back(must(second), axis(1));
  good.emplace_back(must(*claimed), axis(2));
  const auto set = co_await journal::set_embeddings(pool, good);
  REQUIRE(set.has_value());
  const auto done = co_await journal::pending_embeddings(pool, 10);
  REQUIRE(done.has_value());
  CHECK(done->empty());
}

// A claim-guarded write waits for the transaction that deletes the claim, and then writes nothing.
asio::awaitable<void> insert_waits(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Pool pool = co_await seeded_pool(
      std::move(url),
      "INSERT INTO engine.relationship_scan_state (instance_id, scanned_through_at, live_from_at, "
      "claimed_at) VALUES ('00000000-0000-0000-0000-0000000000b1', now(), now(), now());");
  auto erasing = (co_await pool.acquire()).value();
  const auto begun = co_await eros::store::begin(*erasing);
  REQUIRE(begun.has_value());
  const auto erased =
      co_await eros::store::query("DELETE FROM engine.relationship_scan_state").execute(*erasing);
  REQUIRE(erased.has_value());

  const auto writing =
      start(executor, journal::insert_if_claimed(
                          pool, journal::first_meet(id("00000000-0000-0000-0000-0000000000b1"),
                                                    date(2026, 12, 1))));
  co_await wait_for_lock_wait(pool);
  CHECK_FALSE(writing->has_value());
  const auto committed = co_await eros::store::commit(*erasing);
  REQUIRE(committed.has_value());
  const auto written = co_await finish(writing);
  REQUIRE(written.has_value());
  CHECK(*written == std::nullopt);
  const auto rows =
      co_await scalar<std::int64_t>(pool, "SELECT count(*) FROM engine.relationship_journal");
  CHECK(rows == 0);
}

} // namespace

TEST_CASE("repo_journal::local_date_and_engine_rows") { dates_and_rows(); }

TEST_CASE("repo_journal::accepted_moments_and_date_rows") { moments(); }

TEST_CASE("repo_journal::insert_recurring_search_and_first_meet_date", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, writes_and_reads(database.url()));
}

TEST_CASE("repo_journal::record_label_moves", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, label_moves(database.url()));
}

TEST_CASE("repo_journal::insert_if_claimed_and_embeddings", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, claims_and_embeddings(database.url()));
}

TEST_CASE("repo_journal::insert_if_claimed_waits_for_an_uncommitted_state_delete", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, insert_waits(database.url()));
}
