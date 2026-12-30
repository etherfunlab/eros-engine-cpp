// SPDX-License-Identifier: MIT
#include "routes/activities.hpp"

#include "cancelled.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "pipeline/activity.hpp"
#include "routes/companion_stream.hpp"
#include "routes/router.hpp"
#include "routes/views.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/activity.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <expected>
#include <optional>
#include <string>
#include <utility>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace activity = store::repo::activity;
using core::json::StructWriter;
using pipeline::activity::Settlement;

AppError not_found() {
  return AppError::stream_pre({
      .status = 404,
      .code = "activity_not_found",
      .message = "activity not found in this session",
      .user_message = "找不到这次约会",
      .original_user_message_id = std::nullopt,
  });
}

// `ActivityEndResponse`: the three parts of what the date moved are `null` when its settlement
// wrote no event.
std::string body_of(const Settlement& settled, core::Timestamp now) {
  StructWriter w;
  w.begin_object();
  write(w.field("activity"), ActivityView::from_record(settled.activity, now, settled.deltas));
  write_affinity_snapshot(w.field("affinity"),
                          settled.affinity.value_or(core::Affinity::unrecorded()));
  w.field("effective_deltas");
  if (settled.deltas) {
    write(w, settled.deltas->effective);
  } else {
    w.value(nullptr);
  }
  w.field("effective_deltas_computed");
  if (settled.deltas) {
    write(w, settled.deltas->lines);
  } else {
    w.value(nullptr);
  }
  w.field("label_changes");
  if (settled.deltas && settled.deltas->label_changes) {
    write(w, *settled.deltas->label_changes);
  } else {
    w.value(nullptr);
  }
  w.end_object();
  return std::move(w).text();
}

asio::awaitable<std::expected<std::string, AppError>> end_at(AppState state, core::Uuid session_id,
                                                             core::Uuid activity_id,
                                                             core::Uuid user_id,
                                                             core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session = co_await resolve_text_session(state, session_id, user_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!session) {
    co_return std::unexpected(session.error());
  }
  const auto date = co_await activity::get(state.pool, activity_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!date) {
    co_return std::unexpected(AppError::sqlx(date.error()));
  }
  if (!*date || (*date)->session_id != session_id) {
    co_return std::unexpected(not_found());
  }
  if ((*date)->status_at(now) == activity::ActivityStatus::Ongoing) {
    const auto ended = co_await activity::end_early(state.pool, activity_id, now);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!ended) {
      co_return std::unexpected(AppError::sqlx(ended.error()));
    }
  }
  const auto settled = co_await pipeline::activity::settle(state, activity_id, now);
  if (!settled) {
    co_return std::unexpected(settled.error());
  }
  co_return body_of(*settled, now);
}

asio::awaitable<http::Response> end_activity(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "session_id", "activity_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = *request.user;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto body = co_await end_at(state, ids->first, ids->second, user_id, core::utc_now());
  if (!body) {
    co_return into_response(body.error());
  }
  co_return http::json_response(200, std::move(*body));
}

} // namespace

void activities(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::post, "/v2/comp/session/{session_id}/activities/{activity_id}/end",
      [state](http::Request request) { return end_activity(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
