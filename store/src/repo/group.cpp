// SPDX-License-Identifier: MIT
#include "eros/store/repo/group.hpp"

#include "eros/core/group.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/session_archive.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::group {

namespace {

namespace asio = boost::asio;

// What `admit` answers: the member is in, or why not.
using Admission = std::expected<void, MemberRefusal>;

// `GroupRow`: a group with its newest visible message, without its members.
struct GroupRow {
  Group group;
};

// A row a client shows, on the `chat_messages` alias `m`: the one rule behind both `last_message`
// and `unread_count`.
constexpr std::string_view VISIBLE_ROW =
    "m.role IN ('user', 'assistant') AND m.channel IS DISTINCT FROM 'product_qa' AND "
    "(btrim(m.content, E' \\t\\r\\n\\f\\013') <> '' OR m.metadata ? 'image')";

constexpr std::string_view MEMBERS_SQL =
    "SELECT gm.member_session_id, s.instance_id, gm.joined_at FROM engine.chat_session_members gm "
    "JOIN engine.chat_sessions s ON s.id = gm.member_session_id WHERE gm.group_session_id = $1 AND "
    "NOT s.archived AND s.instance_id IS NOT NULL ORDER BY gm.joined_at, gm.member_session_id";

// Upstream's `GROUP_SQL`, for `get` and `list`, then `tail`.
std::string group_sql(std::string_view tail) {
  return std::format(
      "SELECT s.id, s.user_id, s.title, s.created_at, s.last_active_at, lm.id AS lm_message_id, "
      "lm.role AS lm_role, lm.speaker_session_id AS lm_speaker_session_id, left(btrim(lm.content, "
      "E' \\t\\r\\n\\f\\013'), 120) AS lm_preview, COALESCE(lm.metadata ? 'image', false) AS "
      "lm_is_image, lm.sent_at AS lm_sent_at, (SELECT count(*) FROM engine.chat_messages m WHERE "
      "m.session_id = s.id AND m.role <> 'user' AND m.read_at IS NULL AND "
      "{}"
      ") AS unread_count FROM engine.chat_sessions s LEFT JOIN LATERAL ( SELECT m.id, m.role, "
      "m.speaker_session_id, m.content, m.metadata, m.sent_at FROM engine.chat_messages m WHERE "
      "m.session_id = s.id AND "
      "{}"
      " ORDER BY m.sent_at DESC, m.id DESC LIMIT 1 ) lm ON true"
      "{}",
      VISIBLE_ROW, VISIBLE_ROW, tail);
}

// The lateral join's columns, all NULL for a group with no visible row.
std::optional<GroupLastMessage> last_message(RowReader& r) {
  auto message_id = r.get<std::optional<core::Uuid>>("lm_message_id");
  auto role = r.get<std::optional<std::string>>("lm_role");
  auto speaker_session_id = r.get<std::optional<core::Uuid>>("lm_speaker_session_id");
  auto preview = r.get<std::optional<std::string>>("lm_preview");
  auto is_image = r.get<std::optional<bool>>("lm_is_image");
  auto sent_at = r.get<std::optional<core::Timestamp>>("lm_sent_at");
  if (!message_id || !role || !preview || !is_image || !sent_at) {
    return std::nullopt;
  }
  return GroupLastMessage{
      .message_id = *message_id,
      .role = std::move(*role),
      .speaker_session_id = speaker_session_id,
      .preview = std::move(*preview),
      .is_image = *is_image,
      .sent_at = *sent_at,
  };
}

std::expected<GroupRow, Error> from_row(const Row& row, std::type_identity<GroupRow> /*type*/) {
  RowReader r{row};
  return r.finish(GroupRow{
      .group =
          Group{
              .id = r.get<core::Uuid>("id"),
              .user_id = r.get<core::Uuid>("user_id"),
              .title = r.get<std::optional<std::string>>("title"),
              .created_at = r.get<core::Timestamp>("created_at"),
              .last_active_at = r.get<core::Timestamp>("last_active_at"),
              .members = {},
              .last_message = last_message(r),
              .unread_count = r.get<std::int64_t>("unread_count"),
          },
  });
}

asio::awaitable<std::expected<Group, Error>> with_members(Pool pool, GroupRow r) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto members = co_await active_members(pool, r.group.id);
  if (!members) {
    co_return std::unexpected(std::move(members.error()));
  }
  r.group.members = std::move(*members);
  co_return std::move(r.group);
}

