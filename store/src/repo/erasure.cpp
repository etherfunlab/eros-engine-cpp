// SPDX-License-Identifier: MIT
#include "eros/store/repo/erasure.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::erasure {

namespace {

namespace asio = boost::asio;

constexpr std::string_view BY_USER = "user_id = $1";
constexpr std::string_view BY_OWNER = "owner_uid = $1";
constexpr std::string_view BY_INSTANCE =
    "instance_id IN (SELECT id FROM engine.persona_instances WHERE owner_uid = $1)";
// A video-prompt job hangs off the picture's message and has no id of its own that leads to the
// user.
constexpr std::string_view BY_MESSAGE =
    "message_id IN (SELECT m.id FROM engine.chat_messages m JOIN engine.chat_sessions s ON s.id = "
    "m.session_id WHERE s.user_id = $1)";

// A table whose rows in `scope` are deleted.
struct Derived {
  std::string_view table;
  std::string_view scope;
};

// In lock order. Children precede their parents, so that a cascade never removes a row the report
// should have counted.
constexpr auto DERIVED = std::to_array<Derived>({
    // First: this delete waits for a profile write that holds the row
    // (`human_insight::replace_profile_if_claimed`), and the `human_insights` delete then removes
    // what it wrote.
    Derived{.table = "human_profile_state", .scope = BY_USER},
    Derived{.table = "human_facts", .scope = BY_USER},
    Derived{.table = "human_insights", .scope = BY_USER},
    Derived{.table = "human_insights_snapshot", .scope = BY_USER},
    Derived{.table = "companion_insights_snapshot", .scope = BY_USER},
    Derived{.table = "companion_memories", .scope = BY_USER},
    Derived{.table = "world_memories", .scope = BY_OWNER},
    Derived{.table = "world_states", .scope = BY_OWNER},
    Derived{.table = "world_enrollments", .scope = BY_OWNER},
    Derived{.table = "world_posts", .scope = BY_OWNER},
    Derived{.table = "persona_story_insights", .scope = BY_OWNER},
    Derived{.table = "persona_story_memories", .scope = BY_OWNER},
    Derived{.table = "persona_story_events", .scope = BY_OWNER},
    Derived{.table = "user_insights", .scope = BY_INSTANCE},
    Derived{.table = "user_insights_snapshot", .scope = BY_INSTANCE},
    Derived{.table = "character_insights", .scope = BY_INSTANCE},
    Derived{.table = "character_insights_snapshot", .scope = BY_INSTANCE},
    Derived{.table = "chat_scene_state", .scope = BY_INSTANCE},
    // Before the scanner's other tables, for the same reason: every claim-guarded scanner write
    // reads this row `FOR KEY SHARE`.
    Derived{.table = "relationship_scan_state", .scope = BY_INSTANCE},
    Derived{.table = "relationship_episodes", .scope = BY_INSTANCE},
    Derived{.table = "relationship_arcs", .scope = BY_INSTANCE},
    Derived{.table = "relationship_journal", .scope = BY_INSTANCE},
});

// A table whose rows survive with their content cleared.
struct Blank {
  std::string_view table;
  // The `SET` list that clears the content columns.
  std::string_view clear;
  std::string_view scope;
  // True while a row still carries content, so that a repeat call reports 0.
  std::string_view carries_content;
};

constexpr auto BLANKS = std::to_array<Blank>({
    Blank{
        .table = "human_insights_events",
        .clear = "payload = NULL",
        .scope = BY_USER,
        .carries_content = "payload IS NOT NULL",
    },
    Blank{
        .table = "companion_decision_events",
        .clear = "payload = NULL",
        .scope = BY_USER,
        .carries_content = "payload IS NOT NULL",
    },
    Blank{
        .table = "chat_images_events",
        .clear = "inputs = '{}'::jsonb, subject = NULL, caption = NULL, composed_prompt = NULL, "
                 "last_failure = NULL",
        .scope = BY_USER,
        .carries_content = "inputs <> '{}'::jsonb OR subject IS NOT NULL OR caption IS NOT NULL "
                           "OR composed_prompt IS NOT NULL OR last_failure IS NOT NULL",
    },
    Blank{
        .table = "chat_video_events",
        .clear = "inputs = '{}'::jsonb, prompt = NULL, last_failure = NULL",
        .scope = BY_MESSAGE,
        .carries_content =
            "inputs <> '{}'::jsonb OR prompt IS NOT NULL OR last_failure IS NOT NULL",
    },
    Blank{
        .table = "chat_vision_events",
        .clear = "vision = NULL, image_url = '', last_failure = NULL",
        .scope = BY_USER,
        .carries_content = "vision IS NOT NULL OR image_url <> '' OR last_failure IS NOT NULL",
    },
    Blank{
        .table = "user_insights_events",
        .clear = "payload = NULL",
        .scope = BY_INSTANCE,
        .carries_content = "payload IS NOT NULL",
    },
    Blank{
        .table = "character_insights_events",
        .clear = "payload = NULL",
        .scope = BY_INSTANCE,
        .carries_content = "payload IS NOT NULL",
    },
    Blank{
        .table = "chat_scene_events",
        .clear = "scene = NULL, payload = NULL",
        .scope = BY_INSTANCE,
        .carries_content = "scene IS NOT NULL OR payload IS NOT NULL",
    },
    Blank{
        .table = "companion_affinity",
        .clear = "feeling_clause = NULL, feeling_clause_at = NULL",
        .scope = BY_USER,
        .carries_content = "feeling_clause IS NOT NULL OR feeling_clause_at IS NOT NULL",
    },
    Blank{
        .table = "companion_affinity_events",
        .clear = "context = '{}'::jsonb",
        .scope = "affinity_id IN (SELECT id FROM engine.companion_affinity WHERE user_id = $1)",
        .carries_content = "context <> '{}'::jsonb",
    },
});

} // namespace

