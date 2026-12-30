// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `StoryRepo` (`story.rs`): the lives of the personas between chats.
// `engine.persona_story_insights` holds one row per persona, its life base and the story sweeper's
// schedule in one; `engine.persona_story_events` logs what happened, and
// `engine.persona_story_memories` holds each event again with its embedding.

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

namespace eros::store::repo::story {

// `StoryInsight`'s fields, in declaration order: the insight columns of the table, and the keys of
// its JSON form.
inline constexpr std::array<std::string_view, 25> STORY_INSIGHT_FIELDS{
    "city",
    "location",
    "hometown",
    "nationality",
    "occupation",
    "mbti_guess",
    "love_values",
    "emotional_needs",
    "life_rhythm",
    "education",
    "family",
    "relationship_history",
    "social_pattern",
    "future_plans",
    "finance_status",
    "interests",
    "personality_traits",
    "preferred_gender",
    "age_min",
    "age_max",
    "deal_breakers",
    "work_history",
    "romance_history",
    "family_of_origin",
    "user_relationship",
};

// `StoryInsight`: the persona's life base. Its JSON form is `JsonCodec<StoryInsight>`, below.
struct StoryInsight {
  std::optional<std::string> city;
  std::optional<std::string> location;
  std::optional<std::string> hometown;
  std::optional<std::string> nationality;
  std::optional<std::string> occupation;
  std::optional<std::string> mbti_guess;
  std::optional<std::string> love_values;
  std::optional<std::string> emotional_needs;
  std::optional<std::string> life_rhythm;
  std::optional<std::string> education;
  std::optional<std::string> family;
  std::optional<std::string> relationship_history;
  std::optional<std::string> social_pattern;
  std::optional<std::string> future_plans;
  std::optional<std::string> finance_status;
  std::vector<std::string> interests;
  std::vector<std::string> personality_traits;
  std::optional<std::string> preferred_gender;
  std::optional<std::int32_t> age_min;
  std::optional<std::int32_t> age_max;
  std::vector<std::string> deal_breakers;
  std::optional<std::string> work_history;
  std::optional<std::string> romance_history;
  std::optional<std::string> family_of_origin;
  std::optional<std::string> user_relationship;

  bool operator==(const StoryInsight&) const = default;
};

// `StoryPersona`: the genome's display data.
struct StoryPersona {
  std::string name;
  std::optional<std::string> tip_personality;
  core::Value art_metadata;

  bool operator==(const StoryPersona&) const = default;
};

std::expected<StoryPersona, Error> from_row(const Row& row, std::type_identity<StoryPersona> type);

// `StoryInsightRow`. No `last_run_at` marks a life not begun.
struct StoryInsightRow {
  StoryInsight insight;
  std::string digest;
  std::int32_t insight_version = 0;
  std::optional<core::Timestamp> last_run_at;

  bool operator==(const StoryInsightRow&) const = default;
};

// `StoryAffinity`.
struct StoryAffinity {
  double warmth = 0;
  double trust = 0;
  double intrigue = 0;
  double intimacy = 0;
  double patience = 0;
  double tension = 0;
  double bond = 0;
  double chemistry = 0;
  // The wire key of the pair's status, such as `none` or `dating`.
  std::string relationship_status;
  bool cold_war = false;

  bool operator==(const StoryAffinity&) const = default;
};

std::expected<StoryAffinity, Error> from_row(const Row& row,
                                             std::type_identity<StoryAffinity> type);

// `StoryEventInsert`.
struct StoryEventInsert {
  std::string category;
  std::string content;
  std::vector<float> embedding;
};

// `StoryLifeEvent`: `told` is the narration, none when untold, the message is gone, its session is
// archived, or the row points at a user's message.
struct StoryLifeEvent {
  events::EventRecord event;
  std::optional<std::string> told;

  bool operator==(const StoryLifeEvent&) const = default;
};

// `StoryLifeChoice`: `asked` is the ask's text, none when the message is gone, and
// `separation_hours` the length of the event it placed, in whole hours, rounded.
struct StoryLifeChoice {
  life_choices::LifeChoiceRecord choice;
  std::optional<std::string> asked;
  std::optional<std::int64_t> separation_hours;