// The member checks and the insert, inside the caller's transaction, which holds the group row.
asio::awaitable<std::expected<Admission, Error>> admit(Connection* connection, core::Uuid group_id,
                                                       core::Uuid user_id, core::Uuid member) {
  using Columns = std::tuple<core::Uuid, std::string, bool, std::optional<core::Uuid>, bool>;
  // FOR SHARE cannot lock the nullable side of the join, so it names the session.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto row = co_await query_as<Columns>(
                 "SELECT s.user_id, s.channel, s.archived, s.instance_id, pi.byoc_key IS NOT NULL "
                 "FROM engine.chat_sessions s LEFT JOIN engine.persona_instances pi ON pi.id = "
                 "s.instance_id WHERE s.id = $1 FOR SHARE OF s")
                 .bind(member)
                 .fetch_optional(*connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return Admission(std::unexpected(MemberRefusal::NotFound));
  }
  const auto& [owner, channel, archived, instance_id, byoc] = **row;
  if (owner != user_id) {
    co_return Admission(std::unexpected(MemberRefusal::NotFound));
  }
  if (channel != "text") {
    co_return Admission(std::unexpected(MemberRefusal::WrongChannel));
  }
  if (archived) {
    co_return Admission(std::unexpected(MemberRefusal::Archived));
  }
  if (byoc) {
    co_return Admission(std::unexpected(MemberRefusal::Byoc));
  }
  if (!instance_id) {
    co_return Admission(std::unexpected(MemberRefusal::NotFound));
  }
  auto seated = co_await query_scalar<bool>(
                    "SELECT EXISTS (SELECT 1 FROM engine.chat_session_members gm JOIN "
                    "engine.chat_sessions s ON s.id = gm.member_session_id WHERE "
                    "gm.group_session_id = $1 AND s.instance_id = $2 AND NOT s.archived)")
                    .bind(group_id)
                    .bind(*instance_id)
                    .fetch_one(*connection);
  if (!seated) {
    co_return std::unexpected(std::move(seated.error()));
  }
  if (*seated) {
    co_return Admission(std::unexpected(MemberRefusal::InstanceAlreadyMember));
  }
  auto count =
      co_await query_scalar<std::int64_t>(
          "SELECT count(*) FROM engine.chat_session_members gm JOIN engine.chat_sessions s ON s.id "
          "= gm.member_session_id WHERE gm.group_session_id = $1 AND NOT s.archived")
          .bind(group_id)
          .fetch_one(*connection);
  if (!count) {
    co_return std::unexpected(std::move(count.error()));
  }
  if (std::cmp_greater_equal(*count, core::MAX_GROUP_MEMBERS)) {
    co_return Admission(std::unexpected(MemberRefusal::GroupFull));
  }
  // clock_timestamp(), not the column's now() default: now() is the transaction's start, so every
  // member `create` adds would share one joined_at and lose their argument order.
  auto done = co_await query("INSERT INTO engine.chat_session_members (group_session_id, "
                             "member_session_id, joined_at) VALUES ($1, $2, clock_timestamp())")
                  .bind(group_id)
                  .bind(member)
                  .execute(*connection);
  if (!done) {
    co_return std::unexpected(std::move(done.error()));
  }
  co_return Admission{};
}

// `create`'s transaction: the new group's id. Its connection is back in the pool when it returns.
asio::awaitable<std::expected<std::expected<core::Uuid, MemberRefusal>, Error>>
create_with_members(Pool pool, core::Uuid user_id, std::optional<std::string> title,
                    std::vector<core::Uuid> members) {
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
  auto id = co_await query_scalar<core::Uuid>("INSERT INTO engine.chat_sessions (user_id, channel, "
                                              "title) VALUES ($1, 'group', $2) RETURNING id")
                .bind(user_id)
                .bind(title)
                .fetch_one(**connection);
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  for (const core::Uuid& member : members) {
    auto admission = co_await admit(&**connection, *id, user_id, member);
    if (!admission) {
      co_return std::unexpected(std::move(admission.error()));
    }
    if (!*admission) {
      // The group row rolls back with the refusal.
      co_return std::expected<core::Uuid, MemberRefusal>(std::unexpected(admission->error()));
    }
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return std::expected<core::Uuid, MemberRefusal>(*id);
}

// The group row alone. Its connection is back in the pool when it returns.
asio::awaitable<std::expected<std::optional<GroupRow>, Error>>
group_row(Pool pool, core::Uuid group_id, core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<GroupRow>(
      group_sql(" WHERE s.id = $1 AND s.user_id = $2 AND s.channel = 'group' AND NOT s.archived"))
      .bind(group_id)
      .bind(user_id)
      .fetch_optional(**connection);
}

// `group_row` for every live group of the user's.
asio::awaitable<std::expected<std::vector<GroupRow>, Error>> group_rows(Pool pool,
                                                                        core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<GroupRow>(
      group_sql(" WHERE s.user_id = $1 AND s.channel = 'group' AND NOT s.archived ORDER BY "
                "s.last_active_at DESC"))
      .bind(user_id)
      .fetch_all(**connection);
}

} // namespace

