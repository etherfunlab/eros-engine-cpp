// SPDX-License-Identifier: MIT
#include "eros/store/repo/world.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::world {

namespace {

namespace asio = boost::asio;

// What a new worldview ends, by owner: the old era's fragments, its posts not yet published, and
// the story rows. Published posts and their comments stay as the feed's history.
constexpr auto RESET_PURGE = std::to_array<std::string_view>({
    "DELETE FROM engine.world_memories WHERE owner_uid = $1",
    "DELETE FROM engine.world_posts WHERE owner_uid = $1 AND published_at IS NULL",
    "DELETE FROM engine.persona_story_memories WHERE owner_uid = $1",
    "DELETE FROM engine.persona_story_events WHERE owner_uid = $1",
    "DELETE FROM engine.persona_story_insights WHERE owner_uid = $1",
});

} // namespace

std::expected<RosterEntry, Error> from_row(const Row& row,
                                           std::type_identity<RosterEntry> /*type*/) {
  RowReader r{row};
  return r.finish(RosterEntry{
      .instance_id = r.get<core::Uuid>("instance_id"),
      .name = r.get<std::string>("name"),
      .tip_personality = r.get<std::optional<std::string>>("tip_personality"),
      .art_metadata = r.get<core::Value>("art_metadata"),
  });
}

asio::awaitable<std::expected<std::uint64_t, Error>> ensure_states_for_enrollments(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query(
      "INSERT INTO engine.world_states (owner_uid, seed, digests) SELECT owner_uid, '{}'::jsonb, "
      "'{}'::jsonb FROM engine.world_enrollments ON CONFLICT (owner_uid) DO NOTHING")
      .execute(**connection);
}

