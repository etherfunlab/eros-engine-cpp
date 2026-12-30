// SPDX-License-Identifier: MIT
#include "routes/reaction.hpp"

// A bare "reaction.hpp" is this directory's.
#include "../reaction.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/response.hpp"
#include "routes/companion.hpp"
#include "routes/router.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
using core::json::JsonReader;
using core::json::StructWriter;

// `require_auth` sets the user on every request of the authenticated tree, before the handler.
core::Uuid user_of(const http::Request& request) {
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  return *request.user;
}

// `ReactionRequest`, which is its one field.
std::string read_reaction_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 1> kFields{"emoji"};
  static constexpr std::array kDefaults{false};
  std::optional<std::string> emoji;
  dto::read_struct(reader, "struct ReactionRequest", kFields, kDefaults, false,
                   [&](std::size_t) { emoji = reader.read_string(); });
  if (!emoji) {
    reader.missing_field("emoji");
  }
  return std::move(*emoji);
}

// `assistant_row`: the session is the caller's and no group's, the message is in it, and it is
// hers.
asio::awaitable<std::expected<void, AppError>> check_assistant_row(AppState state,
                                                                   core::Uuid session_id,
                                                                   core::Uuid message_id,
                                                                   core::Uuid user_id) {
  const auto session = co_await require_session_for_user(state, session_id, user_id);
  if (!session) {
    co_return std::unexpected(session.error());
  }
  if (session->channel == "group") {
    co_return std::unexpected(AppError::conflict("wrong_channel"));
  }
  const auto row = co_await chat::message_by_id_in_session(state.pool, session_id, message_id);
  if (!row) {
    co_return std::unexpected(AppError::sqlx(row.error()));
  }
  if (!*row) {
    co_return std::unexpected(AppError::not_found("no such message"));
  }
  if ((*row)->role != "assistant") {
    co_return std::unexpected(AppError::conflict("not an assistant message"));
  }
  co_return std::expected<void, AppError>{};
}

// `PUT /v2/comp/session/{session_id}/message/{message_id}/reaction`. Whether the emoji is valid is
// said only to the owner of the message.
asio::awaitable<http::Response> put_reaction(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "session_id", "message_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  const auto [session_id, message_id] = *ids;
  auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(std::move(body.error()));
  }
  auto raw = http::decode_json(*body, &read_reaction_request);
  if (!raw) {
    co_return http::rejection_response(std::move(raw.error()));
  }
  const auto checked =
      co_await check_assistant_row(state, session_id, message_id, user_of(request));
  if (!checked) {
    co_return into_response(checked.error());
  }
  const auto emoji = server::reaction::validate(*raw, state.config->reaction_emoji);
  if (!emoji) {
    co_return into_response(AppError::bad_request(std::string(to_string(emoji.error()))));
  }
  const auto stored = co_await chat::set_reaction(state.pool, message_id, std::string(*emoji));
  if (!stored) {
    co_return into_response(AppError::sqlx(stored.error()));
  }
  if (!*stored) {
    co_return into_response(AppError::conflict("not an assistant message"));
  }
  const auto& [reaction, reacted_at] = **stored;
  StructWriter w;
  w.begin_object()
      .field("message_id")
      .value(message_id.to_string())
      .field("emoji")
      .value(reaction)
      .field("reacted_at")
      .value(core::format_rfc3339(reacted_at))
      .end_object();
  co_return http::json_response(200, std::move(w).text());
}

// `DELETE /v2/comp/session/{session_id}/message/{message_id}/reaction`: 204, a reaction or none.
asio::awaitable<http::Response> delete_reaction(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "session_id", "message_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  const auto [session_id, message_id] = *ids;
  const auto checked =
      co_await check_assistant_row(state, session_id, message_id, user_of(request));
  if (!checked) {
    co_return into_response(checked.error());
  }
  const auto cleared = co_await chat::clear_reaction(state.pool, message_id);
  if (!cleared) {
    co_return into_response(AppError::sqlx(cleared.error()));
  }
  co_return http::empty_response(204);
}

// `GET /v2/comp/reactions`: the allowed base emoji in the deployment's order, null for every one.
asio::awaitable<http::Response> get_reaction_allowlist(AppState state, http::Request /*request*/) {
  StructWriter w;
  w.begin_object().field("allowed");
  if (const auto& allowlist = state.config->reaction_emoji) {
    w.begin_array();
    for (const std::string_view emoji : allowlist->listing()) {
      w.value(emoji);
    }
    w.end_array();
  } else {
    w.value(nullptr);
  }
  w.end_object();
  co_return http::json_response(200, std::move(w).text());
}

} // namespace

void reaction(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  constexpr std::string_view kReaction =
      "/v2/comp/session/{session_id}/message/{message_id}/reaction";
  router.add(
      verb::put, kReaction,
      [state](http::Request request) { return put_reaction(state, std::move(request)); },
      authenticated(state));
  router.add(
      verb::delete_, kReaction,
      [state](http::Request request) { return delete_reaction(state, std::move(request)); },
      authenticated(state));
  router.add(
      verb::get, "/v2/comp/reactions",
      [state](http::Request request) { return get_reaction_allowlist(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
