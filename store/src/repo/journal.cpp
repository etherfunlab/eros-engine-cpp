// SPDX-License-Identifier: MIT
#include "eros/store/repo/journal.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/episode.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::store::repo::journal {

namespace {

namespace asio = boost::asio;

constexpr std::string_view COLUMNS = "id, instance_id, occurred_on, kind, realm, summary, source, "
                                     "message_id, affinity_event_id, dedup_key, due_on, "
                                     "recurrence, created_at";

constexpr std::int64_t SECONDS_PER_DAY = 86'400;

constexpr std::array LINES{core::AffinityLine::Bond, core::AffinityLine::Chemistry};

// The one INSERT behind every journal write. With `claimed_only` the row is written only while the
// relationship's scan claim is live.
asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_row(Connection* connection, JournalInsert j, bool claimed_only) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.relationship_journal (instance_id, occurred_on, kind, realm, summary, "
      "source, message_id, affinity_event_id, dedup_key, due_on, recurrence, embedding) SELECT "
      "$1::uuid, $2::date, $3::text, $4::text, $5::text, $6::text, $7::uuid, $8::uuid, $9::text, "
      "$10::date, $11::text, $12::vector WHERE NOT $13::bool OR EXISTS (SELECT 1 FROM "
      "engine.relationship_scan_state WHERE instance_id = $1 AND claimed_at IS NOT NULL FOR KEY "
      "SHARE) ON CONFLICT (instance_id, dedup_key) WHERE dedup_key IS NOT NULL DO NOTHING "
      "RETURNING id")
      .bind(j.instance_id)
      .bind(j.occurred_on)
      .bind(j.kind)
      .bind(j.realm)
      .bind(j.summary)
      .bind(j.source)
      .bind(j.message_id)
      .bind(j.affinity_event_id)
      .bind(j.dedup_key)
      .bind(j.due_on)
      .bind(j.recurrence)
      .bind(j.embedding)
      .bind(claimed_only)
      .fetch_optional(*connection);
}

// `s.chars().take(n).collect()`.
std::string take_chars(std::string_view s, std::size_t n) {
  std::size_t pos = 0;
  for (std::size_t i = 0; i < n && pos < s.size(); ++i) {
    core::next_char(s, pos);
  }
  return std::string{s.substr(0, pos)};
}

// An item's name; none when it is empty.
std::optional<std::string_view> named(const std::string& name) {
  if (name.empty()) {
    return std::nullopt;
  }
  return name;
}

// A mechanism row: the engine wrote it, in the real world, with no embedding.
JournalInsert engine_row(core::Uuid instance_id, core::NaiveDate on, std::string_view kind,
                         std::string summary, std::string dedup_key, std::string_view recurrence) {
  return JournalInsert{
      .instance_id = instance_id,
      .occurred_on = on,
      .kind = std::string(kind),
      .realm = "real",
      .summary = std::move(summary),
      .source = "engine",
      .message_id = std::nullopt,
      .affinity_event_id = std::nullopt,
      .dedup_key = std::move(dedup_key),
      .due_on = std::nullopt,
      .recurrence = std::string(recurrence),
      .embedding = std::nullopt,
  };
}

// `line`'s label on `a`: its rank, key and Chinese name.
std::tuple<std::int8_t, std::string_view, std::string_view> rung(core::AffinityLine line,
                                                                 const core::Affinity& a) {
  switch (line) {
  case core::AffinityLine::Bond: {
    const core::BondLabel l = a.bond_label();
    return {rank(l), as_key(l), zh(l)};
  }
  case core::AffinityLine::Chemistry: {
    const core::ChemistryLabel l = a.chemistry_label();
    return {rank(l), as_key(l), zh(l)};
  }
  }
  return {};
}

// Keys of `line`'s labels ranked above `rank`.
std::vector<std::string_view> keys_above(core::AffinityLine line, std::int8_t rank_floor) {
  std::vector<std::string_view> keys;
  for (std::int8_t tier = 1; tier <= 5; ++tier) {
    std::int8_t r = 0;
    std::string_view key;
    switch (line) {
    case core::AffinityLine::Bond: {
      const core::BondLabel l = core::BondLabel_from_tier(tier);
      r = rank(l);
      key = as_key(l);
      break;
    }
    case core::AffinityLine::Chemistry: {
      const core::ChemistryLabel l = core::ChemistryLabel_from_tier(tier);
      r = rank(l);
      key = as_key(l);
      break;
    }
    }
    if (r > rank_floor) {
      keys.push_back(key);
    }
  }
  return keys;
}

