// SPDX-License-Identifier: MIT
#include "eros/store/repo/character_insight.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::character_insight {

namespace {

namespace asio = boost::asio;

std::optional<std::string> str_field(const core::Value& v, std::string_view key) {
  const core::Value* field = core::detail::find_field(v, key);
  if (field == nullptr || !field->is_string()) {
    return std::nullopt;
  }
  return field->get_ref<const std::string&>();
}

std::vector<std::string> str_array(const core::Value& v, std::string_view key) {
  std::vector<std::string> items;
  const core::Value* field = core::detail::find_field(v, key);
  if (field == nullptr || !field->is_array()) {
    return items;
  }
  for (const core::Value& item : *field) {
    if (item.is_string()) {
      items.push_back(item.get_ref<const std::string&>());
    }
  }
  return items;
}

// The one statement behind `apply_extraction` and `apply_extraction_if_live`.
asio::awaitable<std::expected<void, Error>> write(Connection* connection, core::Uuid instance_id,
                                                  CharacterColumns columns) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto written =
      co_await query(
          "WITH upserted AS ( INSERT INTO engine.character_insights (instance_id, location, "
          "occupation, current_situation, desires, vulnerabilities, habits, personal_values, "
          "likes, dislikes, relationships) VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11) "
          "ON CONFLICT (instance_id) DO UPDATE SET location = COALESCE(EXCLUDED.location, "
          "character_insights.location), occupation = COALESCE(EXCLUDED.occupation, "
          "character_insights.occupation), current_situation = "
          "COALESCE(EXCLUDED.current_situation, character_insights.current_situation), desires = "
          "COALESCE(EXCLUDED.desires, character_insights.desires), vulnerabilities = "
          "COALESCE(EXCLUDED.vulnerabilities, character_insights.vulnerabilities), habits = "
          "COALESCE(EXCLUDED.habits, character_insights.habits), personal_values = "
          "COALESCE(EXCLUDED.personal_values, character_insights.personal_values), likes = CASE "
          "WHEN EXCLUDED.likes = '{}' THEN character_insights.likes ELSE EXCLUDED.likes END, "
          "dislikes = CASE WHEN EXCLUDED.dislikes = '{}' THEN character_insights.dislikes ELSE "
          "EXCLUDED.dislikes END, relationships = CASE WHEN EXCLUDED.relationships = '{}' THEN "
          "character_insights.relationships ELSE EXCLUDED.relationships END, updated_at = now() "
          "RETURNING * ) INSERT INTO engine.character_insights_snapshot (instance_id, snapshot, "
          "captured_at) SELECT instance_id, to_jsonb(upserted), now() FROM upserted")
          .bind(instance_id)
          .bind(columns.location)
          .bind(columns.occupation)
          .bind(columns.current_situation)
          .bind(columns.desires)
          .bind(columns.vulnerabilities)
          .bind(columns.habits)
          .bind(columns.personal_values)
          .bind(columns.likes)
          .bind(columns.dislikes)
          .bind(columns.relationships)
          .execute(*connection);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace

CharacterColumns project_columns(const core::Value& insights) {
  return CharacterColumns{
      .location = str_field(insights, "location"),
      .occupation = str_field(insights, "occupation"),
      .current_situation = str_field(insights, "current_situation"),
      .desires = str_field(insights, "desires"),
      .vulnerabilities = str_field(insights, "vulnerabilities"),
      .habits = str_field(insights, "habits"),
      .personal_values = str_field(insights, "personal_values"),
      .likes = str_array(insights, "likes"),
      .dislikes = str_array(insights, "dislikes"),
      .relationships = str_array(insights, "relationships"),
  };
}

core::Value existing_as_extraction_json(const CharacterInsightsRow& row) {
  core::Value object = core::Value::object();
  const auto put_str = [&object](const char* key, const std::optional<std::string>& v) {
    if (v) {
      object[key] = *v;
    }
  };
  const auto put_arr = [&object](const char* key, const std::vector<std::string>& v) {
    if (!v.empty()) {
      object[key] = v;
    }
  };
  put_str("location", row.location);
  put_str("occupation", row.occupation);
  put_str("current_situation", row.current_situation);
  put_str("desires", row.desires);
  put_str("vulnerabilities", row.vulnerabilities);
  put_str("habits", row.habits);
  put_str("personal_values", row.personal_values);
  put_arr("likes", row.likes);
  put_arr("dislikes", row.dislikes);
  put_arr("relationships", row.relationships);
  return object;
}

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

asio::awaitable<std::expected<void, Error>> apply_extraction(Pool pool, core::Uuid instance_id,
                                                             core::Value insights) {
  CharacterColumns columns = project_columns(insights);
  if (columns == CharacterColumns{}) {
    co_return std::expected<void, Error>{};
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await write(&**connection, instance_id, std::move(columns));
}

asio::awaitable<std::expected<bool, Error>> apply_extraction_if_live(Pool pool,
                                                                     core::Uuid live_session_id,
                                                                     core::Uuid instance_id,
                                                                     core::Value insights) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An early return past `begin` returns the connection inside the transaction: the pool closes
  // it and the server rolls the transaction back, as dropping sqlx's `Transaction` does.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto live = co_await session_archive::lock_live_session(**connection, live_session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    co_return false;
  }
  CharacterColumns columns = project_columns(insights);
  if (columns != CharacterColumns{}) {
    auto written = co_await write(&**connection, instance_id, std::move(columns));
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

asio::awaitable<std::expected<void, Error>> record(Pool pool, CharacterInsightEventInsert ev) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto inserted =
      co_await query(
          "INSERT INTO engine.character_insights_events (run_id, instance_id, session_id, "
          "message_id, stage, status, payload, generation_id) VALUES ($1,$2,$3,$4,$5,$6,$7,$8)")
          .bind(ev.run_id)
          .bind(ev.instance_id)
          .bind(ev.session_id)
          .bind(ev.message_id)
          .bind(ev.stage)
          .bind(ev.status)
          .bind(ev.payload)
          .bind(ev.generation_id)
          .execute(**connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  co_return std::expected<void, Error>{};
}

} // namespace eros::store::repo::character_insight
