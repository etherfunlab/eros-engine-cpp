// SPDX-License-Identifier: MIT
#include "eros/store/repo/world_town.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::world_town {

namespace asio = boost::asio;

std::expected<FeedPost, Error> from_row(const Row& row, std::type_identity<FeedPost> /*type*/) {
  RowReader r{row};
  return r.finish(FeedPost{
      .post_id = r.get<core::Uuid>("post_id"),
      .instance_id = r.get<core::Uuid>("instance_id"),
      .author_name = r.get<std::string>("author_name"),
      .content = r.get<std::string>("content"),
      .published_at = r.get<core::Timestamp>("published_at"),
  });
}

std::expected<FeedComment, Error> from_row(const Row& row,
                                           std::type_identity<FeedComment> /*type*/) {
  RowReader r{row};
  return r.finish(FeedComment{
      .comment_id = r.get<core::Uuid>("comment_id"),
      .post_id = r.get<core::Uuid>("post_id"),
      .author_instance_id = r.get<std::optional<core::Uuid>>("author_instance_id"),
      .author_name = r.get<std::optional<std::string>>("author_name"),
      .content = r.get<std::string>("content"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

std::expected<ReplyCandidate, Error> from_row(const Row& row,
                                              std::type_identity<ReplyCandidate> /*type*/) {
  RowReader r{row};
  return r.finish(ReplyCandidate{
      .post_id = r.get<core::Uuid>("post_id"),
      .owner_uid = r.get<core::Uuid>("owner_uid"),
      .author_instance_id = r.get<core::Uuid>("author_instance_id"),
  });
}

asio::awaitable<std::expected<std::uint64_t, Error>> publish_due(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query("UPDATE engine.world_posts p SET published_at = now() FROM "
                           "engine.world_enrollments we WHERE we.owner_uid = p.owner_uid AND "
                           "we.town_enabled AND p.published_at IS NULL AND p.scheduled_at <= now()")
      .execute(**connection);
}

asio::awaitable<std::expected<std::vector<FeedPost>, Error>>
feed_page(Pool pool, core::Uuid owner_uid, std::int64_t limit,
          std::optional<std::pair<core::Timestamp, core::Uuid>> cursor) {
  std::optional<core::Timestamp> before_time;
  std::optional<core::Uuid> before_id;
  if (cursor) {
    before_time = cursor->first;
    before_id = cursor->second;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<FeedPost>(
      "SELECT p.id AS post_id, p.instance_id, pg.name AS author_name, p.content, p.published_at "
      "FROM engine.world_posts p JOIN engine.world_enrollments we ON we.owner_uid = p.owner_uid "
      "AND we.town_enabled JOIN engine.persona_instances pi ON pi.id = p.instance_id JOIN "
      "engine.persona_genomes pg ON pg.id = pi.genome_id WHERE p.owner_uid = $1 AND p.published_at "
      "IS NOT NULL AND ($2::timestamptz IS NULL OR (p.published_at, p.id) < ($2, $3)) ORDER BY "
      "p.published_at DESC, p.id DESC LIMIT $4")
      .bind(owner_uid)
      .bind(before_time)
      .bind(before_id)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<FeedPost>, Error>>
round_posts(Pool pool, core::Uuid owner_uid, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<FeedPost>(
      "SELECT p.id AS post_id, p.instance_id, pg.name AS author_name, p.content, p.published_at "
      "FROM engine.world_posts p JOIN engine.world_enrollments we ON we.owner_uid = p.owner_uid "
      "AND we.town_enabled JOIN engine.world_states ws ON ws.owner_uid = p.owner_uid JOIN "
      "engine.persona_instances pi ON pi.id = p.instance_id JOIN engine.persona_genomes pg ON "
      "pg.id = pi.genome_id WHERE p.owner_uid = $1 AND p.published_at IS NOT NULL AND "
      "ws.worldview_set_at IS NOT NULL AND p.published_at >= ws.worldview_set_at ORDER BY "
      "p.published_at DESC, p.id DESC LIMIT $2")
      .bind(owner_uid)
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<FeedComment>, Error>>
list_comments_for_posts(Pool pool, std::vector<core::Uuid> post_ids) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<FeedComment>(
      "SELECT c.id AS comment_id, c.post_id, c.author_instance_id, pg.name AS author_name, "
      "c.content, c.created_at FROM engine.world_post_comments c LEFT JOIN "
      "engine.persona_instances pi ON pi.id = c.author_instance_id LEFT JOIN "
      "engine.persona_genomes pg ON pg.id = pi.genome_id WHERE c.post_id = ANY($1) ORDER BY "
      "c.post_id, c.created_at")
      .bind(post_ids)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::optional<FeedComment>, Error>>
insert_user_comment(Pool pool, core::Uuid owner_uid, core::Uuid post_id, std::string content) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<FeedComment>(
      "WITH ins AS ( INSERT INTO engine.world_post_comments (post_id, author_instance_id, source, "
      "content) SELECT p.id, NULL, NULL, $3 FROM engine.world_posts p JOIN "
      "engine.world_enrollments we ON we.owner_uid = p.owner_uid AND we.town_enabled WHERE p.id = "
      "$1 AND p.owner_uid = $2 AND p.published_at IS NOT NULL RETURNING id, post_id, "
      "author_instance_id, content, created_at ), upd AS ( UPDATE engine.world_posts SET "
      "last_user_comment_at = GREATEST(last_user_comment_at, now()) WHERE id = (SELECT post_id "
      "FROM ins) ) SELECT id AS comment_id, post_id, author_instance_id, NULL::text AS "
      "author_name, content, created_at FROM ins")
      .bind(post_id)
      .bind(owner_uid)
      .bind(content)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::vector<core::Uuid>, Error>>
list_round_candidates(Pool pool, std::chrono::duration<double> round) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Uuid>(
      "SELECT ws.owner_uid FROM engine.world_states ws JOIN engine.world_enrollments we USING "
      "(owner_uid) WHERE we.town_enabled AND (ws.last_comment_round_at IS NULL OR "
      "ws.last_comment_round_at < now() - make_interval(secs => $1))")
      .bind(round.count())
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::optional<std::optional<core::Timestamp>>, Error>>
claim_comment_round(Pool pool, core::Uuid owner_uid, std::chrono::duration<double> round) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::optional<core::Timestamp>>(
      "UPDATE engine.world_states ws SET last_comment_round_at = now() FROM (SELECT owner_uid, "
      "last_comment_round_at AS prev FROM engine.world_states WHERE owner_uid = $1 FOR UPDATE) old "
      "WHERE ws.owner_uid = old.owner_uid AND (old.prev IS NULL OR old.prev < now() - "
      "make_interval(secs => $2)) RETURNING old.prev")
      .bind(owner_uid)
      .bind(round.count())
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<bool, Error>>
has_town_activity_since(Pool pool, core::Uuid owner_uid, std::optional<core::Timestamp> since) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<bool>(
      "SELECT EXISTS( SELECT 1 FROM engine.world_posts WHERE owner_uid = $1 AND published_at IS "
      "NOT NULL AND ($2::timestamptz IS NULL OR published_at > $2)) OR EXISTS( SELECT 1 FROM "
      "engine.world_post_comments c JOIN engine.world_posts p ON p.id = c.post_id WHERE "
      "p.owner_uid = $1 AND c.author_instance_id IS NULL AND ($2::timestamptz IS NULL OR "
      "c.created_at > $2))")
      .bind(owner_uid)
      .bind(since)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<bool, Error>> insert_round_comment(Pool pool, core::Uuid owner_uid,
                                                                 core::Uuid post_id,
                                                                 core::Uuid author_instance_id,
                                                                 std::string content) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto affected =
      co_await query(
          "INSERT INTO engine.world_post_comments (post_id, author_instance_id, source, content) "
          "SELECT p.id, pi.id, 'round', $4 FROM engine.world_posts p JOIN engine.persona_instances "
          "pi ON pi.id = $3 AND pi.owner_uid = p.owner_uid AND pi.status = 'active' JOIN "
          "engine.world_states ws ON ws.owner_uid = p.owner_uid WHERE p.id = $1 AND p.owner_uid = "
          "$2 AND p.published_at IS NOT NULL AND p.instance_id <> $3 AND ws.worldview_set_at IS "
          "NOT NULL AND p.published_at >= ws.worldview_set_at")
          .bind(post_id)
          .bind(owner_uid)
          .bind(author_instance_id)
          .bind(content)
          .execute(**connection);
  if (!affected) {
    co_return std::unexpected(std::move(affected.error()));
  }
  co_return *affected > 0;
}

asio::awaitable<std::expected<std::vector<ReplyCandidate>, Error>>
list_reply_candidates(Pool pool, std::chrono::duration<double> window,
                      std::chrono::duration<double> debounce,
                      std::chrono::duration<double> cooldown, std::int64_t limit) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<ReplyCandidate>(
      "SELECT post_id, owner_uid, author_instance_id FROM ( SELECT DISTINCT ON (p.owner_uid) p.id "
      "AS post_id, p.owner_uid, p.instance_id AS author_instance_id, p.last_user_comment_at FROM "
      "engine.world_posts p JOIN engine.world_enrollments we ON we.owner_uid = p.owner_uid AND "
      "we.town_enabled JOIN engine.persona_instances pi ON pi.id = p.instance_id AND pi.status = "
      "'active' JOIN engine.world_states ws ON ws.owner_uid = p.owner_uid WHERE "
      "p.last_user_comment_at > now() - make_interval(secs => $1) AND p.last_user_comment_at <= "
      "now() - make_interval(secs => $2) AND (p.last_reply_at IS NULL OR p.last_reply_at < now() - "
      "make_interval(secs => $3)) AND ws.worldview_set_at IS NOT NULL AND p.published_at >= "
      "ws.worldview_set_at AND NOT EXISTS ( SELECT 1 FROM engine.world_post_comments a WHERE "
      "a.post_id = p.id AND a.author_instance_id IS NOT NULL AND a.created_at > "
      "p.last_user_comment_at) ORDER BY p.owner_uid, p.last_user_comment_at ASC ) sub ORDER BY "
      "last_user_comment_at ASC LIMIT $4")
      .bind(window.count())
      .bind(debounce.count())
      .bind(cooldown.count())
      .bind(limit)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::int64_t, Error>> count_replies_today(Pool pool,
                                                                        core::Uuid owner_uid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<std::int64_t>(
      "SELECT count(*) FROM engine.world_post_comments c JOIN engine.world_posts p ON p.id = "
      "c.post_id WHERE p.owner_uid = $1 AND c.source = 'reply' AND c.created_at >= "
      "(date_trunc('day', now() AT TIME ZONE 'utc') AT TIME ZONE 'utc')")
      .bind(owner_uid)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<bool, Error>>
claim_reply_cooldown(Pool pool, core::Uuid post_id, std::chrono::duration<double> cooldown) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto affected =
      co_await query("UPDATE engine.world_posts SET last_reply_at = now() WHERE id = $1 AND "
                     "(last_reply_at IS NULL OR last_reply_at < now() - make_interval(secs => $2))")
          .bind(post_id)
          .bind(cooldown.count())
          .execute(**connection);
  if (!affected) {
    co_return std::unexpected(std::move(affected.error()));
  }
  co_return *affected > 0;
}

asio::awaitable<std::expected<bool, Error>> insert_reply_comment(Pool pool, core::Uuid post_id,
                                                                 core::Uuid author_instance_id,
                                                                 std::string content) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto affected =
      co_await query(
          "INSERT INTO engine.world_post_comments (post_id, author_instance_id, source, content) "
          "SELECT p.id, $2, 'reply', $3 FROM engine.world_posts p JOIN engine.world_states ws ON "
          "ws.owner_uid = p.owner_uid WHERE p.id = $1 AND p.published_at IS NOT NULL AND "
          "ws.worldview_set_at IS NOT NULL AND p.published_at >= ws.worldview_set_at")
          .bind(post_id)
          .bind(author_instance_id)
          .bind(content)
          .execute(**connection);
  if (!affected) {
    co_return std::unexpected(std::move(affected.error()));
  }
  co_return *affected > 0;
}

asio::awaitable<std::expected<std::optional<FeedPost>, Error>> get_post(Pool pool,
                                                                        core::Uuid post_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<FeedPost>(
      "SELECT p.id AS post_id, p.instance_id, pg.name AS author_name, p.content, p.published_at "
      "FROM engine.world_posts p JOIN engine.persona_instances pi ON pi.id = p.instance_id JOIN "
      "engine.persona_genomes pg ON pg.id = pi.genome_id WHERE p.id = $1 AND p.published_at IS NOT "
      "NULL")
      .bind(post_id)
      .fetch_optional(**connection);
}

} // namespace eros::store::repo::world_town