asio::awaitable<std::expected<void, Error>> label_moves(Connection* connection,
                                                        core::Affinity before, core::Affinity after,
                                                        core::Uuid event_id, core::NaiveDate on) {
  for (const core::AffinityLine line : LINES) {
    const std::int8_t was = std::get<0>(rung(line, before));
    const auto [now, key, label_zh] = rung(line, after);
    if (now > was && now > 0) {
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads
      // as uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      auto inserted = co_await insert_row(
          connection, tier_reached(after.instance_id, line, key, label_zh, event_id, on), false);
      if (!inserted) {
        co_return std::unexpected(std::move(inserted.error()));
      }
    } else if (now < was) {
      std::vector<std::string> undone;
      for (const std::string_view k : keys_above(line, now)) {
        undone.push_back(std::format("{}:{}", core::as_str(line), k));
      }
      auto deleted = co_await query("DELETE FROM engine.relationship_journal WHERE instance_id "
                                    "= $1 AND kind = 'tier_reached' AND dedup_key = ANY($2) AND "
                                    "created_at > now() - interval '24 hours'")
                         .bind(after.instance_id)
                         .bind(undone)
                         .execute(*connection);
      if (!deleted) {
        co_return std::unexpected(std::move(deleted.error()));
      }
    }
  }
  co_return std::expected<void, Error>{};
}

} // namespace

