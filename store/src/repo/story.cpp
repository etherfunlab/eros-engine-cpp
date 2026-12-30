// SPDX-License-Identifier: MIT
#include "eros/store/repo/story.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::store::repo::story {

namespace {

namespace asio = boost::asio;

using Text = std::optional<std::string>;
using Texts = std::vector<std::string>;
using Whole = std::optional<std::int32_t>;
using Member = std::variant<Text StoryInsight::*, Texts StoryInsight::*, Whole StoryInsight::*>;

// The members of `STORY_INSIGHT_FIELDS`, one for one.
constexpr std::array<Member, STORY_INSIGHT_FIELDS.size()> MEMBERS{
    &StoryInsight::city,
    &StoryInsight::location,
    &StoryInsight::hometown,
    &StoryInsight::nationality,
    &StoryInsight::occupation,
    &StoryInsight::mbti_guess,
    &StoryInsight::love_values,
    &StoryInsight::emotional_needs,
    &StoryInsight::life_rhythm,
    &StoryInsight::education,
    &StoryInsight::family,
    &StoryInsight::relationship_history,
    &StoryInsight::social_pattern,
    &StoryInsight::future_plans,
    &StoryInsight::finance_status,
    &StoryInsight::interests,
    &StoryInsight::personality_traits,
    &StoryInsight::preferred_gender,
    &StoryInsight::age_min,
    &StoryInsight::age_max,
    &StoryInsight::deal_breakers,
    &StoryInsight::work_history,
    &StoryInsight::romance_history,
    &StoryInsight::family_of_origin,
    &StoryInsight::user_relationship,
};

// What life choices the director reads: the status asks, and the persona's ask for space, retired
// but still in stored rows.
constexpr std::array STORY_CHOICE_KINDS{
    life_choices::LifeChoiceKind::AskForSpace, life_choices::LifeChoiceKind::Confess,
    life_choices::LifeChoiceKind::PartnerUp,   life_choices::LifeChoiceKind::Propose,
    life_choices::LifeChoiceKind::BreakUp,
};

// `i32`.
std::int32_t read_i32(core::json::JsonReader& reader) {
  constexpr std::string_view expected = "i32";
  const std::optional<char> first = reader.peek_value();
  if (first == '[') {
    reader.begin_object(expected);
  }
  if (!first || (*first != '-' && (*first < '0' || *first > '9'))) {
    reader.begin_array(expected);
  }
  const core::Value number = reader.read_value();
  if (number.is_number_float()) {
    reader.fail(core::json::invalid_type_float(number.get<double>(), expected));
  }
  if (number.is_number_unsigned()) {
    const auto n = number.get<std::uint64_t>();
    if (!std::in_range<std::int32_t>(n)) {
      reader.invalid_value(std::format("integer `{}`", n), expected);
    }
    return static_cast<std::int32_t>(n);
  }
  const auto n = number.get<std::int64_t>();
  if (!std::in_range<std::int32_t>(n)) {
    reader.invalid_value(std::format("integer `{}`", n), expected);
  }
  return static_cast<std::int32_t>(n);
}

void read_into(core::json::JsonReader& reader, Text& out) {
  if (!reader.read_null()) {
    out = reader.read_string();
  }
}
void read_into(core::json::JsonReader& reader, Texts& out) {
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    out.push_back(reader.read_string());
  }
}
void read_into(core::json::JsonReader& reader, Whole& out) {
  if (!reader.read_null()) {
    out = read_i32(reader);
  }
}

// `kinds` as the strings the table stores.
Texts wire_strings(const std::vector<core::EventKind>& kinds) {
  Texts out;
  out.reserve(kinds.size());
  for (const core::EventKind kind : kinds) {
    out.emplace_back(core::as_str(kind));
  }
  return out;
}