asio::awaitable<std::expected<std::vector<std::tuple<core::Uuid, core::Timestamp>>, Error>>
claim_due(Pool pool, std::chrono::seconds interval, std::chrono::seconds stale, std::int64_t batch,
          std::string no_worldview_hash) {
  const core::Timestamp now = core::utc_now();
  const core::Timestamp due_cutoff = now - core::Duration::seconds(interval.count());
  const core::Timestamp stale_cutoff = now - core::Duration::seconds(stale.count());
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<std::tuple<core::Uuid, core::Timestamp>>(
      "UPDATE engine.world_states SET claimed_at = now() WHERE owner_uid IN ( SELECT ws.owner_uid "
      "FROM engine.world_states ws JOIN engine.world_enrollments we USING (owner_uid) LEFT JOIN "
      "engine.world_worldviews ww USING (owner_uid) WHERE (ws.last_run_at IS NULL OR "
      "ws.last_run_at < $1 OR ww.updated_at > ws.last_run_at OR (ww.owner_uid IS NULL AND "
      "ws.worldview_hash IS DISTINCT FROM $4 AND EXISTS ( SELECT 1 FROM engine.persona_instances "
      "pi JOIN engine.persona_genomes pg ON pg.id = pi.genome_id WHERE pi.owner_uid = ws.owner_uid "
      "AND pi.status = 'active'))) AND (ws.claimed_at IS NULL OR ws.claimed_at < $2) ORDER BY "
      "ws.last_run_at ASC NULLS FIRST LIMIT $3 FOR UPDATE OF ws SKIP LOCKED ) RETURNING owner_uid, "
      "claimed_at")
      .bind(due_cutoff)
      .bind(stale_cutoff)
      .bind(batch)
      .bind(no_worldview_hash)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<void, Error>> release_claim(Pool pool, core::Uuid owner_uid,
                                                          core::Timestamp claimed_at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query("UPDATE engine.world_states SET claimed_at = NULL WHERE owner_uid = "
                             "$1 AND claimed_at = $2")
                  .bind(owner_uid)
                  .bind(claimed_at)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<void, Error>> mark_ran(Pool pool, core::Uuid owner_uid,
                                                     core::Timestamp claimed_at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto done = co_await query("UPDATE engine.world_states SET last_run_at = now(), claimed_at = "
                             "NULL, updated_at = now() WHERE owner_uid = $1 AND claimed_at = $2")
                  .bind(owner_uid)
                  .bind(claimed_at)
                  .execute(**connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return std::expected<void, Error>{};
}

asio::awaitable<std::expected<std::optional<core::Value>, Error>> load_seed(Pool pool,
                                                                            core::Uuid owner_uid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Value>(
      "SELECT seed FROM engine.world_states WHERE owner_uid = $1")
      .bind(owner_uid)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<bool, Error>> town_enabled(Pool pool, core::Uuid owner_uid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<bool>(
                   "SELECT town_enabled FROM engine.world_enrollments WHERE owner_uid = $1")
                   .bind(owner_uid)
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->value_or(false);
}

asio::awaitable<std::expected<bool, Error>> stories_enabled(Pool pool, core::Uuid owner_uid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto found = co_await query_scalar<bool>(
                   "SELECT stories_enabled FROM engine.world_enrollments WHERE owner_uid = $1")
                   .bind(owner_uid)
                   .fetch_optional(**connection);
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  co_return found->value_or(false);
}

asio::awaitable<std::expected<WorldviewState, Error>> worldview_state(Pool pool,
                                                                      core::Uuid owner_uid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  using Columns = std::tuple<std::optional<std::string>, std::optional<std::string>,
                             std::optional<core::Timestamp>>;
  auto row = co_await query_as<Columns>(
                 "SELECT ww.content, ws.worldview_hash, ww.updated_at FROM engine.world_states ws "
                 "LEFT JOIN engine.world_worldviews ww USING (owner_uid) WHERE ws.owner_uid = $1")
                 .bind(owner_uid)
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  auto [content, hash, updated_at] = std::move(*row).value_or(Columns{});
  std::optional<std::string> custom;
  if (content) {
    // `char::is_ascii_whitespace`, which leaves out the vertical tab.
    const std::string_view text = core::trim_matches(*content, [](char32_t c) {
      return c == U' ' || c == U'\t' || c == U'\n' || c == U'\f' || c == U'\r';
    });
    if (!text.empty()) {
      custom = std::string(text);
    }
  }
  co_return WorldviewState{
      .custom = std::move(custom),
      .hash = std::move(hash),
      .updated_at = updated_at,
  };
}

asio::awaitable<std::expected<std::vector<RosterEntry>, Error>>
list_active_roster(Pool pool, core::Uuid owner_uid, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<RosterEntry>(
      "SELECT pi.id AS instance_id, pg.name, pg.tip_personality, pg.art_metadata FROM "
      "engine.persona_instances pi JOIN engine.persona_genomes pg ON pg.id = pi.genome_id WHERE "
      "pi.owner_uid = $1 AND pi.status = 'active' ORDER BY pi.created_at ASC LIMIT $2")
      .bind(owner_uid)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<std::string>, Error>>
recent_extracted_memories(Pool pool, core::Uuid owner_uid, std::int64_t k) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::string>(
      "SELECT content FROM engine.companion_memories WHERE user_id = $1 AND instance_id IS NULL "
      "AND category IS NOT NULL ORDER BY created_at DESC LIMIT $2")
      .bind(owner_uid)
      .bind(k)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<void, Error>> persist_round(Pool pool, core::Uuid owner_uid,
                                                          WorldRound round) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction: the pool closes it and
  // the server rolls the transaction back.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  auto current =
      co_await query_scalar<core::Timestamp>(
          "SELECT updated_at FROM engine.world_worldviews WHERE owner_uid = $1 FOR SHARE")
          .bind(owner_uid)
          .fetch_optional(**connection);
  if (!current) {
    co_return std::unexpected(std::move(current.error()));
  }
  if (*current != round.worldview_updated_at) {
    // The worldview changed, vanished or was written since the caller read it: the round is stale.
    co_return std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  }
  if (round.reset) {
    // Deleting a story row a stories round holds is safe: that round's guarded update then matches
    // nothing, and it rolls itself back.
    for (const std::string_view sql : RESET_PURGE) {
      auto purged = co_await query(std::string(sql)).bind(owner_uid).execute(**connection);
      if (!purged) {
        co_return std::unexpected(std::move(purged.error()));
      }
    }
  }
  const auto retention_cutoff = round.script_date.checked_sub_days(round.retention_days);
  if (!retention_cutoff) {
    throw std::logic_error("`NaiveDate - Days` out of range");
  }
  auto pruned =
      co_await query("DELETE FROM engine.world_memories WHERE owner_uid = $1 AND script_date < $2")
          .bind(owner_uid)
          .bind(*retention_cutoff)
          .execute(**connection);
  if (!pruned) {
    co_return std::unexpected(std::move(pruned.error()));
  }
  for (const FragmentInsert& fragment : round.fragments) {
    auto inserted =
        co_await query("INSERT INTO engine.world_memories (owner_uid, instance_id, content, "
                       "embedding, script_date) VALUES ($1, $2, $3, $4::vector, $5)")
            .bind(owner_uid)
            .bind(fragment.instance_id)
            .bind(fragment.content)
            .bind(fragment.embedding)
            .bind(round.script_date)
            .execute(**connection);
    if (!inserted) {
      co_return std::unexpected(std::move(inserted.error()));
    }
  }
  for (const PostInsert& post : round.posts) {
    auto inserted = co_await query("INSERT INTO engine.world_posts (owner_uid, instance_id, "
                                   "content, scheduled_at) VALUES ($1, $2, $3, $4)")
                        .bind(owner_uid)
                        .bind(post.instance_id)
                        .bind(post.content)
                        .bind(post.scheduled_at)
                        .execute(**connection);
    if (!inserted) {
      co_return std::unexpected(std::move(inserted.error()));
    }
  }
  auto updated =
      co_await query("UPDATE engine.world_states SET seed = $2, digests = $3, seed_version = "
                     "seed_version + 1, last_run_at = now(), claimed_at = NULL, updated_at = "
                     "now(), worldview_hash = $5, worldview_set_at = CASE WHEN $6 THEN now() ELSE "
                     "worldview_set_at END WHERE owner_uid = $1 AND claimed_at = $4")
          .bind(owner_uid)
          .bind(round.seed)
          .bind(round.digests)
          .bind(round.claimed_at)
          .bind(round.worldview_hash)
          .bind(round.reset)
          .execute(**connection);
  if (!updated) {
    co_return std::unexpected(std::move(updated.error()));
  }
  if (*updated == 0) {
    // A newer sweeper has taken the owner over since the claim went stale.
    co_return std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
  }
  co_return co_await commit(**connection);
}

asio::awaitable<std::expected<std::optional<std::string>, Error>>
fetch_digest(Pool pool, core::Uuid owner_uid, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await query_scalar<std::optional<std::string>>(
                 "SELECT ws.digests ->> $2 FROM engine.world_states ws JOIN "
                 "engine.world_enrollments we USING (owner_uid) WHERE ws.owner_uid = $1")
                 .bind(owner_uid)
                 .bind(instance_id.to_string())
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  std::optional<std::string> digest = std::move(*row).value_or(std::nullopt);
  if (digest && core::trim(*digest).empty()) {
    digest.reset();
  }
  co_return digest;
}

asio::awaitable<std::expected<std::vector<std::string>, Error>>
search_fragments(Pool pool, core::Uuid owner_uid, core::Uuid instance_id,
                 std::vector<float> query_embedding, std::int32_t k) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::string>(
      "SELECT content FROM engine.world_memories WHERE owner_uid = $1 AND instance_id = $2 ORDER "
      "BY embedding <=> $3::vector LIMIT $4")
      .bind(owner_uid)
      .bind(instance_id)
      .bind(query_embedding)
      .bind(std::int64_t{k})
      .fetch_all(**connection);
}

} // namespace eros::store::repo::world
