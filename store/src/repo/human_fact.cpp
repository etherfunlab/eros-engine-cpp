// SPDX-License-Identifier: MIT
#include "eros/store/repo/human_fact.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/human_insight.hpp"
#include "eros/store/repo/row_deletion.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::human_fact {

namespace {

namespace asio = boost::asio;

constexpr auto DOMAINS = std::to_array<std::string_view>({
    "basic_profile",
    "career",
    "education",
    "technology",
    "finance",
    "family",
    "friendship",
    "romance",
    "sexuality",
    "kink",
    "health",
    "mental_health",
    "lifestyle",
    "hobby",
    "ideology",
    "personality",
    "communication",
    "other",
});
constexpr auto CATEGORIES = std::to_array<std::string_view>({
    "fact",
    "preference",
    "aversion",
    "goal",
    "value",
    "habit",
    "skill",
    "event",
    "emotion",
    "relation",
    "communication_style",
    "roleplay_tendency",
    "constraint",
    "other",
});
constexpr auto EVIDENCE_TYPES = std::to_array<std::string_view>({
    "explicit_statement",
    "explicit_agreement",
    "observed_behavior",
    "roleplay_expression",
    "legacy_profile",
    "unknown",
});
constexpr auto TEMPORALITIES =
    std::to_array<std::string_view>({"atemporal", "current", "past", "future", "unknown"});
constexpr auto PERSISTENCES =
    std::to_array<std::string_view>({"stable", "ongoing", "transient", "one_off", "unknown"});
constexpr auto CONFIDENCES = std::to_array<std::string_view>({"high", "medium", "low", "unknown"});

constexpr std::string_view COLUMNS =
    "id, user_id, content, category, domain, evidence_type, temporality, persistence, confidence, "
    "occurrences, session_count, first_seen_at, last_seen_at, group_id";

// The listed value equal to `raw`, else `fallback`: a view of static storage.
std::string_view pick(std::optional<std::string_view> raw,
                      std::span<const std::string_view> allowed, std::string_view fallback) {
  if (!raw) {
    return fallback;
  }
  const auto found = std::ranges::find(allowed, *raw);
  return found == allowed.end() ? fallback : *found;
}

// `obj.get(key).and_then(|x| x.as_str())`: a view into `v`.
std::optional<std::string_view> string_field(const core::Value& v, std::string_view key) {
  const core::Value* field = core::detail::find_field(v, key);
  if (field == nullptr || !field->is_string()) {
    return std::nullopt;
  }
  return field->get_ref<const std::string&>();
}

// Hand the user's profile to the next rebuild after a deletion: the state row exists and is
// locked, a rebuild in flight loses its claim, and the profile is due.
asio::awaitable<std::expected<void, Error>> mark_profile_due(Connection* connection,
                                                             core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto marked = co_await query(
                    "INSERT INTO engine.human_profile_state (user_id, pending_facts, last_fact_at, "
                    "rebuild_due) VALUES ($1, 1, now(), true) ON CONFLICT (user_id) DO UPDATE SET "
                    "claimed_at = NULL, pending_facts = human_profile_state.pending_facts + 1, "
                    "last_fact_at = now(), rebuild_failures = 0, rebuild_due = true")
                    .bind(user_id)
                    .execute(*connection);
  if (!marked) {
    co_return std::unexpected(std::move(marked.error()));
  }
  co_return std::expected<void, Error>{};
}

// Serialise every change to one user's fact groups: placement and both deletes take this lock
// first, inside their transaction.
asio::awaitable<std::expected<void, Error>> lock_user_groups(Connection* connection,
                                                             core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto locked = co_await query(
                    "SELECT pg_advisory_xact_lock(hashtextextended('fact_groups:' || $1::text, 0))")
                    .bind(user_id)
                    .execute(*connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  co_return std::expected<void, Error>{};
}

// The first statements of both deletes, in the order a user's erasure locks: the group lock, then
// the profile state row.
asio::awaitable<std::expected<void, Error>> lock_and_mark(Connection* connection,
                                                          core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto locked = co_await lock_user_groups(connection, user_id);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  co_return co_await mark_profile_due(connection, user_id);
}

// `before.unzip()`.
std::pair<std::optional<core::Timestamp>, std::optional<core::Uuid>>
unzip(const std::optional<std::pair<core::Timestamp, core::Uuid>>& before) {
  if (!before) {
    return {};
  }
  return {before->first, before->second};
}

} // namespace

std::string_view fold_domain(std::optional<std::string_view> raw) {
  if (raw == "politics" || raw == "religion") {
    return "ideology";
  }
  return pick(raw, DOMAINS, "other");
}

std::optional<FactInput> FactInput::from_json(const core::Value& v) {
  const std::optional<std::string_view> raw = string_field(v, "content");
  if (!raw) {
    return std::nullopt;
  }
  const std::string_view content = core::trim(*raw);
  if (content.empty() || human_insight::is_placeholder(content)) {
    return std::nullopt;
  }
  return FactInput{
      .content = std::string(content),
      .category = std::string(pick(string_field(v, "category"), CATEGORIES, "other")),
      .domain = std::string(fold_domain(string_field(v, "domain"))),
      .evidence_type =
          std::string(pick(string_field(v, "evidence_type"), EVIDENCE_TYPES, "unknown")),
      .temporality = std::string(pick(string_field(v, "temporality"), TEMPORALITIES, "unknown")),
      .persistence = std::string(pick(string_field(v, "persistence"), PERSISTENCES, "unknown")),
      .confidence = std::string(pick(string_field(v, "confidence"), CONFIDENCES, "unknown")),
  };
}

Recurrence Recurrence_from_counts(std::int32_t occurrences, std::int32_t session_count) {
  if (session_count >= 2) {
    return Recurrence::RepeatedAcrossSessions;
  }
  return occurrences >= 2 ? Recurrence::RepeatedInSession : Recurrence::Once;
}

std::string_view as_str(Recurrence self) {
  switch (self) {
  case Recurrence::Once:
    return "once";
  case Recurrence::RepeatedInSession:
    return "repeated_in_session";
  case Recurrence::RepeatedAcrossSessions:
    return "repeated_across_sessions";
  }
  std::unreachable();
}

Recurrence HumanFactRow::recurrence() const {
  return Recurrence_from_counts(occurrences, session_count);
}

std::expected<HumanFactRow, Error> from_row(const Row& row,
                                            std::type_identity<HumanFactRow> /*type*/) {
  RowReader r{row};
  return r.finish(HumanFactRow{
      .id = r.get<core::Uuid>("id"),
      .user_id = r.get<core::Uuid>("user_id"),
      .content = r.get<std::string>("content"),
      .category = r.get<std::string>("category"),
      .domain = r.get<std::string>("domain"),
      .evidence_type = r.get<std::string>("evidence_type"),
      .temporality = r.get<std::string>("temporality"),
      .persistence = r.get<std::string>("persistence"),
      .confidence = r.get<std::string>("confidence"),
      .occurrences = r.get<std::int32_t>("occurrences"),
      .session_count = r.get<std::int32_t>("session_count"),
      .first_seen_at = r.get<core::Timestamp>("first_seen_at"),
      .last_seen_at = r.get<core::Timestamp>("last_seen_at"),
      .group_id = r.get<core::Uuid>("group_id"),
  });
}

bool FactGroup::roleplay() const { return facts.front().evidence_type == "roleplay_expression"; }

std::int32_t FactGroup::occurrences() const {
  std::int32_t sum = 0;
  for (const HumanFactRow& fact : facts) {
    sum += fact.occurrences;
  }
  return sum;
}

std::int32_t FactGroup::session_count() const {
  std::int32_t sum = 0;
  for (const HumanFactRow& fact : facts) {
    sum += fact.session_count;
  }
  return sum;
}

Recurrence FactGroup::recurrence() const {
  return Recurrence_from_counts(occurrences(), session_count());
}

core::Timestamp FactGroup::first_seen_at() const {
  return std::ranges::min_element(facts, {}, &HumanFactRow::first_seen_at)->first_seen_at;
}

core::Timestamp FactGroup::last_seen_at() const {
  return std::ranges::max_element(facts, {}, &HumanFactRow::last_seen_at)->last_seen_at;
}

std::expected<UnplacedFact, Error> from_row(const Row& row,
                                            std::type_identity<UnplacedFact> /*type*/) {
  RowReader r{row};
  return r.finish(UnplacedFact{
      .id = r.get<core::Uuid>("id"),
      .user_id = r.get<core::Uuid>("user_id"),
      .roleplay = r.get<bool>("roleplay"),
      .content = r.get<std::string>("content"),
  });
}

asio::awaitable<std::expected<std::uint64_t, Error>>
upsert_run(Pool pool, core::Uuid user_id, std::vector<FactInput> facts, FactSource src) {
  if (facts.empty()) {
    co_return std::uint64_t{0};
  }
  std::vector<std::string> contents;
  std::vector<std::string> categories;
  std::vector<std::string> domains;
  std::vector<std::string> evidence_types;
  std::vector<std::string> temporalities;
  std::vector<std::string> persistences;
  std::vector<std::string> confidences;
  for (FactInput& fact : facts) {
    contents.emplace_back(core::trim(fact.content));
    categories.push_back(std::move(fact.category));
    domains.push_back(std::move(fact.domain));
    evidence_types.push_back(std::move(fact.evidence_type));
    temporalities.push_back(std::move(fact.temporality));
    persistences.push_back(std::move(fact.persistence));
    confidences.push_back(std::move(fact.confidence));
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query(
      "INSERT INTO engine.human_facts (user_id, content, category, domain, evidence_type, "
      "temporality, persistence, confidence, first_seen_at, last_seen_at, first_session_id, "
      "first_message_id, first_run_id, last_session_id, last_message_id, last_run_id) SELECT $1, "
      "content, category, domain, evidence_type, temporality, persistence, confidence, now(), "
      "now(), $9, $10, $11, $9, $10, $11 FROM ( SELECT DISTINCT ON ((evidence_type = "
      "'roleplay_expression'), md5(engine.fact_norm(content))) content, category, domain, "
      "evidence_type, temporality, persistence, confidence FROM unnest($2::text[], $3::text[], "
      "$4::text[], $5::text[], $6::text[], $7::text[], $8::text[]) WITH ORDINALITY AS t(content, "
      "category, domain, evidence_type, temporality, persistence, confidence, ord) ORDER BY "
      "(evidence_type = 'roleplay_expression'), md5(engine.fact_norm(content)), ord ) AS batch "
      "WHERE NOT EXISTS (SELECT 1 FROM engine.user_erasures WHERE user_id = $1) ON CONFLICT "
      "(user_id, roleplay, content_hash) DO UPDATE SET occurrences = human_facts.occurrences + 1, "
      "session_count = human_facts.session_count + CASE WHEN human_facts.last_session_id IS "
      "DISTINCT FROM EXCLUDED.last_session_id THEN 1 ELSE 0 END, last_seen_at = "
      "GREATEST(human_facts.last_seen_at, now()), last_session_id = EXCLUDED.last_session_id, "
      "last_message_id = EXCLUDED.last_message_id, last_run_id = EXCLUDED.last_run_id")
      .bind(user_id)
      .bind(contents)
      .bind(categories)
      .bind(domains)
      .bind(evidence_types)
      .bind(temporalities)
      .bind(persistences)
      .bind(confidences)
      .bind(src.session_id)
      .bind(src.message_id)
      .bind(src.run_id)
      .execute(**connection);
}

asio::awaitable<std::expected<std::vector<HumanFactRow>, Error>> list_for_user(Pool pool,
                                                                               core::Uuid user_id) {
  std::string sql = std::format("SELECT {} FROM engine.human_facts WHERE user_id = $1 ORDER BY "
                                "occurrences DESC, last_seen_at DESC",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<HumanFactRow>(std::move(sql)).bind(user_id).fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<HumanFactRow>, Error>>
list_changes(Pool pool, core::Timestamp since, core::Uuid after_id, std::int64_t limit) {
  std::string sql = std::format("SELECT {} FROM engine.human_facts WHERE (last_seen_at, id) > ($1, "
                                "$2) ORDER BY last_seen_at, id LIMIT $3",
                                COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<HumanFactRow>(std::move(sql))
      .bind(since)
      .bind(after_id)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<UnplacedFact>, Error>> unplaced(Pool pool,
                                                                          std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<UnplacedFact>(
      "SELECT id, user_id, roleplay, content FROM engine.human_facts WHERE embedding IS NULL ORDER "
      "BY first_seen_at, id LIMIT $1")
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<Placement, Error>>
place(Pool pool, UnplacedFact fact, std::vector<float> embedding, double threshold) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto locked = co_await lock_user_groups(&**connection, fact.user_id);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  auto nearest = co_await query_as<std::tuple<core::Uuid, double>>(
                     "SELECT group_id, 1 - (embedding <=> $3::vector) FROM (SELECT DISTINCT ON "
                     "(group_id) group_id, embedding FROM engine.human_facts WHERE user_id = $1 "
                     "AND roleplay = $2 AND embedding IS NOT NULL ORDER BY group_id, "
                     "first_seen_at, id) AS anchors ORDER BY embedding <=> $3::vector LIMIT 1")
                     .bind(fact.user_id)
                     .bind(fact.roleplay)
                     .bind(embedding)
                     .fetch_optional(**connection);
  if (!nearest) {
    co_return std::unexpected(std::move(nearest.error()));
  }
  std::optional<core::Uuid> joined;
  if (*nearest) {
    const auto& [group_id, similarity] = **nearest;
    if (similarity >= threshold) {
      joined = group_id;
    }
  }
  auto written = co_await query("UPDATE engine.human_facts SET embedding = $2::vector, group_id = "
                                "COALESCE($3, group_id) WHERE id = $1 AND embedding IS NULL")
                     .bind(fact.id)
                     .bind(embedding)
                     .bind(joined)
                     .execute(**connection);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  if (*written == 0) {
    co_return Placement::Skipped;
  }
  co_return joined ? Placement::Joined : Placement::Alone;
}

asio::awaitable<std::expected<std::vector<HumanFactRow>, Error>>
list_owned(Pool pool, core::Uuid user_id,
           std::optional<std::pair<core::Timestamp, core::Uuid>> before, std::int64_t limit) {
  std::string sql = std::format(
      "SELECT {} FROM engine.human_facts WHERE user_id = $1 AND ($2::timestamptz IS NULL OR "
      "(first_seen_at, id) < ($2, $3)) ORDER BY first_seen_at DESC, id DESC LIMIT $4",
      COLUMNS);
  const auto [at, id] = unzip(before);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<HumanFactRow>(std::move(sql))
      .bind(user_id)
      .bind(at)
      .bind(id)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<bool, Error>> delete_owned(Pool pool, core::Uuid user_id,
                                                         core::Uuid fact_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto marked = co_await lock_and_mark(&**connection, user_id);
  if (!marked) {
    co_return std::unexpected(std::move(marked.error()));
  }
  auto deleted = co_await query("DELETE FROM engine.human_facts WHERE id = $1 AND user_id = $2")
                     .bind(fact_id)
                     .bind(user_id)
                     .execute(**connection);
  if (!deleted) {
    co_return std::unexpected(std::move(deleted.error()));
  }
  if (*deleted == 0) {
    auto rolled_back = co_await rollback(**connection);
    if (!rolled_back) {
      co_return std::unexpected(std::move(rolled_back.error()));
    }
    co_return false;
  }
  auto recorded =
      co_await row_deletion::insert_in_tx(**connection, row_deletion::KIND_FACT, fact_id);
  if (!recorded) {
    co_return std::unexpected(std::move(recorded.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return true;
}

asio::awaitable<std::expected<std::vector<FactGroup>, Error>>
list_groups_owned(Pool pool, core::Uuid user_id,
                  std::optional<std::pair<core::Timestamp, core::Uuid>> before,
                  std::int64_t limit) {
  std::string sql =
      std::format("WITH page AS ( SELECT group_id AS page_group, min(first_seen_at) AS "
                  "page_first_seen FROM engine.human_facts WHERE user_id = $1 GROUP BY group_id "
                  "HAVING $2::timestamptz IS NULL OR (min(first_seen_at), group_id) < ($2, $3) "
                  "ORDER BY page_first_seen DESC, page_group DESC LIMIT $4) SELECT {} FROM page "
                  "JOIN engine.human_facts ON user_id = $1 AND group_id = page.page_group ORDER BY "
                  "page_first_seen DESC, page_group DESC, occurrences DESC, first_seen_at, id",
                  COLUMNS);
  const auto [at, id] = unzip(before);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<HumanFactRow>(std::move(sql))
                  .bind(user_id)
                  .bind(at)
                  .bind(id)
                  .bind(limit)
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  // Rows arrive group by group, in page order.
  std::vector<FactGroup> groups;
  for (HumanFactRow& row : *rows) {
    if (groups.empty() || groups.back().group_id != row.group_id) {
      groups.push_back(FactGroup{.group_id = row.group_id, .facts = {}});
    }
    groups.back().facts.push_back(std::move(row));
  }
  co_return groups;
}

asio::awaitable<std::expected<bool, Error>> delete_group_owned(Pool pool, core::Uuid user_id,
                                                               core::Uuid group_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto marked = co_await lock_and_mark(&**connection, user_id);
  if (!marked) {
    co_return std::unexpected(std::move(marked.error()));
  }
  auto ids = co_await query_scalar<core::Uuid>(
                 "DELETE FROM engine.human_facts WHERE user_id = $1 AND group_id = $2 RETURNING id")
                 .bind(user_id)
                 .bind(group_id)
                 .fetch_all(**connection);
  if (!ids) {
    co_return std::unexpected(std::move(ids.error()));
  }
  if (ids->empty()) {
    auto rolled_back = co_await rollback(**connection);
    if (!rolled_back) {
      co_return std::unexpected(std::move(rolled_back.error()));
    }
    co_return false;
  }
  auto recorded =
      co_await row_deletion::insert_many_in_tx(**connection, row_deletion::KIND_FACT, *ids);
  if (!recorded) {
    co_return std::unexpected(std::move(recorded.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return true;
}

} // namespace eros::store::repo::human_fact
