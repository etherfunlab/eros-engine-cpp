// SPDX-License-Identifier: MIT
#include "routes/bff_affinity.hpp"

#include "cancelled.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/query.hpp"
#include "http/response.hpp"
#include "pipeline/activity.hpp"
#include "routes/companion.hpp"
#include "routes/owned.hpp"
#include "routes/router.hpp"
#include "routes/views.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/base64.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace affinity = store::repo::affinity;
namespace life_choices = store::repo::life_choices;
using core::json::JsonReader;
using core::json::StructWriter;
using std::chrono::steady_clock;

constexpr std::uint64_t LONG_POLL_DEFAULT_WAIT_MS = 10'000;
constexpr std::uint64_t LONG_POLL_MAX_WAIT_MS = 25'000;
constexpr steady_clock::duration LONG_POLL_TICK = std::chrono::milliseconds(250);

constexpr std::int64_t LIST_DEFAULT_LIMIT = 50;
constexpr std::int64_t LIST_MAX_LIMIT = 200;

// `AffinityDeltasDto`: unlike `core::AffinityDeltas`, an axis that is missing is zero.
core::AffinityDeltas read_deltas(JsonReader& reader) {
  static constexpr std::array<std::string_view, 6> kFields{
      "warmth", "trust", "intrigue", "intimacy", "patience", "tension",
  };
  static constexpr std::array kDefaults{true, true, true, true, true, true};
  std::array<double, kFields.size()> axes{};
  dto::read_struct(reader, "struct AffinityDeltasDto", kFields, kDefaults, false,
                   [&](std::size_t i) { axes.at(i) = reader.read_f64(); });
  const auto [warmth, trust, intrigue, intimacy, patience, tension] = axes;
  return core::AffinityDeltas{
      .warmth = warmth,
      .trust = trust,
      .intrigue = intrigue,
      .intimacy = intimacy,
      .patience = patience,
      .tension = tension,
  };
}

// `BondChemistryDeltas`.
affinity::LineDeltas read_line_deltas(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"bond", "chemistry"};
  static constexpr std::array kDefaults{false, false};
  std::optional<double> bond;
  std::optional<double> chemistry;
  dto::read_struct(reader, "struct BondChemistryDeltas", kFields, kDefaults, false,
                   [&](std::size_t i) { (i == 0 ? bond : chemistry) = reader.read_f64(); });
  if (!bond) {
    reader.missing_field("bond");
  }
  if (!chemistry) {
    reader.missing_field("chemistry");
  }
  return affinity::LineDeltas{.bond = *bond, .chemistry = *chemistry};
}

// `LabelTransitionDto`.
core::LabelTransition read_transition(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"from", "to"};
  static constexpr std::array kDefaults{false, false};
  std::optional<std::string> from;
  std::optional<std::string> to;
  dto::read_struct(reader, "struct LabelTransitionDto", kFields, kDefaults, false,
                   [&](std::size_t i) { (i == 0 ? from : to) = reader.read_string(); });
  if (!from) {
    reader.missing_field("from");
  }
  if (!to) {
    reader.missing_field("to");
  }
  return core::LabelTransition{.from = std::move(*from), .to = std::move(*to)};
}

// `TurnLabelChangesDto`.
core::TurnLabelChanges read_label_changes(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"bond", "chemistry"};
  static constexpr std::array kDefaults{true, true};
  core::TurnLabelChanges out;
  dto::read_struct(reader, "struct TurnLabelChangesDto", kFields, kDefaults, false,
                   [&](std::size_t i) {
                     (i == 0 ? out.bond : out.chemistry) = dto::optional(reader, read_transition);
                   });
  return out;
}

// `serde_json::from_value::<T>(stored?).ok()`.
template <class T>
std::optional<T> from_stored(const std::optional<core::Value>& stored, T (*read)(JsonReader&)) {
  if (!stored) {
    return std::nullopt;
  }
  auto value = core::json::read_content(core::json::value_text(*stored), read);
  return value ? std::optional(std::move(*value)) : std::nullopt;
}

// `LifeChoiceDto`.
void write_choice(StructWriter& w, const life_choices::LifeChoiceRecord& choice) {
  w.begin_object()
      .field("id")
      .value(choice.id.to_string())
      .field("kind")
      .value(choice.kind)
      .field("options")
      .begin_array()
      .value("accept")
      .value("decline")
      .end_array()
      .field("asked_at")
      .value(core::format_rfc3339(choice.asked_at))
      .field("expires_at")
      .value(core::format_rfc3339(choice.expires_at()));
  if (choice.message_id) {
    w.field("message_id").value(choice.message_id->to_string());
  }
  w.end_object();
}

