// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `HumanInsightRepo` (`human_insight.rs`): the conversation-derived user profile.

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/profile_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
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

// Accepted `education_level` and `education_status` codes; levels from lowest to highest.
inline constexpr auto EDUCATION_LEVELS = std::to_array<std::string_view>(
    {"secondary_or_below", "associate", "bachelor", "master", "doctorate"});
inline constexpr auto EDUCATION_STATUSES =
    std::to_array<std::string_view>({"enrolled", "graduated"});

// How many items of a list field a rebuild keeps.
inline constexpr std::size_t PROFILE_LIST_MAX_ITEMS = 12;

// `ProjectedColumns`: the profile columns a rebuild writes.
struct ProjectedColumns {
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

  // Whether no column carries a value.
  [[nodiscard]] bool is_empty() const;

  bool operator==(const ProjectedColumns&) const = default;
};

// `project_profile`: the columns of the rebuild's profile object. A scalar is kept when it is a
// string and no placeholder; a list keeps the first occurrence of each such item, at most
// `PROFILE_LIST_MAX_ITEMS`; `education_level` is an object of `level` and `status`, each kept when
// it is an accepted code.
ProjectedColumns project_profile(const core::Value& v);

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

// `replace_profile`: write the whole profile; a field without a value is cleared.
boost::asio::awaitable<std::expected<void, Error>> replace_profile(Pool pool, core::Uuid user_id,
                                                                   ProjectedColumns columns);

// `replace_profile_if_claimed`: `replace_profile`, only while `token` is the claim on the user's
// `human_profile_state` row, checked and written in one transaction holding that row. Whether the
// profile was written.
boost::asio::awaitable<std::expected<bool, Error>>
replace_profile_if_claimed(Pool pool, core::Uuid user_id, profile_state::ClaimToken token,
                           ProjectedColumns columns);

// `clear_profile_if_claimed`: under the same guard, empty the user's profile; a user without one
// gets none. Whether the claim held.
boost::asio::awaitable<std::expected<bool, Error>>
clear_profile_if_claimed(Pool pool, core::Uuid user_id, profile_state::ClaimToken token);

// `list_changes`: at most `limit` rows changed strictly after `(since, after_user)`, in
// `(updated_at, user_id)` order.
boost::asio::awaitable<std::expected<std::vector<HumanInsightsRow>, Error>>
list_changes(Pool pool, core::Timestamp since, core::Uuid after_user, std::int64_t limit);

// `snapshot_all_users`: append one `engine.human_insights_snapshot` row per profile, stamped
// `captured_at`; how many.
boost::asio::awaitable<std::expected<std::uint64_t, Error>>
snapshot_all_users(Pool pool, core::Timestamp captured_at);

// `load`.
boost::asio::awaitable<std::expected<std::optional<HumanInsightsRow>, Error>>
load(Pool pool, core::Uuid user_id);

} // namespace eros::store::repo::human_insight