std::expected<ErasureRow, Error> from_row(const Row& row, std::type_identity<ErasureRow> /*type*/) {
  RowReader r{row};
  return r.finish(ErasureRow{
      .user_id = r.get<core::Uuid>("user_id"),
      .erased_at = r.get<core::Timestamp>("erased_at"),
  });
}

asio::awaitable<std::expected<EraseReport, Error>> erase_user(Pool pool, core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // Committed alone, so that every deriving write that starts from here on sees it.
  auto marked = co_await query("INSERT INTO engine.user_erasures (user_id, erased_at) VALUES ($1, "
                               "now()) ON CONFLICT (user_id) DO NOTHING")
                    .bind(user_id)
                    .execute(**connection);
  if (!marked) {
    co_return std::unexpected(std::move(marked.error()));
  }

  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto locked =
      co_await query("SELECT 1 FROM engine.chat_sessions WHERE user_id = $1 FOR NO KEY UPDATE")
          .bind(user_id)
          .execute(**connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }

  EraseReport report;
  for (const Derived& d : DERIVED) {
    auto deleted = co_await query(std::format("DELETE FROM engine.{} WHERE {}", d.table, d.scope))
                       .bind(user_id)
                       .execute(**connection);
    if (!deleted) {
      co_return std::unexpected(std::move(deleted.error()));
    }
    report.deleted.emplace(d.table, static_cast<std::int64_t>(*deleted));
  }
  for (const Blank& b : BLANKS) {
    auto blanked = co_await query(std::format("UPDATE engine.{} SET {} WHERE ({}) AND ({})",
                                              b.table, b.clear, b.scope, b.carries_content))
                       .bind(user_id)
                       .execute(**connection);
    if (!blanked) {
      co_return std::unexpected(std::move(blanked.error()));
    }
    report.blanked.emplace(b.table, static_cast<std::int64_t>(*blanked));
  }

  auto erased_at =
      co_await query_scalar<core::Timestamp>(
          "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES ($1, now()) ON CONFLICT "
          "(user_id) DO UPDATE SET erased_at = EXCLUDED.erased_at RETURNING erased_at")
          .bind(user_id)
          .fetch_one(**connection);
  if (!erased_at) {
    co_return std::unexpected(std::move(erased_at.error()));
  }
  report.erased_at = *erased_at;
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return report;
}

asio::awaitable<std::expected<std::vector<ErasureRow>, Error>>
list_changes(Pool pool, core::Timestamp since, core::Uuid after_user, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ErasureRow>(
      "SELECT user_id, erased_at FROM engine.user_erasures WHERE (erased_at, user_id) > ($1, $2) "
      "ORDER BY erased_at, user_id LIMIT $3")
      .bind(since)
      .bind(after_user)
      .bind(limit)
      .fetch_all(**connection);
}

} // namespace eros::store::repo::erasure