std::expected<GroupMember, Error> from_row(const Row& row,
                                           std::type_identity<GroupMember> /*type*/) {
  RowReader r{row};
  return r.finish(GroupMember{
      .member_session_id = r.get<core::Uuid>("member_session_id"),
      .instance_id = r.get<core::Uuid>("instance_id"),
      .joined_at = r.get<core::Timestamp>("joined_at"),
  });
}

std::expected<GroupReaction, Error> from_row(const Row& row,
                                             std::type_identity<GroupReaction> /*type*/) {
  RowReader r{row};
  return r.finish(GroupReaction{
      .message_id = r.get<core::Uuid>("message_id"),
      .member_session_id = r.get<std::optional<core::Uuid>>("member_session_id"),
      .emoji = r.get<std::string>("emoji"),
      .reacted_at = r.get<core::Timestamp>("reacted_at"),
  });
}

std::expected<GroupReactedMessage, Error>
from_row(const Row& row, std::type_identity<GroupReactedMessage> /*type*/) {
  RowReader r{row};
  return r.finish(GroupReactedMessage{
      .content = r.get<std::string>("content"),
      .is_action = r.get<bool>("is_action"),
      .has_image_url = r.get<bool>("has_image_url"),
      .member_session_id = r.get<std::optional<core::Uuid>>("member_session_id"),
      .emoji = r.get<std::string>("emoji"),
  });
}

asio::awaitable<std::expected<std::expected<Group, MemberRefusal>, Error>>
create(Pool pool, core::Uuid user_id, std::optional<std::string> title,
       std::vector<core::Uuid> members) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto id = co_await create_with_members(pool, user_id, std::move(title), std::move(members));
  if (!id) {
    co_return std::unexpected(std::move(id.error()));
  }
  if (!*id) {
    co_return std::expected<Group, MemberRefusal>(std::unexpected(id->error()));
  }
  auto group = co_await get(pool, **id, user_id);
  if (!group) {
    co_return std::unexpected(std::move(group.error()));
  }
  if (!*group) {
    // Upstream's `expect`.
    throw std::logic_error("the group just committed");
  }
  co_return std::expected<Group, MemberRefusal>(std::move(**group));
}

asio::awaitable<std::expected<std::optional<Group>, Error>> get(Pool pool, core::Uuid group_id,
                                                                core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto row = co_await group_row(pool, group_id, user_id);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<Group>{};
  }
  auto group = co_await with_members(pool, std::move(**row));
  if (!group) {
    co_return std::unexpected(std::move(group.error()));
  }
  co_return std::move(*group);
}

asio::awaitable<std::expected<std::vector<Group>, Error>> list(Pool pool, core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows = co_await group_rows(pool, user_id);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::vector<Group> out;
  out.reserve(rows->size());
  for (GroupRow& row : *rows) {
    auto group = co_await with_members(pool, std::move(row));
    if (!group) {
      co_return std::unexpected(std::move(group.error()));
    }
    out.push_back(std::move(*group));
  }
  co_return out;
}

asio::awaitable<std::expected<bool, Error>>
rename(Pool pool, core::Uuid group_id, core::Uuid user_id, std::optional<std::string> title) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto changed = co_await query("UPDATE engine.chat_sessions SET title = $3 WHERE id = $1 AND "
                                "user_id = $2 AND channel = 'group' AND NOT archived")
                     .bind(group_id)
                     .bind(user_id)
                     .bind(title)
                     .execute(**connection);
  if (!changed) {
    co_return std::unexpected(std::move(changed.error()));
  }
  co_return *changed == 1;
}

asio::awaitable<std::expected<std::expected<void, MemberRefusal>, Error>>
add_member(Pool pool, core::Uuid group_id, core::Uuid user_id, core::Uuid member) {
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
  auto locked = co_await query_scalar<core::Uuid>(
                    "SELECT id FROM engine.chat_sessions WHERE id = $1 AND user_id = $2 AND "
                    "channel = 'group' AND NOT archived FOR UPDATE")
                    .bind(group_id)
                    .bind(user_id)
                    .fetch_optional(**connection);
  if (!locked) {
    co_return std::unexpected(std::move(locked.error()));
  }
  if (!*locked) {
    co_return Admission(std::unexpected(MemberRefusal::NotFound));
  }
  auto admission = co_await admit(&**connection, group_id, user_id, member);
  if (!admission) {
    co_return std::unexpected(std::move(admission.error()));
  }
  if (*admission) {
    auto committed = co_await commit(**connection);
    if (!committed) {
      co_return std::unexpected(std::move(committed.error()));
    }
  }
  co_return *admission;
}