// `BffAffinityDelta`.
void write_event(StructWriter& w, const affinity::AffinityEventRow& row,
                 const core::AffinityDeltas& effective,
                 const std::optional<life_choices::LifeChoiceRecord>& choice) {
  w.begin_object()
      .field("event_id")
      .value(row.id.to_string())
      .field("event_type")
      .value(row.event_type);
  write(w.field("effective_deltas"), effective);
  if (const auto lines = from_stored(row.effective_line_deltas, read_line_deltas)) {
    write(w.field("effective_deltas_computed"), *lines);
  }
  if (const auto changes = from_stored(row.label_changes, read_label_changes)) {
    write(w.field("label_changes"), *changes);
  }
  if (row.state_after) {
    w.field("state_after").value(*row.state_after);
  }
  if (row.user_message_id) {
    w.field("user_message_id").value(row.user_message_id->to_string());
  }
  if (choice) {
    write_choice(w.field("life_choice"), *choice);
  }
  w.field("created_at").value(core::format_rfc3339(row.created_at)).end_object();
}

struct DeltaQuery {
  std::optional<core::Uuid> after;
  std::optional<std::uint64_t> wait;
};

// `GET /bff/v1/comp/affinity/{session_id}/event`. With `after`, the answer is held while the latest
// event is still that one or there is none, `wait` milliseconds at most, and then is what there is.
asio::awaitable<http::Response> bff_get_affinity_delta(AppState state, http::Request request) {
  const auto session_id = http::path_uuid(request, "session_id");
  if (!session_id) {
    co_return http::rejection_response(session_id.error());
  }
  const auto query = http::read_query(request, http::query_field("after", &DeltaQuery::after),
                                      http::query_field("wait", &DeltaQuery::wait));
  if (!query) {
    co_return http::rejection_response(query.error());
  }
  const auto session = co_await require_session_for_user(state, *session_id, caller_of(request));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!session) {
    co_return into_response(session.error());
  }
  // A date's turns are written on its parent's affinity.
  const auto turn = co_await pipeline::activity::turn_session(state.pool, *session_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!turn) {
    co_return into_response(AppError::sqlx(turn.error()));
  }

  auto row = co_await affinity::latest_turn_event(state.pool, turn->relationship);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (query->after) {
    const steady_clock::time_point deadline =
        steady_clock::now() +
        std::chrono::milliseconds(
            std::min(query->wait.value_or(LONG_POLL_DEFAULT_WAIT_MS), LONG_POLL_MAX_WAIT_MS));
    asio::steady_timer timer(co_await asio::this_coro::executor);
    while (row && (!*row || (*row)->id == *query->after)) {
      const auto now = steady_clock::now();
      if (now >= deadline) {
        break;
      }
      // No connection is held here. The client's leaving ends the wait with an exception.
      timer.expires_at(std::min(now + LONG_POLL_TICK, deadline));
      co_await timer.async_wait(asio::use_awaitable);
      row = co_await affinity::latest_turn_event(state.pool, turn->relationship);
      throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    }
  }
  if (!row) {
    co_return into_response(AppError::sqlx(row.error()));
  }

  // No event for a row without readable deltas: none are made up.
  const auto effective = *row ? from_stored((*row)->effective_deltas, read_deltas) : std::nullopt;
  StructWriter w;
  w.begin_object().field("session_id").value(session_id->to_string()).field("event");
  if (effective) {
    // Read after the hold, by the session asked for: a choice is put seconds after its turn's
    // event.
    const auto choice = co_await life_choices::pending(state.pool, *session_id, core::utc_now());
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!choice) {
      co_return into_response(AppError::sqlx(choice.error()));
    }
    write_event(w, **row, *effective, *choice);
  } else {
    w.value(nullptr);
  }
  w.end_object();
  co_return http::json_response(200, std::move(w).text());
}

// The affinity as of now.
void write_current(StructWriter& w, core::Affinity a, const core::AffinityTuning& tuning) {
  a.apply_time_decay();
  a.refresh_endpoints(tuning);
  write_affinity_snapshot(w, a);
}

