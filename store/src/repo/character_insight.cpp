// SPDX-License-Identifier: MIT
#include "eros/store/repo/character_insight.hpp"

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
#include <utility>
#include <vector>

namespace eros::store::repo::character_insight {

namespace asio = boost::asio;

std::expected<CharacterInsightsRow, Error>
from_row(const Row& row, std::type_identity<CharacterInsightsRow> /*type*/) {
  RowReader r{row};
  return r.finish(CharacterInsightsRow{
      .instance_id = r.get<core::Uuid>("instance_id"),
      .location = r.get<std::optional<std::string>>("location"),
      .occupation = r.get<std::optional<std::string>>("occupation"),
      .current_situation = r.get<std::optional<std::string>>("current_situation"),
      .desires = r.get<std::optional<std::string>>("desires"),
      .vulnerabilities = r.get<std::optional<std::string>>("vulnerabilities"),
      .habits = r.get<std::optional<std::string>>("habits"),
      .personal_values = r.get<std::optional<std::string>>("personal_values"),
      .likes = r.get<std::vector<std::string>>("likes"),
      .dislikes = r.get<std::vector<std::string>>("dislikes"),
      .relationships = r.get<std::vector<std::string>>("relationships"),
      .updated_at = r.get<core::Timestamp>("updated_at"),
  });
}

asio::awaitable<std::expected<std::optional<CharacterInsightsRow>, Error>>
load(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<CharacterInsightsRow>(
      "SELECT * FROM engine.character_insights WHERE instance_id = $1")
      .bind(instance_id)
      .fetch_optional(**connection);
}

} // namespace eros::store::repo::character_insight
