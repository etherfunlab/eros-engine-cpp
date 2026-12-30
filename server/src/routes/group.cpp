// SPDX-License-Identifier: MIT
#include "routes/group.hpp"

#include "app_state.hpp"
#include "byoc.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "routes/router.hpp"

#include "eros/core/group.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/group.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace repo = store::repo::group;
using core::json::JsonReader;
using core::json::StructWriter;
using repo::Group;
using repo::MemberRefusal;

struct CreateGroupRequest {
  std::optional<std::string> title;
  std::vector<core::Uuid> member_session_ids;
};

std::vector<core::Uuid> read_uuids(JsonReader& reader) {
  std::vector<core::Uuid> out;
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    out.push_back(core::json::read_uuid(reader));
  }
  return out;
}

CreateGroupRequest read_create_group_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"title", "member_session_ids"};
  static constexpr std::array kDefaults{true, false};
  std::optional<std::string> title;
  std::optional<std::vector<core::Uuid>> members;
  dto::read_struct(reader, "struct CreateGroupRequest", kFields, kDefaults, false,
                   [&](std::size_t i) {
                     if (i == 0) {
                       title = dto::read_optional_string(reader);
                     } else {
                       members = read_uuids(reader);
                     }
                   });
  if (!members) {
    reader.missing_field("member_session_ids");
  }
  return {.title = std::move(title), .member_session_ids = std::move(*members)};
}

// `RenameGroupRequest`: its title. One left out of a map is none, as serde has it for an `Option`;
// an empty sequence is refused, for the field has no default.
std::optional<std::string> read_rename_group_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 1> kFields{"title"};
  static constexpr std::array kDefaults{false};
  std::optional<std::string> title;
  dto::read_struct(reader, "struct RenameGroupRequest", kFields, kDefaults, false,
                   [&](std::size_t) { title = dto::read_optional_string(reader); });
  return title;
}

// `AddMemberRequest`: the member's session.
core::Uuid read_add_member_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 1> kFields{"member_session_id"};
  static constexpr std::array kDefaults{false};
  std::optional<core::Uuid> member;
  dto::read_struct(reader, "struct AddMemberRequest", kFields, kDefaults, false,
                   [&](std::size_t) { member = core::json::read_uuid(reader); });
  if (!member) {
    reader.missing_field("member_session_id");
  }
  return *member;
}

AppError refusal(MemberRefusal why) {
  switch (why) {
  case MemberRefusal::NotFound:
    break;
  case MemberRefusal::WrongChannel:
    return group_pre_error(409, "wrong_channel", "member session is not a text session",
                           "会话类型不匹配");
  case MemberRefusal::Archived:
    return group_pre_error(409, "session_archived", "member session is archived", "这段关系已归档");
  case MemberRefusal::Byoc:
    return byoc::unsupported("group chat");
  case MemberRefusal::InstanceAlreadyMember:
    return group_pre_error(409, "instance_already_member", "the persona is already in the group",
                           "这个角色已经在群里了");
  case MemberRefusal::GroupFull:
    return group_pre_error(409, "group_full",
                           std::format("the group already has {} members", core::MAX_GROUP_MEMBERS),
                           std::format("群里最多 {} 位角色", core::MAX_GROUP_MEMBERS));
  }
  return group_pre_error(404, "session_not_found", "member session not found", "会话不存在");
}

using Title = std::optional<std::string>;

std::expected<Title, AppError> title_arg(const Title& raw) {
  if (!raw) {
    return Title{};
  }
  Title title = core::normalize_title(*raw);
  if (!title) {
    return std::unexpected(group_pre_error(
        422, "invalid_title",
        std::format("title must be 1 to {} characters after trimming, with no control character",
                    core::GROUP_TITLE_MAX_CHARS),
        "群名称无效"));
  }
  return title;
}

http::Response group_response(const Group& found) {
  StructWriter w;
  write(w, found);
  return http::json_response(200, std::move(w).text());
}

