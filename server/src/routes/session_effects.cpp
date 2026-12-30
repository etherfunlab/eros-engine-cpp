// SPDX-License-Identifier: MIT
#include "routes/session_effects.hpp"

#include "cancelled.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "pipeline/handlers.hpp"
#include "prompt/prompt.hpp"
#include "routes/companion_stream.hpp"
#include "routes/router.hpp"
#include "routes/views.hpp"

#include "eros/core/cycle.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <cmath>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
using core::json::StructWriter;

constexpr double MS_PER_HOUR = 3'600'000.0;

struct EffectsResponse {
  std::vector<core::ActiveEffect> effects;
  std::optional<core::Needs> needs;
  std::optional<EventView> event;
  std::optional<EventView> background_event;
  std::optional<EventView> cycle_event;
  core::Timestamp as_of;
  std::optional<core::Timestamp> changes_at;
  std::optional<ActivityView> activity;
};

// `EffectView` and `NeedsView` are flat, and what the core writes of the two types.
template <class T> void write_flat(StructWriter& w, const T& value) {
  core::Json json;
  to_json(json, value);
  w.begin_object();
  for (const auto& [key, member] : json.items()) {
    w.field(key).value(core::Value(member));
  }
  w.end_object();
}

void write_event(StructWriter& w, std::string_view name, const std::optional<EventView>& event) {
  w.field(name);
  if (event) {
    write(w, *event);
  } else {
    w.value(nullptr);
  }
}

std::string to_json_text(const EffectsResponse& response) {
  StructWriter w;
  w.begin_object().field("effects").begin_array();
  for (const core::ActiveEffect& effect : response.effects) {
    write_flat(w, effect);
  }
  w.end_array().field("needs");
  if (response.needs) {
    write_flat(w, *response.needs);
  } else {
    w.value(nullptr);
  }
  write_event(w, "event", response.event);
  write_event(w, "background_event", response.background_event);
  write_event(w, "cycle_event", response.cycle_event);
  w.field("as_of")
      .value(core::format_rfc3339(response.as_of))
      .field("changes_at")
      .value(response.changes_at ? std::optional(core::format_rfc3339(*response.changes_at))
                                 : std::nullopt);
  if (response.activity) {
    write(w.field("activity"), *response.activity);
  }
  w.end_object();
  return std::move(w).text();
}

void keep_earlier(std::optional<core::Timestamp>& at, std::optional<core::Timestamp> other) {
  if (other && (!at || *other < *at)) {
    at = other;
  }
}

asio::awaitable<std::expected<EffectsResponse, AppError>>
effects_of(AppState state, core::Uuid session_id, core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session = co_await resolve_text_session(state, session_id, user_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!session) {
    co_return std::unexpected(session.error());
  }
  const core::Uuid instance_id = session->instance_id;
  const core::Timestamp now = core::utc_now();
  auto effects = co_await pipeline::handlers::load_effects(state.pool, session_id, std::nullopt);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!effects) {
    co_return std::unexpected(AppError::sqlx(effects.error()));
  }
  std::optional<chat::NeedsRating> rating;
  if (state.model_config->pde_enabled()) {
    const auto latest = co_await chat::latest_needs(state.pool, instance_id, std::nullopt);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!latest) {
      co_return std::unexpected(AppError::sqlx(latest.error()));
    }
    rating = *latest;
  }
  // A BYOC instance has no genome, and so no traits, no habits and no cycle here.
  const auto persona = co_await store::repo::persona::load_companion(state.pool, instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!persona) {
    co_return std::unexpected(AppError::sqlx(persona.error()));
  }
  const core::PersonaTraits traits =
      *persona ? prompt::persona_traits(**persona) : core::PersonaTraits{};
  const core::Habits habits = *persona ? prompt::persona_habits(**persona) : core::Habits{};
  const auto period = traits.cycle_health();
  const auto current =
      co_await store::repo::events::current(state.pool, instance_id, std::nullopt, now, period);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!current) {
    co_return std::unexpected(AppError::sqlx(current.error()));
  }
  const auto date = co_await store::repo::activity::unsettled_for_instance(state.pool, instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!date) {
    co_return std::unexpected(AppError::sqlx(date.error()));
  }

  EffectsResponse out;
  out.effects = std::move(*effects);
  out.as_of = now;
  if (rating) {
    // Whole milliseconds, as chrono's `num_milliseconds` gives them.
    const std::int64_t ms = (now - rating->rated_at).num_microseconds().value_or(0) / 1000;
    const double hours = static_cast<double>(ms) / MS_PER_HOUR;
    out.needs = core::carried(rating->needs, hours, habits);
    if (const auto change = core::next_change(rating->needs, hours, habits)) {
      const auto after = static_cast<std::int64_t>(std::round(*change * MS_PER_HOUR));
      keep_earlier(out.changes_at, rating->rated_at + core::Duration::microseconds(after * 1000));
    }
  }
  if (current->foreground) {
    out.event = EventView::of(*current->foreground, traits);
    keep_earlier(out.changes_at, current->foreground->ends_at);
  }
  if (current->background) {
    out.background_event = EventView::of(*current->background, traits);
    keep_earlier(out.changes_at, current->background->ends_at);
  }
  if (current->cycle) {
    out.cycle_event = EventView::from_cycle(*current->cycle);
    keep_earlier(out.changes_at, current->cycle->ends_at);
  }
  if (period) {
    keep_earlier(out.changes_at, core::next_period_start(current->cycle_rows, now));
  }
  if (*date) {
    out.activity = ActivityView::from_record(**date, now);
  }
  co_return out;
}

asio::awaitable<http::Response> get_effects(AppState state, http::Request request) {
  const auto session_id = http::path_uuid(request, "session_id");
  if (!session_id) {
    co_return http::rejection_response(session_id.error());
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = *request.user;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto response = co_await effects_of(state, *session_id, user_id);
  if (!response) {
    co_return into_response(response.error());
  }
  co_return http::json_response(200, to_json_text(*response));
}

} // namespace

void session_effects(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::get, "/v2/comp/session/{session_id}/effects",
      [state](http::Request request) { return get_effects(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
