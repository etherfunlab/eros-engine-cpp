// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `CharacterInsightRepo` (`character_insight.rs`): the character's conversation-derived
// profile, keyed on the persona instance.

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace eros::store::repo::character_insight {

// `CharacterColumns`: the columns an extraction writes.
struct CharacterColumns {
  std::optional<std::string> location;
  std::optional<std::string> occupation;
  std::optional<std::string> current_situation;
  std::optional<std::string> desires;
  std::optional<std::string> vulnerabilities;
  std::optional<std::string> habits;
  std::optional<std::string> personal_values;
  std::vector<std::string> likes;
  std::vector<std::string> dislikes;
  std::vector<std::string> relationships;

  bool operator==(const CharacterColumns&) const = default;
};

// `project_columns`: the columns of an extraction object. A scalar that is no string is none, a
// list keeps its strings.
CharacterColumns project_columns(const core::Value& insights);

// `CharacterInsightsRow`, read by column name.
struct CharacterInsightsRow {
  core::Uuid instance_id;
  std::optional<std::string> location;
  std::optional<std::string> occupation;
  std::optional<std::string> current_situation;
  std::optional<std::string> desires;
  std::optional<std::string> vulnerabilities;
  std::optional<std::string> habits;
  std::optional<std::string> personal_values;
  std::vector<std::string> likes;
  std::vector<std::string> dislikes;
  std::vector<std::string> relationships;
  core::Timestamp updated_at;

  bool operator==(const CharacterInsightsRow&) const = default;
};

std::expected<CharacterInsightsRow, Error> from_row(const Row& row,
                                                    std::type_identity<CharacterInsightsRow> type);

// `existing_as_extraction_json`: the row as an extraction object, with only the fields that hold
// something.
core::Value existing_as_extraction_json(const CharacterInsightsRow& row);

// `apply_extraction`: merge an extraction into the instance's row and append the merged row to
// `engine.character_insights_snapshot`, in one statement. An absent scalar and an empty list keep
// what is stored; an empty string overwrites it. An object with none of the fields writes nothing.
boost::asio::awaitable<std::expected<void, Error>>
apply_extraction(Pool pool, core::Uuid instance_id, core::Value insights);

// `apply_extraction_if_live`: `apply_extraction` while `live_session_id` is live, checked and
// written in one transaction holding that session's row. Whether it was live.
boost::asio::awaitable<std::expected<bool, Error>>
apply_extraction_if_live(Pool pool, core::Uuid live_session_id, core::Uuid instance_id,
                         core::Value insights);

// `load`.
boost::asio::awaitable<std::expected<std::optional<CharacterInsightsRow>, Error>>
load(Pool pool, core::Uuid instance_id);

// `CharacterInsightEventInsert`: one `engine.character_insights_events` row.
struct CharacterInsightEventInsert {
  core::Uuid run_id;
  core::Uuid instance_id;
  std::optional<core::Uuid> session_id;
  std::optional<core::Uuid> message_id;
  std::string stage;
  std::string status;
  // `{facts, details}` (stage `extraction`), the structured object with `_existing_keys` (stage
  // `structuring`), or `parse_error_payload`.
  std::optional<core::Value> payload;
  // What `record_generation` returned, never the response's own id.
  std::optional<std::string> generation_id;
};

// `CharacterInsightEventRepo::record`: append one row.
boost::asio::awaitable<std::expected<void, Error>> record(Pool pool,
                                                          CharacterInsightEventInsert ev);

} // namespace eros::store::repo::character_insight