// The kinds a story round never reads: every nude and sex kind, the private together kinds, what a
// custom one holds being unknown, and a date, which has a sub-session of its own.
bool kept_out(core::EventKind kind) {
  const auto group = core::together_group(kind);
  return group == core::ActionGroup::Nude || group == core::ActionGroup::Sex ||
         kind == core::EventKind::UsingToiletTogether || kind == core::EventKind::AsleepTogether ||
         kind == core::EventKind::CustomTogether || kind == core::EventKind::OnADate;
}

} // namespace

std::expected<StoryPersona, Error> from_row(const Row& row,
                                            std::type_identity<StoryPersona> /*type*/) {
  RowReader r{row};
  return r.finish(StoryPersona{
      .name = r.get<std::string>("name"),
      .tip_personality = r.get<std::optional<std::string>>("tip_personality"),
      .art_metadata = r.get<core::Value>("art_metadata"),
  });
}

std::expected<StoryAffinity, Error> from_row(const Row& row,
                                             std::type_identity<StoryAffinity> /*type*/) {
  RowReader r{row};
  return r.finish(StoryAffinity{
      .warmth = r.get<double>("warmth"),
      .trust = r.get<double>("trust"),
      .intrigue = r.get<double>("intrigue"),
      .intimacy = r.get<double>("intimacy"),
      .patience = r.get<double>("patience"),
      .tension = r.get<double>("tension"),
      .bond = r.get<double>("bond"),
      .chemistry = r.get<double>("chemistry"),
      .relationship_status = r.get<std::string>("relationship_status"),
      .cold_war = r.get<bool>("cold_war"),
  });
}

asio::awaitable<std::expected<std::uint64_t, Error>> ensure_insight_rows(Pool pool,
                                                                         std::int64_t roster_cap) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query(
      "INSERT INTO engine.persona_story_insights (instance_id, owner_uid) SELECT ranked.id, "
      "ranked.owner_uid FROM ( SELECT pi.id, pi.owner_uid, row_number() OVER (PARTITION BY "
      "pi.owner_uid ORDER BY pi.created_at ASC) AS rn FROM engine.persona_instances pi JOIN "
      "engine.world_enrollments we ON we.owner_uid = pi.owner_uid AND we.stories_enabled WHERE "
      "pi.status = 'active' AND pi.genome_id IS NOT NULL ) ranked WHERE ranked.rn <= $1 ON "
      "CONFLICT (instance_id) DO NOTHING")
      .bind(roster_cap)
      .execute(**connection);
}

asio::awaitable<
    std::expected<std::vector<std::tuple<core::Uuid, core::Uuid, core::Timestamp>>, Error>>
