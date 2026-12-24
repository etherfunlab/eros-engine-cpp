// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `HumanInsightRepo` (`human_insight.rs`): the conversation-derived user profile.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace eros::store::repo::human_insight {

// `is_placeholder`: whether `s` carries no information: blank, a schema-echo token (`string`,
// `null`, `unknown`, `N/A`, `未知`, `无`), or a `<…>` or `「<…>」` template slot left unfilled.
bool is_placeholder(std::string_view s);

// `HumanInsightsRow`.
struct HumanInsightsRow {
  core::Uuid user_id;
  std::optional<std::string> occupation;
  std::optional<std::string> mbti_guess;
  std::optional<std::string> love_values;
  std::optional<std::string> emotional_needs;
  std::optional<std::string> life_rhythm;
  std::vector<std::string> interests;
  std::vector<std::string> personality_traits;
  std::vector<std::string> deal_breakers;
  std::optional<std::string> education;
  std::optional<std::string> education_level;
  std::optional<std::string> education_status;
  std::optional<std::string> family;
  std::optional<std::string> relationship_history;
  std::optional<std::string> social_pattern;
  std::optional<std::string> future_plans;
  std::optional<std::string> finance_status;
  std::vector<std::string> kinks;
  std::optional<std::string> ideology;
  std::optional<std::string> mental_health;
  core::Timestamp updated_at;

  bool operator==(const HumanInsightsRow&) const = default;
};

std::expected<HumanInsightsRow, Error> from_row(const Row& row,
                                                std::type_identity<HumanInsightsRow> type);

// `load`.
boost::asio::awaitable<std::expected<std::optional<HumanInsightsRow>, Error>>
load(Pool pool, core::Uuid user_id);

} // namespace eros::store::repo::human_insight