  bool operator==(const StoryLifeChoice&) const = default;
};

// What `persist_round` writes, upstream's arguments of the same names.
struct StoryRound {
  StoryInsight insight;
  std::string digest;
  std::vector<StoryEventInsert> events;
  core::NaiveDate story_date;
  std::uint32_t retention_days = 0;
  // The token `claim_due` gave.
  core::Timestamp claimed_at;
};

// `ensure_insight_rows`: a story row for each of the first `roster_cap` active personas, earliest
// created first, of every owner whose stories are on; the rows inserted.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
ensure_insight_rows(Pool pool, std::int64_t roster_cap);

// `claim_due`: claim up to `batch` active personas of owners whose stories are on, with no claim
// younger than `stale`, not run within `interval`, and whose pair chatted within `active_window`.
// Each as instance, owner and the `claimed_at` just written, the token the functions below take. In
// no particular order.
boost::asio::awaitable<
    std::expected<std::vector<std::tuple<core::Uuid, core::Uuid, core::Timestamp>>, Error>>
claim_due(Pool pool, std::chrono::seconds interval, std::chrono::seconds stale,
          std::chrono::seconds active_window, std::int64_t batch);

// `release_claim`: give the claim up after a failed round, so that the persona is due again.
boost::asio::awaitable<std::expected<void, Error>> release_claim(Pool pool, core::Uuid instance_id,
                                                                 core::Timestamp claimed_at);

// `mark_ran`: stamp a round that produced nothing to persist, and release the claim.
boost::asio::awaitable<std::expected<void, Error>> mark_ran(Pool pool, core::Uuid instance_id,
                                                            core::Timestamp claimed_at);

// `instance_persona`: none for a persona without a genome.
boost::asio::awaitable<std::expected<std::optional<StoryPersona>, Error>>
instance_persona(Pool pool, core::Uuid instance_id);

// `load_insight_row`.
boost::asio::awaitable<std::expected<std::optional<StoryInsightRow>, Error>>
load_insight_row(Pool pool, core::Uuid instance_id);

// `recent_events`: the persona's `limit` newest story events as category and content, oldest first.
boost::asio::awaitable<std::expected<std::vector<std::tuple<std::string, std::string>>, Error>>
recent_events(Pool pool, core::Uuid instance_id, std::int64_t limit);

// `chat_evidence`: the pair's last `cap_turns` exchanges of the past `window_days`, as the user's
// line and the reply to it, oldest first, across its live sessions but within one session each. A
// date's turns and proactive messages are left out.
boost::asio::awaitable<std::expected<std::vector<std::tuple<std::string, std::string>>, Error>>
chat_evidence(Pool pool, core::Uuid owner_uid, core::Uuid instance_id, std::uint32_t window_days,
              std::uint8_t cap_turns);

// `life_events`: the `cap` newest life events started in `[since, now]`, and any still under way at
// `now`, newest first. Left out: a placed kind drawn from no live session, a false alarm under way,
// the nude, sex and other private together kinds, a custom one, and a date.
boost::asio::awaitable<std::expected<std::vector<StoryLifeEvent>, Error>>
life_events(Pool pool, core::Uuid instance_id, core::Timestamp since, core::Timestamp now,
            std::int64_t cap);

// `life_choices`: the `cap` newest status choices, and asks for space, put to the user since
// `since` in the pair's live sessions, newest first.
boost::asio::awaitable<std::expected<std::vector<StoryLifeChoice>, Error>>
life_choices(Pool pool, core::Uuid owner_uid, core::Uuid instance_id, core::Timestamp since,
             std::int64_t cap);

// `affinity_snapshot`: the affinity of the pair's live session last active.
boost::asio::awaitable<std::expected<std::optional<StoryAffinity>, Error>>
affinity_snapshot(Pool pool, core::Uuid owner_uid, core::Uuid instance_id);

// `persist_round`: one story round in one transaction: the events and memories past retention
// deleted, the new ones inserted, the story row rewritten and its claim released. `RowNotFound`,
// and nothing written, when the claim is lost or the row gone.
boost::asio::awaitable<std::expected<void, Error>>
persist_round(Pool pool, core::Uuid instance_id, core::Uuid owner_uid, StoryRound round);

// `fetch_story_digest`: the persona's digest; none for an owner whose stories are off, or a blank
// one.
boost::asio::awaitable<std::expected<std::optional<std::string>, Error>>
fetch_story_digest(Pool pool, core::Uuid owner_uid, core::Uuid instance_id);

// `search_story_memories`: the `k` story memories of one persona nearest to `query_embedding`.
boost::asio::awaitable<std::expected<std::vector<std::string>, Error>>
search_story_memories(Pool pool, core::Uuid owner_uid, core::Uuid instance_id,
                      std::vector<float> query_embedding, std::int32_t k);

// `events_since`: by persona, the owner's story events after `since` as category and content, the
// `cap_per_instance` newest, oldest first.
boost::asio::awaitable<
    std::expected<std::map<core::Uuid, std::vector<std::tuple<std::string, std::string>>>, Error>>
events_since(Pool pool, core::Uuid owner_uid, core::Timestamp since, std::size_t cap_per_instance);

} // namespace eros::store::repo::story

// serde's derived forms of `StoryInsight`: every field is written, `null` when none; a field may be
// missing when read, and an unknown one is ignored.
template <> struct eros::store::JsonCodec<eros::store::repo::story::StoryInsight> {
  static constexpr std::string_view RUST_NAME = "eros_engine_store::story::StoryInsight";
  static void write(core::json::StructWriter& writer, const repo::story::StoryInsight& insight);
  static repo::story::StoryInsight read(core::json::JsonReader& reader);
};