// The user's live group, or `group_not_found`.
asio::awaitable<std::expected<Group, AppError>> owned(AppState state, core::Uuid group_id,
                                                      core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto found = co_await repo::get(state.pool, group_id, user_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!found) {
    co_return std::unexpected(AppError::sqlx(found.error()));
  }
  if (!*found) {
    co_return std::unexpected(group_not_found());
  }
  co_return std::move(**found);
}

// The answer of a route that ends on the group as it now is.
asio::awaitable<http::Response> owned_response(AppState state, core::Uuid group_id,
                                               core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto found = co_await owned(std::move(state), group_id, user_id);
  co_return found ? group_response(*found) : into_response(found.error());
}

// `require_auth` sets the user on every request of the authenticated tree, before the handler.
core::Uuid caller(const http::Request& request) {
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  return *request.user;
}

asio::awaitable<http::Response> create_group(AppState state, http::Request request) {
  const core::Uuid user_id = caller(request);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto body = co_await http::json_body(std::move(request));
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  auto req = http::decode_json(*body, read_create_group_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  if (req->member_session_ids.empty()) {
    co_return into_response(group_pre_error(
        422, "unprocessable", "member_session_ids must not be empty", "请至少选择一位角色"));
  }
  auto title = title_arg(req->title);
  if (!title) {
    co_return into_response(title.error());
  }
  const auto created = co_await repo::create(state.pool, user_id, std::move(*title),
                                             std::move(req->member_session_ids));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!created) {
    co_return into_response(AppError::sqlx(created.error()));
  }
  if (!*created) {
    co_return into_response(refusal(created->error()));
  }
  co_return group_response(**created);
}

asio::awaitable<http::Response> list_groups(AppState state, http::Request request) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto groups = co_await repo::list(state.pool, caller(request));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!groups) {
    co_return into_response(AppError::sqlx(groups.error()));
  }
  StructWriter w;
  w.begin_object().field("groups").begin_array();
  for (const Group& one : *groups) {
    write(w, one);
  }
  w.end_array().end_object();
  co_return http::json_response(200, std::move(w).text());
}

asio::awaitable<http::Response> get_group(AppState state, http::Request request) {
  const auto group_id = http::path_uuid(request, "group_id");
  if (!group_id) {
    co_return http::rejection_response(group_id.error());
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await owned_response(state, *group_id, caller(request));
}

asio::awaitable<http::Response> rename_group(AppState state, http::Request request) {
  const auto group_id = http::path_uuid(request, "group_id");
  if (!group_id) {
    co_return http::rejection_response(group_id.error());
  }
  const core::Uuid user_id = caller(request);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto body = co_await http::json_body(std::move(request));
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  const auto req = http::decode_json(*body, read_rename_group_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  auto title = title_arg(*req);
  if (!title) {
    co_return into_response(title.error());
  }
  const auto renamed = co_await repo::rename(state.pool, *group_id, user_id, std::move(*title));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!renamed) {
    co_return into_response(AppError::sqlx(renamed.error()));
  }
  if (!*renamed) {
    co_return into_response(group_not_found());
  }
  co_return co_await owned_response(state, *group_id, user_id);
}

asio::awaitable<http::Response> add_member(AppState state, http::Request request) {
  const auto group_id = http::path_uuid(request, "group_id");
  if (!group_id) {
    co_return http::rejection_response(group_id.error());
  }
  const core::Uuid user_id = caller(request);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto body = co_await http::json_body(std::move(request));
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  const auto member = http::decode_json(*body, read_add_member_request);
  if (!member) {
    co_return http::rejection_response(member.error());
  }
  const auto before = co_await owned(state, *group_id, user_id);
  if (!before) {
    co_return into_response(before.error());
  }
  const auto added = co_await repo::add_member(state.pool, *group_id, user_id, *member);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!added) {
    co_return into_response(AppError::sqlx(added.error()));
  }
  if (!*added) {
    co_return into_response(refusal(added->error()));
  }
  co_return co_await owned_response(state, *group_id, user_id);
}

