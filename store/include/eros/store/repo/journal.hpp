// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `journal.rs`: the relationship journal, dated moments of one relationship. Its
// writers run on a pool, or on the caller's connection inside its transaction.

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::journal {

// Characters a model-written journal summary keeps.
inline constexpr std::size_t JOURNAL_SUMMARY_MAX_CHARS = 200;

// `JournalRow`: every column but the embedding.
struct JournalRow {
  core::Uuid id;
  core::Uuid instance_id;
  core::NaiveDate occurred_on;
  std::string kind;
  std::string realm;
  std::string summary;
  std::string source;
  std::optional<core::Uuid> message_id;
  std::optional<core::Uuid> affinity_event_id;
  std::optional<std::string> dedup_key;
  std::optional<core::NaiveDate> due_on;
  std::string recurrence;
  core::Timestamp created_at;

  bool operator==(const JournalRow&) const = default;
};

std::expected<JournalRow, Error> from_row(const Row& row, std::type_identity<JournalRow> type);

// `JournalInsert`.
struct JournalInsert {
  core::Uuid instance_id;
  core::NaiveDate occurred_on;
  std::string kind;
  // `real` or `roleplay`.
  std::string realm;
  std::string summary;
  // `llm` or `engine`.
  std::string source;
  std::optional<core::Uuid> message_id;
  std::optional<core::Uuid> affinity_event_id;
  // None marks a repeatable kind; a key is unique per relationship.
  std::optional<std::string> dedup_key;
  std::optional<core::NaiveDate> due_on;
  // `none`, `monthly_then_yearly` or `on_due`.
  std::string recurrence;
  std::optional<std::vector<float>> embedding;

  bool operator==(const JournalInsert&) const = default;
};

// `local_date`: the calendar date of `at` in `tz`, in UTC without one.
core::NaiveDate local_date(core::Timestamp at, std::optional<core::tz::Zone> tz);

// `insert_journal`: inside the caller's transaction or on its own connection. None when the
// `dedup_key` was already taken. The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_journal(Connection& connection, JournalInsert j);

// `first_meet`: the relationship's first chat, on `on`.
JournalInsert first_meet(core::Uuid instance_id, core::NaiveDate on);

// `tier_reached`: `line` first reached the label `label_key` (`label_zh` in words), at the
// affinity event `event_id`.
JournalInsert tier_reached(core::Uuid instance_id, core::AffinityLine line,
                           std::string_view label_key, std::string_view label_zh,
                           core::Uuid event_id, core::NaiveDate on);

// `gift`: an accepted gift, give or tip. A tip never carries its amount; a named item is quoted by
// name.
JournalInsert gift(core::Uuid instance_id, core::Uuid message_id, core::NaiveDate on,
                   std::optional<std::string_view> item_name, bool is_tip);

// `first_kiss`: the first kiss the persona accepted, a `kiss` or a `french_kiss`.
JournalInsert first_kiss(core::Uuid instance_id, core::Uuid message_id, core::NaiveDate on);

// `date`: that a date took place, one row per activity, pointing at the invitation.
JournalInsert date(core::Uuid instance_id, core::Uuid activity_id,
                   std::optional<core::Uuid> message_id, core::NaiveDate on, std::string_view place,
                   std::string_view content);

// `date_moment`: a milestone the activity judge read in a date, its summary on one line and cut to
// `JOURNAL_SUMMARY_MAX_CHARS`. A `first_intimacy` takes the key `first_intimacy:real`; every other
// kind is repeatable. A `due_on` brings it back on that day.
JournalInsert date_moment(core::Uuid instance_id, core::NaiveDate on, std::string_view kind,
                          std::string_view summary, std::optional<core::NaiveDate> due_on);

// `accepted_moment`: the moment an accepted action leaves in the journal, read from the row's
// stored `metadata.action`; none for an action that leaves none or does not parse.
std::optional<JournalInsert> accepted_moment(core::Value action, core::Uuid instance_id,
                                             core::Uuid message_id, core::NaiveDate on);

// `record_label_moves`: on the transaction that wrote `event_id`, a label first reached above the
// line's start becomes a `tier_reached` row; a line that falls takes back the rows of the labels
// it fell below, if they are under 24 hours old. The connection must outlive the returned
// operation.
boost::asio::awaitable<std::expected<void, Error>>
record_label_moves(Connection& connection, core::Affinity before, core::Affinity after,
                   core::Uuid event_id, core::NaiveDate on);

// `insert`: store a row; none when its `dedup_key` was already taken.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>> insert(Pool pool,
                                                                               JournalInsert j);

// `insert_if_claimed`: `insert`, but only while the relationship's scan claim is live.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
insert_if_claimed(Pool pool, JournalInsert j);

// `recurring`: the real-world rows that come back around, oldest first.
boost::asio::awaitable<std::expected<std::vector<JournalRow>, Error>>
recurring(Pool pool, core::Uuid instance_id);

// `search`: the `k` embedded rows nearest to `query`, nearest first.
boost::asio::awaitable<std::expected<std::vector<JournalRow>, Error>>
search(Pool pool, core::Uuid instance_id, std::vector<float> query, std::int32_t k);

// `pending_embeddings`: the id and summary of up to `limit` rows still waiting for a vector, oldest
// first, across all relationships.
boost::asio::awaitable<std::expected<std::vector<std::pair<core::Uuid, std::string>>, Error>>
pending_embeddings(Pool pool, std::int64_t limit);

// `set_embeddings`: store the vectors of `rows`, all or none.
boost::asio::awaitable<std::expected<void, Error>>
set_embeddings(Pool pool, std::vector<std::pair<core::Uuid, std::vector<float>>> rows);

// `first_meet_date`: the date, in `tz` (UTC without one), of the relationship's earliest chat
// row across its live text and voice sessions.
boost::asio::awaitable<std::expected<std::optional<core::NaiveDate>, Error>>
first_meet_date(Pool pool, core::Uuid instance_id, std::optional<core::tz::Zone> tz);

} // namespace eros::store::repo::journal