// `GET /bff/v1/comp/affinity/{session_id}`.
asio::awaitable<http::Response> bff_get_affinity_value(AppState state, http::Request request) {
  const auto session_id = http::path_uuid(request, "session_id");
  if (!session_id) {
    co_return http::rejection_response(session_id.error());
  }
  const auto session = co_await require_session_for_user(state, *session_id, caller_of(request));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!session) {
    co_return into_response(session.error());
  }
  const auto loaded = co_await affinity::load(state.pool, *session_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!loaded) {
    co_return into_response(AppError::sqlx(loaded.error()));
  }
  StructWriter w;
  w.begin_object().field("session_id").value(session_id->to_string()).field("affinity");
  if (*loaded) {
    write_current(w, **loaded, state.config->affinity_tuning);
  } else {
    w.value(nullptr);
  }
  w.end_object();
  co_return http::json_response(200, std::move(w).text());
}

using Cursor = std::pair<core::Timestamp, core::Uuid>;

// `encode_cursor`.
std::string encode_cursor(const Cursor& cursor) {
  return core::base64::encode(
      std::format("{}|{}", to_rfc3339(cursor.first), cursor.second.to_string()),
      core::base64::URL_SAFE_NO_PAD);
}

// `decode_cursor`. Bytes that are no UTF-8 are refused with the rest: neither part reads them.
std::expected<Cursor, AppError> decode_cursor(std::string_view raw) {
  const auto text = core::base64::decode(raw, core::base64::URL_SAFE_NO_PAD);
  const std::size_t bar = text ? text->find('|') : std::string::npos;
  if (bar != std::string::npos) {
    const auto updated_at = core::parse_rfc3339_strict(std::string_view{*text}.substr(0, bar));
    const auto session_id = core::Uuid::parse(std::string_view{*text}.substr(bar + 1));
    if (updated_at && session_id) {
      return Cursor{*updated_at, *session_id};
    }
  }
  return std::unexpected(AppError::bad_request("malformed cursor"));
}

struct ListQuery {
  std::optional<std::int64_t> limit;
  std::optional<std::string> cursor;
};

// `GET /bff/v1/comp/affinities/{user_id}`.
asio::awaitable<http::Response> bff_list_affinities(AppState state, http::Request request) {
  const auto user_id = http::path_uuid(request, "user_id");
  if (!user_id) {
    co_return http::rejection_response(user_id.error());
  }
  const auto query = http::read_query(request, http::query_field("limit", &ListQuery::limit),
                                      http::query_field("cursor", &ListQuery::cursor));
  if (!query) {
    co_return http::rejection_response(query.error());
  }
  if (const auto own = owner_only(*user_id, request); !own) {
    co_return into_response(own.error());
  }
  const std::int64_t limit =
      std::clamp<std::int64_t>(query->limit.value_or(LIST_DEFAULT_LIMIT), 1, LIST_MAX_LIMIT);
  std::optional<Cursor> after;
  if (query->cursor) {
    const auto cursor = decode_cursor(*query->cursor);
    if (!cursor) {
      co_return into_response(cursor.error());
    }
    after = *cursor;
  }
  // One row past the page tells a full page from the last one.
  auto rows = co_await affinity::list_for_user(state.pool, *user_id, after, limit + 1);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  std::optional<std::string> next_cursor;
  if (std::ssize(*rows) > limit) {
    rows->erase(rows->begin() + limit, rows->end());
    // The stored instant, which the pages are ordered by.
    const core::Affinity& last = rows->back().affinity;
    next_cursor = encode_cursor({last.updated_at, last.session_id});
  }
  StructWriter w;
  w.begin_object().field("user_id").value(user_id->to_string()).field("items").begin_array();
  for (const affinity::UserAffinity& r : *rows) {
    w.begin_object()
        .field("session_id")
        .value(r.affinity.session_id.to_string())
        .field("genome_id")
        .value(r.genome_id.transform(&core::Uuid::to_string))
        .field("instance_id")
        .value(r.affinity.instance_id.to_string());
    write_current(w.field("affinity"), r.affinity, state.config->affinity_tuning);
    w.end_object();
  }
  w.end_array().field("next_cursor").value(next_cursor).end_object();
  co_return http::json_response(200, std::move(w).text());
}

} // namespace

void bff_affinity(http::Router& router, const AppState& state) {
  const auto get = [&](std::string_view path, auto handler) {
    router.add(
        boost::beast::http::verb::get, path,
        [state, handler](http::Request request) { return handler(state, std::move(request)); },
        authenticated(state));
  };
  get("/bff/v1/comp/affinity/{session_id}/event", bff_get_affinity_delta);
  get("/bff/v1/comp/affinity/{session_id}", bff_get_affinity_value);
  get("/bff/v1/comp/affinities/{user_id}", bff_list_affinities);
}

} // namespace eros::server::routes