asio::awaitable<http::Response> remove_member(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "group_id", "member_session_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  const auto [group_id, member] = *ids;
  const core::Uuid user_id = caller(request);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto before = co_await owned(state, group_id, user_id);
  if (!before) {
    co_return into_response(before.error());
  }
  const auto removed = co_await repo::remove_member(state.pool, group_id, user_id, member);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!removed) {
    co_return into_response(AppError::sqlx(removed.error()));
  }
  if (!*removed) {
    co_return into_response(group_pre_error(
        404, "member_not_found", "the session is not a member of this group", "这个角色不在群里"));
  }
  co_return http::empty_response(204);
}

asio::awaitable<http::Response> archive_group(AppState state, http::Request request) {
  const auto group_id = http::path_uuid(request, "group_id");
  if (!group_id) {
    co_return http::rejection_response(group_id.error());
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto archived = co_await repo::archive(state.pool, *group_id, caller(request));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!archived) {
    co_return into_response(AppError::sqlx(archived.error()));
  }
  co_return *archived ? http::empty_response(204) : into_response(group_not_found());
}

} // namespace

void write(StructWriter& w, const Group& group) {
  w.begin_object().field("group_id").value(group.id.to_string()).field("title");
  w.value(group.title);
  w.field("members").begin_array();
  for (const repo::GroupMember& member : group.members) {
    w.begin_object()
        .field("member_session_id")
        .value(member.member_session_id.to_string())
        .field("instance_id")
        .value(member.instance_id.to_string())
        .field("joined_at")
        .value(core::format_rfc3339(member.joined_at))
        .end_object();
  }
  w.end_array()
      .field("created_at")
      .value(core::format_rfc3339(group.created_at))
      .field("last_active_at")
      .value(core::format_rfc3339(group.last_active_at))
      .field("last_message");
  if (const auto& last = group.last_message) {
    w.begin_object()
        .field("message_id")
        .value(last->message_id.to_string())
        .field("role")
        .value(last->role)
        .field("speaker_session_id");
    w.value(last->speaker_session_id.transform(&core::Uuid::to_string));
    w.field("preview")
        .value(last->preview)
        .field("is_image")
        .value(last->is_image)
        .field("sent_at")
        .value(core::format_rfc3339(last->sent_at))
        .end_object();
  } else {
    w.value(nullptr);
  }
  w.field("unread_count").value(group.unread_count).end_object();
}

AppError group_pre_error(unsigned status, std::string_view code, std::string message,
                         std::string user_message) {
  return AppError::stream_pre(StreamPreError{
      .status = status,
      .code = code,
      .message = std::move(message),
      .user_message = std::move(user_message),
      .original_user_message_id = std::nullopt,
  });
}

AppError group_not_found() {
  return group_pre_error(404, "group_not_found", "group not found", "群聊不存在");
}

void group(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  const http::Layers layers = authenticated(state);
  using Route = asio::awaitable<http::Response> (*)(AppState, http::Request);
  const auto add = [&](verb method, std::string_view pattern, Route route) {
    router.add(
        method, pattern,
        [state, route](http::Request request) { return route(state, std::move(request)); }, layers);
  };
  add(verb::post, "/v2/comp/group", create_group);
  add(verb::get, "/v2/comp/groups", list_groups);
  add(verb::get, "/v2/comp/group/{group_id}", get_group);
  add(verb::patch, "/v2/comp/group/{group_id}", rename_group);
  add(verb::delete_, "/v2/comp/group/{group_id}", archive_group);
  add(verb::post, "/v2/comp/group/{group_id}/members", add_member);
  add(verb::delete_, "/v2/comp/group/{group_id}/members/{member_session_id}", remove_member);
}

} // namespace eros::server::routes
