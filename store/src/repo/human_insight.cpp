// SPDX-License-Identifier: MIT
#include "eros/store/repo/human_insight.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/profile_state.hpp"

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

// `v.get(key).and_then(|x| x.as_str())`, `v` being none or no object included.
const std::string* string_field(const core::Value& v, std::string_view key) {
  const core::Value* field = core::detail::find_field(v, key);
  return field == nullptr ? nullptr : field->get_ptr<const std::string*>();
}

std::optional<std::string> scalar(const core::Value& v, std::string_view key) {
  const std::string* text = string_field(v, key);
  if (text == nullptr || is_placeholder(*text)) {
    return std::nullopt;
  }
  return *text;
}

std::vector<std::string> list(const core::Value& v, std::string_view key) {
  std::vector<std::string> items;
  const core::Value* field = core::detail::find_field(v, key);
  if (field == nullptr || !field->is_array()) {
    return items;
  }
  for (const core::Value& item : *field) {
    if (items.size() == PROFILE_LIST_MAX_ITEMS) {
      break;
    }
    const auto* text = item.get_ptr<const std::string*>();
    if (text != nullptr && !is_placeholder(*text) && !std::ranges::contains(items, *text)) {
      items.push_back(*text);
    }
  }
  return items;
}

std::optional<std::string> education_code(const core::Value& v, std::string_view key,
                                          std::span<const std::string_view> accepted) {
  const core::Value* field = core::detail::find_field(v, "education_level");
  const std::string* code = field == nullptr ? nullptr : string_field(*field, key);
  if (code == nullptr || !std::ranges::contains(accepted, std::string_view(*code))) {
    return std::nullopt;
  }
  return *code;
}

// The profile upsert every writer shares.
asio::awaitable<std::expected<void, Error>>
write_profile(Connection* connection, core::Uuid user_id, ProjectedColumns columns) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto written =
      co_await query(
          "INSERT INTO engine.human_insights (user_id, occupation, mbti_guess, love_values, "
          "emotional_needs, life_rhythm, interests, personality_traits, deal_breakers, education, "
          "education_level, education_status, family, relationship_history, social_pattern, "
          "future_plans, finance_status, kinks, ideology, mental_health) VALUES ($1, $2, $3, $4, "
          "$5, $6, $7, $8, $9, $10, $11, $12, $13, $14, $15, $16, $17, $18, $19, $20) ON CONFLICT "
          "(user_id) DO UPDATE SET occupation = EXCLUDED.occupation, mbti_guess = "
          "EXCLUDED.mbti_guess, love_values = EXCLUDED.love_values, emotional_needs = "
          "EXCLUDED.emotional_needs, life_rhythm = EXCLUDED.life_rhythm, interests = "
          "EXCLUDED.interests, personality_traits = EXCLUDED.personality_traits, deal_breakers = "
          "EXCLUDED.deal_breakers, education = EXCLUDED.education, education_level = "
          "EXCLUDED.education_level, education_status = EXCLUDED.education_status, family = "
          "EXCLUDED.family, relationship_history = EXCLUDED.relationship_history, social_pattern = "
          "EXCLUDED.social_pattern, future_plans = EXCLUDED.future_plans, finance_status = "
          "EXCLUDED.finance_status, kinks = EXCLUDED.kinks, ideology = EXCLUDED.ideology, "
          "mental_health = EXCLUDED.mental_health, updated_at = now()")
          .bind(user_id)
          .bind(columns.occupation)
          .bind(columns.mbti_guess)
          .bind(columns.love_values)
          .bind(columns.emotional_needs)
          .bind(columns.life_rhythm)
          .bind(columns.interests)
          .bind(columns.personality_traits)
          .bind(columns.deal_breakers)
          .bind(columns.education)
          .bind(columns.education_level)
          .bind(columns.education_status)
          .bind(columns.family)
          .bind(columns.relationship_history)
          .bind(columns.social_pattern)
          .bind(columns.future_plans)
          .bind(columns.finance_status)
          .bind(columns.kinks)
          .bind(columns.ideology)
          .bind(columns.mental_health)
          .execute(*connection);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  co_return std::expected<void, Error>{};
}