asio::awaitable<std::expected<bool, Error>> remove_member(Pool pool, core::Uuid group_id,
                                                          core::Uuid user_id, core::Uuid member) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto changed =
      co_await query("DELETE FROM engine.chat_session_members gm USING engine.chat_sessions g "
                     "WHERE gm.group_session_id = $1 AND gm.member_session_id = $3 AND g.id = "
                     "gm.group_session_id AND g.user_id = $2")
          .bind(group_id)
          .bind(user_id)
          .bind(member)
          .execute(**connection);
  if (!changed) {
    co_return std::unexpected(std::move(changed.error()));
  }
  co_return *changed == 1;
}

asio::awaitable<std::expected<bool, Error>> archive(Pool pool, core::Uuid group_id,
                                                    core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto changed = co_await query("UPDATE engine.chat_sessions SET archived = true WHERE id = $1 AND "
                                "user_id = $2 AND channel = 'group' AND NOT archived")
                     .bind(group_id)
                     .bind(user_id)
                     .execute(**connection);
  if (!changed) {
    co_return std::unexpected(std::move(changed.error()));
  }
  co_return *changed == 1;
}

asio::awaitable<std::expected<std::vector<GroupMember>, Error>>
active_members(Pool pool, core::Uuid group_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<GroupMember>(std::string(MEMBERS_SQL))
      .bind(group_id)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::map<core::Uuid, std::string>, Error>>
speaker_names(Pool pool, std::vector<core::Uuid> session_ids) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto rows = co_await query_as<std::tuple<core::Uuid, std::string>>(
                  "SELECT s.id, g.name FROM engine.chat_sessions s JOIN engine.persona_instances "
                  "pi ON pi.id = s.instance_id JOIN engine.persona_genomes g ON g.id = "
                  "pi.genome_id WHERE s.id = ANY($1)")
                  .bind(session_ids)
                  .fetch_all(**connection);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::map<core::Uuid, std::string> names;
  for (auto& [session_id, name] : *rows) {
    names.insert_or_assign(session_id, std::move(name));
  }
  co_return names;
}

asio::awaitable<std::expected<bool, Error>>
add_reaction_if_live(Pool pool, core::Uuid group_session_id, core::Uuid message_id,
                     core::Uuid member_session_id, std::string emoji) {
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
  auto live = co_await session_archive::lock_live_session(**connection, group_session_id);
  if (!live) {
    co_return std::unexpected(std::move(live.error()));
  }
  if (!*live) {
    co_return false;
  }
  auto written =
      co_await query("INSERT INTO engine.chat_message_reactions (message_id, member_session_id, "
                     "emoji, reacted_at) SELECT $2, $3, $4, clock_timestamp() WHERE EXISTS (SELECT "
                     "1 FROM engine.chat_messages WHERE id = $2 AND session_id = $1 AND role = "
                     "'user') AND EXISTS (SELECT 1 FROM engine.chat_sessions WHERE id = $3 AND NOT "
                     "archived) ON CONFLICT (message_id, member_session_id) DO NOTHING")
          .bind(group_session_id)
          .bind(message_id)
          .bind(member_session_id)
          .bind(emoji)
          .execute(**connection);
  if (!written) {
    co_return std::unexpected(std::move(written.error()));
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return *written > 0;
}

asio::awaitable<std::expected<std::vector<GroupReaction>, Error>>
reactions_for(Pool pool, std::vector<core::Uuid> message_ids) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<GroupReaction>(
      "SELECT message_id, member_session_id, emoji, reacted_at FROM engine.chat_message_reactions "
      "WHERE message_id = ANY($1) ORDER BY message_id, reacted_at, id")
      .bind(message_ids)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<std::vector<GroupReactedMessage>, Error>>
reactions_since_previous_user_row(Pool pool, core::Uuid group_session_id,
                                  core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<GroupReactedMessage>(
      "WITH cur AS ( SELECT sent_at FROM engine.chat_messages WHERE id = $2 AND session_id = $1 ) "
      "SELECT COALESCE(NULLIF(btrim(m.pre_filter_content), ''), m.content) AS content, "
      "COALESCE(m.metadata ? 'action', false) AS is_action, COALESCE(m.metadata ? 'image_url', "
      "false) AS has_image_url, r.member_session_id, r.emoji FROM engine.chat_message_reactions r "
      "JOIN engine.chat_messages m ON m.id = r.message_id AND m.session_id = $1, cur WHERE "
      "r.reacted_at <= cur.sent_at AND r.reacted_at > COALESCE( (SELECT p.sent_at FROM "
      "engine.chat_messages p WHERE p.session_id = $1 AND p.role = 'user' AND p.sent_at < "
      "cur.sent_at ORDER BY p.sent_at DESC LIMIT 1), '-infinity'::timestamptz) ORDER BY "
      "r.reacted_at, r.id")
      .bind(group_session_id)
      .bind(user_message_id)
      .fetch_all(**connection);
}

} // namespace eros::store::repo::group
