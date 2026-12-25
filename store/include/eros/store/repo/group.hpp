// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `GroupRepo` (`group.rs`): group chat sessions and their members. A group is a
// `chat_sessions` row on the channel `group`; its members are the caller's own 1:1 text sessions.
// Every write that adds a member holds the group row, which is what keeps the cap.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace eros::store::repo::group {

// `GroupMember`.
struct GroupMember {
  core::Uuid member_session_id;
  core::Uuid instance_id;
  core::Timestamp joined_at;

  bool operator==(const GroupMember&) const = default;
};

std::expected<GroupMember, Error> from_row(const Row& row, std::type_identity<GroupMember> type);

// `GroupLastMessage`: the group's newest visible row, a user or assistant row that is not a product
// answer and has text or an image. `speaker_session_id` is the speaker's member session on an
// assistant row; `preview` is the content, trimmed and cut to 120 characters.
struct GroupLastMessage {
  core::Uuid message_id;
  std::string role;
  std::optional<core::Uuid> speaker_session_id;
  std::string preview;
  bool is_image = false;
  core::Timestamp sent_at;

  bool operator==(const GroupLastMessage&) const = default;
};

// `Group`. `unread_count` counts the visible assistant rows without a `read_at`.
struct Group {
  core::Uuid id;
  core::Uuid user_id;
  std::optional<std::string> title;
  core::Timestamp created_at;
  core::Timestamp last_active_at;
  std::vector<GroupMember> members;
  std::optional<GroupLastMessage> last_message;
  std::int64_t unread_count = 0;
};

// `GroupReaction`: one member's reaction on a user row. `member_session_id` is none once that
// session is gone.
struct GroupReaction {
  core::Uuid message_id;
  std::optional<core::Uuid> member_session_id;
  std::string emoji;
  core::Timestamp reacted_at;
};

std::expected<GroupReaction, Error> from_row(const Row& row,
                                             std::type_identity<GroupReaction> type);

// `GroupReactedMessage`: a reaction in a turn's window with the user row it is on. `content` is
// the row's `pre_filter_content` when that is not blank, else its content.
struct GroupReactedMessage {
  std::string content;
  bool is_action = false;
  bool has_image_url = false;
  std::optional<core::Uuid> member_session_id;
  std::string emoji;

  bool operator==(const GroupReactedMessage&) const = default;
};

std::expected<GroupReactedMessage, Error> from_row(const Row& row,
                                                   std::type_identity<GroupReactedMessage> type);

// `MemberRefusal`: why a session cannot join a group. `NotFound` covers another user's session
// too; `Byoc` is a session whose instance has no card to open.
enum class MemberRefusal : std::uint8_t {
  NotFound,
  WrongChannel,
  Archived,
  Byoc,
  InstanceAlreadyMember,
  GroupFull,
};

// `create`: the group with these members in this order, in one transaction. The first refusal
// rolls all of it back. The outer error is the database's.
boost::asio::awaitable<std::expected<std::expected<Group, MemberRefusal>, Error>>
create(Pool pool, core::Uuid user_id, std::optional<std::string> title,
       std::vector<core::Uuid> members);

// `get`: the user's live group.
boost::asio::awaitable<std::expected<std::optional<Group>, Error>>
get(Pool pool, core::Uuid group_id, core::Uuid user_id);

// `list`: the user's live groups, the last active first.
boost::asio::awaitable<std::expected<std::vector<Group>, Error>> list(Pool pool,
                                                                      core::Uuid user_id);

// `rename`: false when the user has no such live group. No title clears it.
boost::asio::awaitable<std::expected<bool, Error>>
rename(Pool pool, core::Uuid group_id, core::Uuid user_id, std::optional<std::string> title);

// `add_member`, holding the group row; `NotFound` also when the user has no such live group.
boost::asio::awaitable<std::expected<std::expected<void, MemberRefusal>, Error>>
add_member(Pool pool, core::Uuid group_id, core::Uuid user_id, core::Uuid member);

// `remove_member`: false when `member` is not in a group of the user's with this id.
boost::asio::awaitable<std::expected<bool, Error>>
remove_member(Pool pool, core::Uuid group_id, core::Uuid user_id, core::Uuid member);

// `archive`: false when the user has no such live group.
boost::asio::awaitable<std::expected<bool, Error>> archive(Pool pool, core::Uuid group_id,
                                                           core::Uuid user_id);

// `active_members`: the members whose 1:1 session is still live, in join order.
boost::asio::awaitable<std::expected<std::vector<GroupMember>, Error>>
active_members(Pool pool, core::Uuid group_id);

// `speaker_names`: the persona names of these sessions, archived or not. A session that is gone is
// absent from the map.
boost::asio::awaitable<std::expected<std::map<core::Uuid, std::string>, Error>>
speaker_names(Pool pool, std::vector<core::Uuid> session_ids);

// `add_reaction_if_live`: a member's reaction on a user row of the group, in one transaction that
// holds the group session row (`session_archive::lock_live_session`). False, and nothing written,
// when the group is not live, the row is not a user row of the group, the member's session is
// archived or unknown, or the member has already reacted on that row.
boost::asio::awaitable<std::expected<bool, Error>>
add_reaction_if_live(Pool pool, core::Uuid group_session_id, core::Uuid message_id,
                     core::Uuid member_session_id, std::string emoji);

// `reactions_for`: the reactions on these messages, grouped by message, the oldest first in each.
boost::asio::awaitable<std::expected<std::vector<GroupReaction>, Error>>
reactions_for(Pool pool, std::vector<core::Uuid> message_ids);

// `reactions_since_previous_user_row`: the reactions on the group's user rows stamped after the
// newest user row sent strictly before `user_message_id`'s, and at or before that row's `sent_at`,
// the oldest first. Without a previous user row there is no lower bound; a message outside the
// group yields nothing.
boost::asio::awaitable<std::expected<std::vector<GroupReactedMessage>, Error>>
reactions_since_previous_user_row(Pool pool, core::Uuid group_session_id,
                                  core::Uuid user_message_id);

} // namespace eros::store::repo::group