// Whether `token` is the claim on the user's state row, locking that row when it is.
asio::awaitable<std::expected<bool, Error>> lock_claim(Connection* connection, core::Uuid user_id,
                                                       profile_state::ClaimToken token) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto claimed =
      co_await query_scalar<core::Uuid>("SELECT user_id FROM engine.human_profile_state WHERE "
                                        "user_id = $1 AND claimed_at = $2 FOR UPDATE")
          .bind(user_id)
          .bind(token)
          .fetch_optional(*connection);
  if (!claimed) {
    co_return std::unexpected(std::move(claimed.error()));
  }
  co_return claimed->has_value();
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

bool ProjectedColumns::is_empty() const { return *this == ProjectedColumns{}; }

ProjectedColumns project_profile(const core::Value& v) {
  return ProjectedColumns{
      .occupation = scalar(v, "occupation"),
      .mbti_guess = scalar(v, "mbti_guess"),
      .love_values = scalar(v, "love_values"),
      .emotional_needs = scalar(v, "emotional_needs"),
      .life_rhythm = scalar(v, "life_rhythm"),
      .interests = list(v, "interests"),
      .personality_traits = list(v, "personality_traits"),
      .deal_breakers = list(v, "deal_breakers"),
      .education = scalar(v, "education"),
      .education_level = education_code(v, "level", EDUCATION_LEVELS),
      .education_status = education_code(v, "status", EDUCATION_STATUSES),
      .family = scalar(v, "family"),
      .relationship_history = scalar(v, "relationship_history"),
      .social_pattern = scalar(v, "social_pattern"),
      .future_plans = scalar(v, "future_plans"),
      .finance_status = scalar(v, "finance_status"),
      .kinks = list(v, "kinks"),
      .ideology = scalar(v, "ideology"),
      .mental_health = scalar(v, "mental_health"),
  };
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

asio::awaitable<std::expected<void, Error>> replace_profile(Pool pool, core::Uuid user_id,
                                                            ProjectedColumns columns) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await write_profile(&**connection, user_id, std::move(columns));
}

asio::awaitable<std::expected<bool, Error>>
replace_profile_if_claimed(Pool pool, core::Uuid user_id, profile_state::ClaimToken token,
                           ProjectedColumns columns) {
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
  auto claimed = co_await lock_claim(&**connection, user_id, token);
  if (!claimed) {
    co_return std::unexpected(std::move(claimed.error()));
  }
  if (!*claimed) {
    auto rolled_back = co_await rollback(**connection);
    if (!rolled_back) {
      co_return std::unexpected(std::move(rolled_back.error()));
    }
    co_return false;
  }
  auto written = co_await write_profile(&**connection, user_id, std::move(columns));
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return true;
}

asio::awaitable<std::expected<bool, Error>>
clear_profile_if_claimed(Pool pool, core::Uuid user_id, profile_state::ClaimToken token) {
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
  auto claimed = co_await lock_claim(&**connection, user_id, token);
  if (!claimed) {
    co_return std::unexpected(std::move(claimed.error()));
  }
  if (!*claimed) {
    auto rolled_back = co_await rollback(**connection);
    if (!rolled_back) {
      co_return std::unexpected(std::move(rolled_back.error()));
    }
    co_return false;
  }
  auto exists = co_await query_scalar<core::Uuid>(
                    "SELECT user_id FROM engine.human_insights WHERE user_id = $1 FOR UPDATE")
                    .bind(user_id)
                    .fetch_optional(**connection);
  if (!exists) {
    co_return std::unexpected(std::move(exists.error()));
  }
  if (*exists) {
    auto written = co_await write_profile(&**connection, user_id, ProjectedColumns{});
    if (!written) {
      co_return std::unexpected(std::move(written.error()));
    }
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return true;
}

asio::awaitable<std::expected<std::vector<HumanInsightsRow>, Error>>
list_changes(Pool pool, core::Timestamp since, core::Uuid after_user, std::int64_t limit) {
  std::string sql = std::format("SELECT {} FROM engine.human_insights WHERE (updated_at, user_id) "
                                "> ($1, $2) ORDER BY updated_at, user_id LIMIT $3",
                                ROW_COLUMNS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<HumanInsightsRow>(std::move(sql))
      .bind(since)
      .bind(after_user)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::uint64_t, Error>>
snapshot_all_users(Pool pool, core::Timestamp captured_at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query(
      "INSERT INTO engine.human_insights_snapshot (user_id, snapshot, captured_at)\n             "
      "SELECT hi.user_id, to_jsonb(hi), $1 FROM engine.human_insights hi")
      .bind(captured_at)
      .execute(**connection);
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
