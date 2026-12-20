// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `CharacterInsightRepo` (`character_insight.rs`): the character's conversation-derived
// profile, keyed on the persona instance.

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

// `load`.
boost::asio::awaitable<std::expected<std::optional<CharacterInsightsRow>, Error>>
load(Pool pool, core::Uuid instance_id);

} // namespace eros::store::repo::character_insight
