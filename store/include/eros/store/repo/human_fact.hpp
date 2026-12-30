// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `HumanFactRepo` (`human_fact.rs`): the ledger of distinct facts mined about a user
// (`engine.human_facts`), one row per fact, counted again each time the extractor sees it, and the
// groups of facts that state the same thing.

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::human_fact {

// `fold_domain`: a domain of the ledger's vocabulary. `politics` and `religion` fold into
// `ideology`, anything unlisted into `other`.
std::string_view fold_domain(std::optional<std::string_view> raw);

// `FactInput`: one extracted fact, every label inside its vocabulary.
struct FactInput {
  std::string content;
  std::string category;
  std::string domain;
  std::string evidence_type;
  std::string temporality;
  std::string persistence;
  std::string confidence;

  // One element of the extractor's fact array. None when it is no object or its `content` is
  // blank or a placeholder; a missing or unlisted label folds to `other` (category, domain) or
  // `unknown`.
  static std::optional<FactInput> from_json(const core::Value& v);

  bool operator==(const FactInput&) const = default;
};

// `FactSource`: where one extraction run saw its facts.
struct FactSource {
  std::optional<core::Uuid> session_id;
  std::optional<core::Uuid> message_id;
  std::optional<core::Uuid> run_id;
};

// `Recurrence`: how often a fact has come up.
enum class Recurrence : std::uint8_t { Once, RepeatedInSession, RepeatedAcrossSessions };

// `Recurrence::from_counts`: the tier of a fact or group seen `occurrences` times in
// `session_count` sessions.
Recurrence Recurrence_from_counts(std::int32_t occurrences, std::int32_t session_count);
std::string_view as_str(Recurrence self);

// `HumanFactRow`, read by column name.
struct HumanFactRow {
  core::Uuid id;
  core::Uuid user_id;
  std::string content;
  std::string category;
  std::string domain;
  std::string evidence_type;
  std::string temporality;
  std::string persistence;
  std::string confidence;
  std::int32_t occurrences = 0;
  std::int32_t session_count = 0;
  core::Timestamp first_seen_at;
  core::Timestamp last_seen_at;
  // Shared by the user's rows that state the same thing.
  core::Uuid group_id;

  [[nodiscard]] Recurrence recurrence() const;

  bool operator==(const HumanFactRow&) const = default;
};

std::expected<HumanFactRow, Error> from_row(const Row& row, std::type_identity<HumanFactRow> type);

// `FactGroup`: the user's rows sharing a `group_id`. Every attribute of the group is derived from
// them.
struct FactGroup {
  core::Uuid group_id;
  // Never empty; by occurrences (most first), then `first_seen_at`, then `id`, so the first is
  // the group's representative.
  std::vector<HumanFactRow> facts;

  [[nodiscard]] bool roleplay() const;
  // Both are sums over the members.
  [[nodiscard]] std::int32_t occurrences() const;
  [[nodiscard]] std::int32_t session_count() const;
  [[nodiscard]] Recurrence recurrence() const;
  [[nodiscard]] core::Timestamp first_seen_at() const;
  [[nodiscard]] core::Timestamp last_seen_at() const;

  bool operator==(const FactGroup&) const = default;
};

// `UnplacedFact`: a row the fact-group sweeper has not placed yet.
struct UnplacedFact {
  core::Uuid id;
  core::Uuid user_id;
  bool roleplay = false;
  std::string content;

  bool operator==(const UnplacedFact&) const = default;
};

std::expected<UnplacedFact, Error> from_row(const Row& row, std::type_identity<UnplacedFact> type);

// `Placement`: the row took an earlier fact's group, stays its own group, or was gone or already
// placed and nothing was written.
enum class Placement : std::uint8_t { Joined, Alone, Skipped };

// `upsert_run`: record one run's facts in one statement; how many rows it inserted or counted
// again. A fact already in the ledger keeps its text, labels and first pointers. Facts of the run
// with one normalised text count once, the first of them. 0 for an erased user.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
upsert_run(Pool pool, core::Uuid user_id, std::vector<FactInput> facts, FactSource src);

// `list_for_user`: the user's facts, by occurrences, then `last_seen_at`, both descending.
boost::asio::awaitable<std::expected<std::vector<HumanFactRow>, Error>>
list_for_user(Pool pool, core::Uuid user_id);

// `list_changes`: at most `limit` rows changed strictly after `(since, after_id)`, in
// `(last_seen_at, id)` order.
boost::asio::awaitable<std::expected<std::vector<HumanFactRow>, Error>>
list_changes(Pool pool, core::Timestamp since, core::Uuid after_id, std::int64_t limit);

// `unplaced`: at most `limit` unplaced rows of all users, by `(first_seen_at, id)`.
boost::asio::awaitable<std::expected<std::vector<UnplacedFact>, Error>>
unplaced(Pool pool, std::int64_t limit);

// `place`: store the row's vector and, when the nearest group anchor of the user's placed rows of
// the same roleplay flag has a cosine similarity of at least `threshold`, that group; in one
// transaction under the user's group lock, and only while the row is unplaced. A group's anchor is
// its earliest placed member.
boost::asio::awaitable<std::expected<Placement, Error>>
place(Pool pool, UnplacedFact fact, std::vector<float> embedding, double threshold);

// `list_owned`: at most `limit` of the user's facts, newest first by `(first_seen_at, id)`,
// strictly before `before` when given.
boost::asio::awaitable<std::expected<std::vector<HumanFactRow>, Error>>
list_owned(Pool pool, core::Uuid user_id,
           std::optional<std::pair<core::Timestamp, core::Uuid>> before, std::int64_t limit);

// `delete_owned`: delete one of the user's facts, mark the profile due for a rebuild, releasing
// any claim on it, and record the tombstone, in one transaction under the user's group lock. False,
// with nothing written, when the user has no such fact.
boost::asio::awaitable<std::expected<bool, Error>> delete_owned(Pool pool, core::Uuid user_id,
                                                                core::Uuid fact_id);

// `list_groups_owned`: at most `limit` of the user's fact groups, newest first by the group's
// `(first_seen_at, group_id)`, strictly before `before` when given, read in one statement.
boost::asio::awaitable<std::expected<std::vector<FactGroup>, Error>>
list_groups_owned(Pool pool, core::Uuid user_id,
                  std::optional<std::pair<core::Timestamp, core::Uuid>> before, std::int64_t limit);

// `delete_group_owned`: `delete_owned` for every fact of the group, one tombstone each. False,
// with nothing written, when no fact of the user is in it.
boost::asio::awaitable<std::expected<bool, Error>> delete_group_owned(Pool pool, core::Uuid user_id,
                                                                      core::Uuid group_id);

} // namespace eros::store::repo::human_fact