std::expected<JournalRow, Error> from_row(const Row& row, std::type_identity<JournalRow> /*type*/) {
  RowReader r{row};
  return r.finish(JournalRow{
      .id = r.get<core::Uuid>("id"),
      .instance_id = r.get<core::Uuid>("instance_id"),
      .occurred_on = r.get<core::NaiveDate>("occurred_on"),
      .kind = r.get<std::string>("kind"),
      .realm = r.get<std::string>("realm"),
      .summary = r.get<std::string>("summary"),
      .source = r.get<std::string>("source"),
      .message_id = r.get<std::optional<core::Uuid>>("message_id"),
      .affinity_event_id = r.get<std::optional<core::Uuid>>("affinity_event_id"),
      .dedup_key = r.get<std::optional<std::string>>("dedup_key"),
      .due_on = r.get<std::optional<core::NaiveDate>>("due_on"),
      .recurrence = r.get<std::string>("recurrence"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

core::NaiveDate local_date(core::Timestamp at, std::optional<core::tz::Zone> tz) {
  if (tz) {
    return tz->local_date(at);
  }
  // `at.date_naive()`: the UTC day, which a leap second does not leave.
  const std::int64_t secs = at.timestamp();
  const std::int64_t days = (secs / SECONDS_PER_DAY) - (secs % SECONDS_PER_DAY < 0 ? 1 : 0);
  // Every instant chrono holds has its UTC date in range.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access): the date of a held instant always exists.
  return core::NaiveDate::from_epoch_days(static_cast<std::int32_t>(days)).value();
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_journal(Connection& connection, JournalInsert j) {
  return insert_row(&connection, std::move(j), false);
}

JournalInsert first_meet(core::Uuid instance_id, core::NaiveDate on) {
  return engine_row(instance_id, on, "first_meet", "你们第一次聊天", "first_meet",
                    "monthly_then_yearly");
}

JournalInsert tier_reached(core::Uuid instance_id, core::AffinityLine line,
                           std::string_view label_key, std::string_view label_zh,
                           core::Uuid event_id, core::NaiveDate on) {
  JournalInsert row =
      engine_row(instance_id, on, "tier_reached", std::format("你们的关系到了「{}」", label_zh),
                 std::format("{}:{}", core::as_str(line), label_key), "none");
  row.affinity_event_id = event_id;
  return row;
}

JournalInsert gift(core::Uuid instance_id, core::Uuid message_id, core::NaiveDate on,
                   std::optional<std::string_view> item_name, bool is_tip) {
  std::string summary = "用户送了你一份礼物";
  if (is_tip) {
    summary = "用户给了你打赏";
  } else if (item_name) {
    summary = std::format("用户送了你{}", *item_name);
  }
  JournalInsert row = engine_row(instance_id, on, "gift", std::move(summary),
                                 std::format("gift:{}", message_id.to_string()), "none");
  row.message_id = message_id;
  return row;
}

JournalInsert first_kiss(core::Uuid instance_id, core::Uuid message_id, core::NaiveDate on) {
  JournalInsert row = engine_row(instance_id, on, "first_intimacy", "用户亲了你，你接受了",
                                 "first_intimacy:real", "none");
  row.message_id = message_id;
  return row;
}

JournalInsert date(core::Uuid instance_id, core::Uuid activity_id,
                   std::optional<core::Uuid> message_id, core::NaiveDate on, std::string_view place,
                   std::string_view content) {
  JournalInsert row =
      engine_row(instance_id, on, "date", std::format("约会：在{}，{}", place, content),
                 std::format("date:{}", activity_id.to_string()), "none");
  row.message_id = message_id;
  return row;
}

JournalInsert date_moment(core::Uuid instance_id, core::NaiveDate on, std::string_view kind,
                          std::string_view summary, std::optional<core::NaiveDate> due_on) {
  return JournalInsert{
      .instance_id = instance_id,
      .occurred_on = on,
      .kind = std::string(kind),
      .realm = "real",
      .summary = take_chars(episode::one_line(summary), JOURNAL_SUMMARY_MAX_CHARS),
      .source = "llm",
      .message_id = std::nullopt,
      .affinity_event_id = std::nullopt,
      .dedup_key = kind == "first_intimacy" ? std::optional<std::string>("first_intimacy:real")
                                            : std::nullopt,
      .due_on = due_on,
      .recurrence = due_on ? "on_due" : "none",
      .embedding = std::nullopt,
  };
}

std::optional<JournalInsert> accepted_moment(core::Value action, core::Uuid instance_id,
                                             core::Uuid message_id, core::NaiveDate on) {
  if (!action.is_object()) {
    return std::nullopt;
  }
  // The stored object also holds the decided `response`, which is not part of the action.
  action.erase("response");
  core::UserAction parsed;
  try {
    parsed = core::Json(action).get<core::UserAction>();
  } catch (const core::Json::exception&) {
    return std::nullopt;
  }
  if (const auto* give = std::get_if<core::UserAction::Give>(&parsed.value)) {
    return gift(instance_id, message_id, on, give->name ? named(*give->name) : std::nullopt, false);
  }
  if (const auto* present = std::get_if<core::UserAction::Gift>(&parsed.value)) {
    return gift(instance_id, message_id, on, named(present->name), false);
  }
  if (std::holds_alternative<core::UserAction::Tip>(parsed.value)) {
    return gift(instance_id, message_id, on, std::nullopt, true);
  }
  if (std::holds_alternative<core::UserAction::Kiss>(parsed.value) ||
      std::holds_alternative<core::UserAction::FrenchKiss>(parsed.value)) {
    return first_kiss(instance_id, message_id, on);
  }
  return std::nullopt;
}

asio::awaitable<std::expected<void, Error>>
record_label_moves(Connection& connection, core::Affinity before, core::Affinity after,
                   core::Uuid event_id, core::NaiveDate on) {
  return label_moves(&connection, std::move(before), std::move(after), event_id, on);
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>> insert(Pool pool,
                                                                        JournalInsert j) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await insert_row(&**connection, std::move(j), false);
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_if_claimed(Pool pool, JournalInsert j) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await insert_row(&**connection, std::move(j), true);
}

asio::awaitable<std::expected<std::vector<JournalRow>, Error>> recurring(Pool pool,
                                                                         core::Uuid instance_id) {
  std::string sql = std::format("SELECT {} FROM engine.relationship_journal WHERE instance_id = "
                                "$1 AND recurrence <> 'none' AND realm = 'real' ORDER BY "
                                "occurred_on, id",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<JournalRow>(std::move(sql)).bind(instance_id).fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<JournalRow>, Error>>
search(Pool pool, core::Uuid instance_id, std::vector<float> query, std::int32_t k) {
  std::string sql = std::format("SELECT {} FROM engine.relationship_journal WHERE instance_id = "
                                "$1 AND embedding IS NOT NULL ORDER BY embedding <=> $2::vector "
                                "LIMIT $3",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<JournalRow>(std::move(sql))
      .bind(instance_id)
      .bind(query)
      .bind(std::int64_t{k})
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<std::pair<core::Uuid, std::string>>, Error>>
pending_embeddings(Pool pool, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<std::tuple<core::Uuid, std::string>>(
                  "SELECT id, summary FROM engine.relationship_journal WHERE embedding IS NULL "
                  "ORDER BY created_at, id LIMIT $1")
                  .bind(limit)
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<std::pair<core::Uuid, std::string>> out;
  out.reserve(rows->size());
  for (auto& [id, summary] : *rows) {
    out.emplace_back(id, std::move(summary));
  }
  co_return out;
}

asio::awaitable<std::expected<void, Error>>
set_embeddings(Pool pool, std::vector<std::pair<core::Uuid, std::vector<float>>> rows) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  for (const auto& [id, embedding] : rows) {
    auto set = co_await query(
                   "UPDATE engine.relationship_journal SET embedding = $2::vector WHERE id = $1")
                   .bind(id)
                   .bind(embedding)
                   .execute(**connection);
    if (!set) {
      co_return std::unexpected(std::move(set.error()));
    }
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::optional<core::NaiveDate>, Error>>
first_meet_date(Pool pool, core::Uuid instance_id, std::optional<core::tz::Zone> tz) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto first = co_await query_scalar<std::optional<core::Timestamp>>(
                   "SELECT min(m.sent_at) FROM engine.chat_messages m JOIN engine.chat_sessions "
                   "s ON s.id = m.session_id WHERE s.instance_id = $1 AND NOT s.archived AND "
                   "s.channel IN ('text', 'voice') AND m.role IN ('user', 'assistant') AND "
                   "(m.channel IS NULL OR m.channel = 'voice')")
                   .bind(instance_id)
                   .fetch_one(**connection);
  if (!first) {
    co_return std::unexpected(std::move(first.error()));
  }
  if (!*first) {
    co_return std::optional<core::NaiveDate>{};
  }
  co_return std::optional<core::NaiveDate>{local_date(**first, tz)};
}

} // namespace eros::store::repo::journal
