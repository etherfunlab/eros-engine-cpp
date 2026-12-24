// SPDX-License-Identifier: MIT
#include "eros/store/repo/human_insight.hpp"

#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::human_insight {

namespace {

namespace asio = boost::asio;

// The profile row's columns, in the order every read selects them.
constexpr std::string_view ROW_COLUMNS =
    "user_id, occupation, mbti_guess, love_values, emotional_needs, life_rhythm, interests, "
    "personality_traits, deal_breakers, education, education_level, education_status, family, "
    "relationship_history, social_pattern, future_plans, finance_status, kinks, ideology, "
    "mental_health, updated_at";

// `str::eq_ignore_ascii_case`.
bool eq_ignore_ascii_case(std::string_view a, std::string_view b) {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::ranges::equal(a, b, {}, lower, lower);
}

} // namespace

bool is_placeholder(std::string_view s) {
  constexpr auto TOKENS = std::to_array<std::string_view>({"string", "null", "unknown", "n/a"});
  const std::string_view t = core::trim(s);
  return t.empty() ||
         std::ranges::any_of(TOKENS, [t](auto p) { return eq_ignore_ascii_case(t, p); }) ||
         t == "未知" || t == "无" || (t.starts_with('<') && t.ends_with('>')) ||
         (t.starts_with("「<") && t.ends_with(">」"));
}

std::expected<HumanInsightsRow, Error> from_row(const Row& row,
                                                std::type_identity<HumanInsightsRow> /*type*/) {
  RowReader r{row};
  return r.finish(HumanInsightsRow{
      .user_id = r.get<core::Uuid>("user_id"),
      .occupation = r.get<std::optional<std::string>>("occupation"),
      .mbti_guess = r.get<std::optional<std::string>>("mbti_guess"),
      .love_values = r.get<std::optional<std::string>>("love_values"),
      .emotional_needs = r.get<std::optional<std::string>>("emotional_needs"),
      .life_rhythm = r.get<std::optional<std::string>>("life_rhythm"),
      .interests = r.get<std::vector<std::string>>("interests"),
      .personality_traits = r.get<std::vector<std::string>>("personality_traits"),
      .deal_breakers = r.get<std::vector<std::string>>("deal_breakers"),
      .education = r.get<std::optional<std::string>>("education"),
      .education_level = r.get<std::optional<std::string>>("education_level"),
      .education_status = r.get<std::optional<std::string>>("education_status"),
      .family = r.get<std::optional<std::string>>("family"),
      .relationship_history = r.get<std::optional<std::string>>("relationship_history"),
      .social_pattern = r.get<std::optional<std::string>>("social_pattern"),
      .future_plans = r.get<std::optional<std::string>>("future_plans"),
      .finance_status = r.get<std::optional<std::string>>("finance_status"),
      .kinks = r.get<std::vector<std::string>>("kinks"),
      .ideology = r.get<std::optional<std::string>>("ideology"),
      .mental_health = r.get<std::optional<std::string>>("mental_health"),
      .updated_at = r.get<core::Timestamp>("updated_at"),
  });
}

asio::awaitable<std::expected<std::optional<HumanInsightsRow>, Error>> load(Pool pool,
                                                                            core::Uuid user_id) {
  std::string sql =
      std::format("SELECT {} FROM engine.human_insights WHERE user_id = $1", ROW_COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<HumanInsightsRow>(std::move(sql))
      .bind(user_id)
      .fetch_optional(**connection);
}

} // namespace eros::store::repo::human_insight