claim_due(Pool pool, std::chrono::seconds interval, std::chrono::seconds stale,
          std::chrono::seconds active_window, std::int64_t batch) {
  const core::Timestamp now = core::utc_now();
  const core::Timestamp due_cutoff = now - core::Duration::seconds(interval.count());
  const core::Timestamp stale_cutoff = now - core::Duration::seconds(stale.count());
  const core::Timestamp activity_cutoff = now - core::Duration::seconds(active_window.count());
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<std::tuple<core::Uuid, core::Uuid, core::Timestamp>>(
      "UPDATE engine.persona_story_insights SET claimed_at = now() WHERE instance_id IN ( SELECT "
      "psi.instance_id FROM engine.persona_story_insights psi JOIN engine.world_enrollments we ON "
      "we.owner_uid = psi.owner_uid AND we.stories_enabled JOIN engine.persona_instances pi ON "
      "pi.id = psi.instance_id AND pi.status = 'active' WHERE (psi.last_run_at IS NULL OR "
      "psi.last_run_at < $1) AND (psi.claimed_at IS NULL OR psi.claimed_at < $2) AND EXISTS ( "
      "SELECT 1 FROM engine.chat_sessions cs WHERE cs.user_id = psi.owner_uid AND cs.instance_id = "
      "psi.instance_id AND NOT cs.archived AND cs.last_active_at > $3) ORDER BY psi.last_run_at "
      "ASC NULLS FIRST LIMIT $4 FOR UPDATE SKIP LOCKED ) RETURNING instance_id, owner_uid, "
      "claimed_at")
      .bind(due_cutoff)
      .bind(stale_cutoff)
      .bind(activity_cutoff)
      .bind(batch)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<void, Error>> release_claim(Pool pool, core::Uuid instance_id,
                                                          core::Timestamp claimed_at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query("UPDATE engine.persona_story_insights SET claimed_at = NULL WHERE "
                             "instance_id = $1 AND claimed_at = $2")
                  .bind(instance_id)
                  .bind(claimed_at)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> mark_ran(Pool pool, core::Uuid instance_id,
                                                     core::Timestamp claimed_at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done =
      co_await query("UPDATE engine.persona_story_insights SET last_run_at = now(), claimed_at = "
                     "NULL, updated_at = now() WHERE instance_id = $1 AND claimed_at = $2")
          .bind(instance_id)
          .bind(claimed_at)
          .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::optional<StoryPersona>, Error>>
instance_persona(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<StoryPersona>(
      "SELECT pg.name, pg.tip_personality, pg.art_metadata FROM engine.persona_instances pi JOIN "
      "engine.persona_genomes pg ON pg.id = pi.genome_id WHERE pi.id = $1")
      .bind(instance_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::optional<StoryInsightRow>, Error>>
load_insight_row(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  using Columns =
      std::tuple<Json<StoryInsight>, std::string, std::int32_t, std::optional<core::Timestamp>>;
  auto row =
      co_await query_as<Columns>(
          "SELECT to_jsonb(psi.*) - 'instance_id' - 'owner_uid' - 'digest' - 'insight_version' - "
          "'last_run_at' - 'claimed_at' - 'updated_at', digest, insight_version, last_run_at FROM "
          "engine.persona_story_insights psi WHERE instance_id = $1")
          .bind(instance_id)
          .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<StoryInsightRow>{};
  }
  auto& [insight, digest, insight_version, last_run_at] = **row;
  co_return std::optional<StoryInsightRow>{StoryInsightRow{
      .insight = std::move(insight._0),
      .digest = std::move(digest),
      .insight_version = insight_version,
      .last_run_at = last_run_at,
  }};
}

asio::awaitable<std::expected<std::vector<std::tuple<std::string, std::string>>, Error>>
recent_events(Pool pool, core::Uuid instance_id, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<std::tuple<std::string, std::string>>(
                  "SELECT category, content FROM engine.persona_story_events WHERE instance_id = "
                  "$1 ORDER BY created_at DESC LIMIT $2")
                  .bind(instance_id)
                  .bind(limit)
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::ranges::reverse(*rows);
  co_return std::move(*rows);
}

asio::awaitable<std::expected<std::vector<std::tuple<std::string, std::string>>, Error>>
chat_evidence(Pool pool, core::Uuid owner_uid, core::Uuid instance_id, std::uint32_t window_days,
              std::uint8_t cap_turns) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows =
      co_await query_as<std::tuple<core::Uuid, std::string, std::string>>(
          "SELECT cm.session_id, cm.role, cm.content FROM engine.chat_messages cm JOIN "
          "engine.chat_sessions cs ON cs.id = cm.session_id AND NOT cs.archived WHERE cs.user_id = "
          "$1 AND cs.instance_id = $2 AND cs.channel <> 'activity' AND cm.sent_at > now() - "
          "make_interval(days => $3) AND cm.truncated = FALSE AND cm.channel IS NULL AND cm.role "
          "IN ('user', 'assistant') AND cm.assistant_action_type IS DISTINCT FROM 'proactive' "
          "ORDER BY cm.sent_at DESC LIMIT $4")
          .bind(owner_uid)
          .bind(instance_id)
          .bind(static_cast<std::int32_t>(window_days))
          .bind((std::int64_t{cap_turns} * 2) + 2)
          .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::ranges::reverse(*rows);
  // Each session's newest user line that no reply has followed yet.
  std::map<core::Uuid, std::string> pending;
  std::vector<std::tuple<std::string, std::string>> pairs;
  for (auto& [session_id, role, content] : *rows) {
    if (role == "user") {
      pending.insert_or_assign(session_id, std::move(content));
    } else if (auto asked = pending.extract(session_id)) {
      pairs.emplace_back(std::move(asked.mapped()), std::move(content));
    }
  }
  if (pairs.size() > cap_turns) {
    pairs.erase(pairs.begin(), pairs.end() - cap_turns);
  }
  co_return pairs;
}

asio::awaitable<std::expected<std::vector<StoryLifeEvent>, Error>>
life_events(Pool pool, core::Uuid instance_id, core::Timestamp since, core::Timestamp now,
            std::int64_t cap) {
  const std::vector<core::EventKind> special(core::EventKind_SPECIAL.begin(),
                                             core::EventKind_SPECIAL.end());
  std::vector<core::EventKind> every(core::EventKind_ALL.begin(), core::EventKind_ALL.end());
  every.insert(every.end(), special.begin(), special.end());
  std::vector<core::EventKind> scares;
  std::ranges::copy_if(core::EventKind_ALL, std::back_inserter(scares), core::is_false_alarm);
  // What a user's action places points at the user's message, which is not her telling.
  std::vector<core::EventKind> user_pointing;
  std::ranges::copy_if(every, std::back_inserter(user_pointing),
                       [](core::EventKind kind) { return core::together_group(kind).has_value(); });
  std::vector<core::EventKind> left_out;
  std::ranges::copy_if(every, std::back_inserter(left_out), kept_out);

  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  using Columns =
      std::tuple<core::Uuid, std::string, std::optional<core::Uuid>, core::Timestamp,
                 core::Timestamp, std::optional<core::Uuid>, std::optional<std::string>>;
  auto rows =
      co_await query_as<Columns>(
          "WITH e AS ( SELECT p.id, p.kind, p.session_id, p.started_at, p.ends_at, p.message_id, "
          "CASE WHEN ms.archived OR p.kind = ANY($8) THEN NULL ELSE m.content END AS told, "
          "row_number() OVER (ORDER BY p.started_at DESC, p.id DESC) AS rn FROM "
          "engine.persona_events p LEFT JOIN engine.chat_sessions es ON es.id = p.session_id LEFT "
          "JOIN engine.chat_messages m ON m.id = p.message_id LEFT JOIN engine.chat_sessions ms ON "
          "ms.id = m.session_id WHERE p.instance_id = $1 AND p.started_at <= $3 AND (p.started_at "
          ">= $2 OR p.ends_at > $3) AND NOT (p.kind = ANY($5) AND (es.id IS NULL OR es.archived)) "
          "AND NOT (p.kind = ANY($6) AND p.ends_at > $3) AND p.kind <> ALL($7) ) SELECT id, kind, "
          "session_id, started_at, ends_at, message_id, told FROM e WHERE rn <= $4 OR ends_at > $3 "
          "ORDER BY started_at DESC, id DESC")
          .bind(instance_id)
          .bind(since)
          .bind(now)
          .bind(cap)
          .bind(wire_strings(special))
          .bind(wire_strings(scares))
          .bind(wire_strings(left_out))
          .bind(wire_strings(user_pointing))
          .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<StoryLifeEvent> out;
  out.reserve(rows->size());
  for (auto& [id, kind, session_id, started_at, ends_at, message_id, told] : *rows) {
    const auto parsed = core::EventKind_parse(kind);
    if (!parsed) {
      continue;
    }
    out.push_back(StoryLifeEvent{
        .event =
            events::EventRecord{
                .id = id,
                .kind = *parsed,
                .session_id = session_id,
                .started_at = started_at,
                .ends_at = ends_at,
                .message_id = message_id,
                .text = std::nullopt,
                .fkk = false,
            },
        .told = std::move(told),
    });
  }
  co_return out;
}

asio::awaitable<std::expected<std::vector<StoryLifeChoice>, Error>>
life_choices(Pool pool, core::Uuid owner_uid, core::Uuid instance_id, core::Timestamp since,
             std::int64_t cap) {
  Texts kinds;
  for (const auto kind : STORY_CHOICE_KINDS) {
    kinds.emplace_back(as_str(kind));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  using Columns =
      std::tuple<core::Uuid, core::Uuid, std::string, std::string, std::optional<std::int16_t>,
                 core::Timestamp, std::optional<core::Timestamp>, std::optional<core::Uuid>,
                 std::optional<core::Uuid>, std::optional<std::string>,
                 std::optional<std::int64_t>>;
  auto rows =
      co_await query_as<Columns>(
          "SELECT lc.id, lc.session_id, lc.kind, lc.status, lc.tier_gap, lc.asked_at, "
          "lc.resolved_at, lc.message_id, lc.event_id, m.content, round(extract(epoch FROM "
          "e.ends_at - e.started_at) / 3600)::bigint FROM engine.life_choices lc JOIN "
          "engine.chat_sessions cs ON cs.id = lc.session_id AND NOT cs.archived LEFT JOIN "
          "engine.chat_messages m ON m.id = lc.message_id LEFT JOIN engine.persona_events e ON "
          "e.id = lc.event_id WHERE cs.user_id = $1 AND cs.instance_id = $2 AND lc.kind = ANY($3) "
          "AND lc.asked_at >= $4 ORDER BY lc.asked_at DESC, lc.id DESC LIMIT $5")
          .bind(owner_uid)
          .bind(instance_id)
          .bind(kinds)
          .bind(since)
          .bind(cap)
          .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<StoryLifeChoice> out;
  out.reserve(rows->size());
  for (auto& [id, session_id, kind, status, tier_gap, asked_at, resolved_at, message_id, event_id,
              asked, separation_hours] : *rows) {
    out.push_back(StoryLifeChoice{
        .choice =
            life_choices::LifeChoiceRecord{
                .id = id,
                .session_id = session_id,
                .kind = std::move(kind),
                .status = std::move(status),
                .tier_gap = tier_gap,
                .asked_at = asked_at,
                .resolved_at = resolved_at,
                .message_id = message_id,
                .event_id = event_id,
            },
        .asked = std::move(asked),
        .separation_hours = separation_hours,
    });
  }
  co_return out;
}

asio::awaitable<std::expected<std::optional<StoryAffinity>, Error>>
affinity_snapshot(Pool pool, core::Uuid owner_uid, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<StoryAffinity>(
      "SELECT ca.warmth, ca.trust, ca.intrigue, ca.intimacy, ca.patience, ca.tension, ca.bond, "
      "ca.chemistry, ca.relationship_status, ca.cold_war_since IS NOT NULL AS cold_war FROM "
      "engine.companion_affinity ca JOIN engine.chat_sessions cs ON cs.id = ca.session_id AND NOT "
      "cs.archived WHERE ca.user_id = $1 AND ca.instance_id = $2 ORDER BY cs.last_active_at DESC "
      "LIMIT 1")
      .bind(owner_uid)
      .bind(instance_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<void, Error>> persist_round(Pool pool, core::Uuid instance_id,
                                                          core::Uuid owner_uid, StoryRound round) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction: the pool closes it and
  // the server rolls the transaction back.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  const auto cutoff = round.story_date.checked_sub_days(round.retention_days);
  if (!cutoff) {
    throw std::logic_error("`NaiveDate - Days` out of range");
  }
  auto memories =
      co_await query(
          "DELETE FROM engine.persona_story_memories WHERE instance_id = $1 AND story_date < $2")
          .bind(instance_id)
          .bind(*cutoff)
          .execute(**connection);
  if (!memories) {
    co_return std::unexpected(std::move(memories.error()));
  }
  auto events =
      co_await query(
          "DELETE FROM engine.persona_story_events WHERE instance_id = $1 AND story_date < $2")
          .bind(instance_id)
          .bind(*cutoff)
          .execute(**connection);
  if (!events) {
    co_return std::unexpected(std::move(events.error()));
  }
  for (const StoryEventInsert& event : round.events) {
    auto event_id = co_await query_scalar<core::Uuid>(
                        "INSERT INTO engine.persona_story_events (owner_uid, instance_id, "
                        "category, content, story_date) VALUES ($1, $2, $3, $4, $5) RETURNING id")
                        .bind(owner_uid)
                        .bind(instance_id)
                        .bind(event.category)
                        .bind(event.content)
                        .bind(round.story_date)
                        .fetch_one(**connection);
    if (!event_id) {
      co_return std::unexpected(std::move(event_id.error()));
    }
    auto memory =
        co_await query(
            "INSERT INTO engine.persona_story_memories (owner_uid, instance_id, event_id, content, "
            "embedding, story_date) VALUES ($1, $2, $3, $4, $5::vector, $6)")
            .bind(owner_uid)
            .bind(instance_id)
            .bind(*event_id)
            .bind(event.content)
            .bind(event.embedding)
            .bind(round.story_date)
            .execute(**connection);
    if (!memory) {
      co_return std::unexpected(std::move(memory.error()));
    }
  }
  // `$2` to `$26` are the insight's fields in order.
  Query update =
      query("UPDATE engine.persona_story_insights SET city = $2, location = $3, hometown = $4, "
            "nationality = $5, occupation = $6, mbti_guess = $7, love_values = $8, emotional_needs "
            "= $9, life_rhythm = $10, education = $11, family = $12, relationship_history = $13, "
            "social_pattern = $14, future_plans = $15, finance_status = $16, interests = $17, "
            "personality_traits = $18, preferred_gender = $19, age_min = $20, age_max = $21, "
            "deal_breakers = $22, work_history = $23, romance_history = $24, family_of_origin = "
            "$25, user_relationship = $26, digest = $27, insight_version = insight_version + 1, "
            "last_run_at = now(), claimed_at = NULL, updated_at = now() WHERE instance_id = $1 AND "
            "claimed_at = $28")
          .bind(instance_id);
  for (const Member& member : MEMBERS) {
    std::visit([&](auto field) { update = std::move(update).bind(round.insight.*field); }, member);
  }
  auto updated =
      co_await std::move(update).bind(round.digest).bind(round.claimed_at).execute(**connection);
  if (!updated) {
    co_return std::unexpected(std::move(updated.error()));
  }
  if (*updated == 0) {
    // The claim was lost, or a new worldview deleted the row.
    co_return std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  }
  co_return co_await commit(**connection);
}

asio::awaitable<std::expected<std::optional<std::string>, Error>>
fetch_story_digest(Pool pool, core::Uuid owner_uid, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto digest = co_await query_scalar<std::string>(
                    "SELECT psi.digest FROM engine.persona_story_insights psi JOIN "
                    "engine.world_enrollments we ON we.owner_uid = psi.owner_uid AND "
                    "we.stories_enabled WHERE psi.owner_uid = $1 AND psi.instance_id = $2")
                    .bind(owner_uid)
                    .bind(instance_id)
                    .fetch_optional(**connection);
  if (!digest) {
    co_return std::unexpected(std::move(digest.error()));
  }
  if (*digest && core::trim(**digest).empty()) {
    digest->reset();
  }
  co_return std::move(*digest);
}

asio::awaitable<std::expected<std::vector<std::string>, Error>>
search_story_memories(Pool pool, core::Uuid owner_uid, core::Uuid instance_id,
                      std::vector<float> query_embedding, std::int32_t k) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::string>(
      "SELECT content FROM engine.persona_story_memories WHERE owner_uid = $1 AND instance_id = $2 "
      "ORDER BY embedding <=> $3::vector LIMIT $4")
      .bind(owner_uid)
      .bind(instance_id)
      .bind(query_embedding)
      .bind(std::int64_t{k})
      .fetch_all(**connection);
}

asio::awaitable<
    std::expected<std::map<core::Uuid, std::vector<std::tuple<std::string, std::string>>>, Error>>
events_since(Pool pool, core::Uuid owner_uid, core::Timestamp since, std::size_t cap_per_instance) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<std::tuple<core::Uuid, std::string, std::string>>(
                  "SELECT instance_id, category, content FROM engine.persona_story_events WHERE "
                  "owner_uid = $1 AND created_at > $2 ORDER BY created_at ASC")
                  .bind(owner_uid)
                  .bind(since)
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::map<core::Uuid, std::vector<std::tuple<std::string, std::string>>> by_instance;
  for (auto& [instance_id, category, content] : *rows) {
    by_instance[instance_id].emplace_back(std::move(category), std::move(content));
  }
  for (auto& [instance_id, events] : by_instance) {
    if (events.size() > cap_per_instance) {
      events.erase(events.begin(), events.end() - static_cast<std::ptrdiff_t>(cap_per_instance));
    }
  }
  co_return by_instance;
}

} // namespace eros::store::repo::story

namespace eros::store {

using repo::story::MEMBERS;
using repo::story::STORY_INSIGHT_FIELDS;
using repo::story::StoryInsight;

void JsonCodec<StoryInsight>::write(core::json::StructWriter& writer, const StoryInsight& insight) {
  writer.begin_object();
  for (std::size_t i = 0; i < MEMBERS.size(); ++i) {
    writer.field(STORY_INSIGHT_FIELDS.at(i));
    if (const auto* list = std::get_if<repo::story::Texts StoryInsight::*>(&MEMBERS.at(i))) {
      writer.begin_array();
      for (const std::string& item : insight.**list) {
        writer.value(item);
      }
      writer.end_array();
    } else if (const auto* text = std::get_if<repo::story::Text StoryInsight::*>(&MEMBERS.at(i))) {
      writer.value(insight.**text);
    } else {
      writer.value(insight.*std::get<repo::story::Whole StoryInsight::*>(MEMBERS.at(i)));
    }
  }
  writer.end_object();
}

StoryInsight JsonCodec<StoryInsight>::read(core::json::JsonReader& reader) {
  StoryInsight insight;
  const auto read_field = [&](std::size_t i) {
    std::visit([&](auto field) { repo::story::read_into(reader, insight.*field); }, MEMBERS.at(i));
  };
  if (reader.begin_struct("struct StoryInsight")) {
    std::array<bool, STORY_INSIGHT_FIELDS.size()> seen{};
    while (const auto key = reader.next_key()) {
      const auto* const field = std::ranges::find(STORY_INSIGHT_FIELDS, *key);
      if (field == STORY_INSIGHT_FIELDS.end()) {
        reader.skip_value();
        continue;
      }
      const auto i = static_cast<std::size_t>(field - STORY_INSIGHT_FIELDS.begin());
      if (std::exchange(seen.at(i), true)) {
        reader.duplicate_field(*field);
      }
      read_field(i);
    }
    return insight;
  }
  for (std::size_t i = 0; i < MEMBERS.size(); ++i) {
    if (!reader.next_element()) {
      // A list has a default, so a sequence that ends before one lacks the next field after it.
      while (std::holds_alternative<repo::story::Texts StoryInsight::*>(MEMBERS.at(i))) {
        ++i;
      }
      reader.invalid_length(i, "struct StoryInsight with 25 elements");
    }
    read_field(i);
  }
  reader.end_array();
  return insight;
}

} // namespace eros::store
