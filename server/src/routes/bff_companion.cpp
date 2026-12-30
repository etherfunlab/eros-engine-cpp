// SPDX-License-Identifier: MIT
#include "routes/bff_companion.hpp"

#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/query.hpp"
#include "http/response.hpp"
#include "routes/receipts.hpp"
#include "routes/router.hpp"
#include "routes/views.hpp"

#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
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
using core::json::JsonReader;
using core::json::StructWriter;

HistoryMarks marks_of(chat::ChatMessageSlim& m, PageReceipts& receipts) {
  HistoryMarks marks;
  marks.take(receipts, m.id);
  marks.image = m.image;
  if (m.reply_to_message_id) {
    marks.reply_to_message_id = core::Uuid::parse(*m.reply_to_message_id);
  }
  marks.user_message_id = m.user_message_id;
  if (m.action) {
    marks.action = UserActionView::from_metadata_action(std::move(*m.action));
  }
  marks.reaction = reaction_view(std::move(m.reaction), m.reacted_at);
  if (m.proactive) {
    marks.occasion = GreetingOccasion_from_name(*m.proactive);
  }
  marks.speaker_session_id = m.speaker_session_id;
  return marks;
}

// `BffHistoryEntry`.
void write_entry(StructWriter& w, chat::ChatMessageSlim m, PageReceipts& receipts) {
  w.begin_object()
      .field("id")
      .value(m.id.to_string())
      .field("client_msg_id")
      .value(m.client_msg_id)
      .field("role")
      .value(m.role)
      .field("content")
      .value(m.content)
      .field("sent_at")
      .value(core::format_rfc3339(m.sent_at));
  if (m.read_at) {
    w.field("read_at").value(core::format_rfc3339(*m.read_at));
  }
  if (m.channel) {
    w.field("channel").value(*m.channel);
  }
  write_fields(w, marks_of(m, receipts));
  w.end_object();
}

// The entries of one page.
struct Page {
  std::vector<chat::ChatMessageSlim> rows;
  PageReceipts receipts;
};

// `group` as in `page_receipts`.
asio::awaitable<std::expected<Page, AppError>>
page_of(store::Pool pool, std::vector<chat::ChatMessageSlim> rows, bool group) {
  std::vector<core::Uuid> ids;
  ids.reserve(rows.size());
  for (const chat::ChatMessageSlim& row : rows) {
    ids.push_back(row.id);
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto receipts = co_await page_receipts(std::move(pool), std::move(ids), group);
  if (!receipts) {
    co_return std::unexpected(std::move(receipts.error()));
  }
  co_return Page{.rows = std::move(rows), .receipts = std::move(*receipts)};
}

void write_entries(StructWriter& w, Page page) {
  w.begin_array();
  for (chat::ChatMessageSlim& row : page.rows) {
    write_entry(w, std::move(row), page.receipts);
  }
  w.end_array();
}

struct BffHistoryQuery {
  std::optional<std::int64_t> limit;
  std::optional<std::int64_t> offset;
  std::optional<core::Uuid> before;
  std::optional<core::Uuid> after;
  std::optional<core::Uuid> around;
};

// The page `query` asks for: by its one cursor, or by offset. `NotFound` for a cursor that is no
// row of the session.
asio::awaitable<std::expected<std::vector<chat::ChatMessageSlim>, AppError>>
read_page(store::Pool pool, core::Uuid session_id, BffHistoryQuery query) {
  const std::int64_t limit = std::clamp<std::int64_t>(query.limit.value_or(50), 1, 50);
  const int cursors =
      int{query.before.has_value()} + int{query.after.has_value()} + int{query.around.has_value()};
  if (cursors > 1) {
    co_return std::unexpected(AppError::bad_request("at most one of before / after / around"));
  }
  if (cursors == 0) {
    const std::int64_t offset = std::max<std::int64_t>(query.offset.value_or(0), 0);
    auto rows = co_await chat::history_slim(std::move(pool), session_id, limit, offset);
    if (!rows) {
      co_return std::unexpected(AppError::sqlx(rows.error()));
    }
    co_return std::move(*rows);
  }
  std::expected<std::optional<std::vector<chat::ChatMessageSlim>>, store::Error> rows;
  if (query.before) {
    rows = co_await chat::history_slim_before(std::move(pool), session_id, *query.before, limit);
  } else if (query.after) {
    rows = co_await chat::history_slim_after(std::move(pool), session_id, *query.after, limit);
  } else if (query.around) {
    rows = co_await chat::history_slim_around(std::move(pool), session_id, *query.around, limit);
  }
  if (!rows) {
    co_return std::unexpected(AppError::sqlx(rows.error()));
  }
  if (!*rows) {
    co_return std::unexpected(AppError::not_found("no such message"));
  }
  co_return std::move(**rows);
}

// `GET /bff/v1/comp/chat/{session_id}/history`.
asio::awaitable<http::Response> bff_get_history(AppState state, http::Request request) {
  const auto session_id = http::path_uuid(request, "session_id");
  if (!session_id) {
    co_return http::rejection_response(session_id.error());
  }
  const auto query = http::read_query(request, http::query_field("limit", &BffHistoryQuery::limit),
                                      http::query_field("offset", &BffHistoryQuery::offset),
                                      http::query_field("before", &BffHistoryQuery::before),
                                      http::query_field("after", &BffHistoryQuery::after),
                                      http::query_field("around", &BffHistoryQuery::around));
  if (!query) {
    co_return http::rejection_response(query.error());
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const auto session = co_await require_session_for_user(state, *session_id, *request.user);
  if (!session) {
    co_return into_response(session.error());
  }
  auto rows = co_await read_page(state.pool, *session_id, *query);
  if (!rows) {
    co_return into_response(rows.error());
  }
  const std::size_t total = rows->size();
  auto page = co_await page_of(state.pool, std::move(*rows), session->channel == "group");
  if (!page) {
    co_return into_response(page.error());
  }
  StructWriter w;
  w.begin_object().field("session_id").value(session_id->to_string()).field("messages");
  write_entries(w, std::move(*page));
  w.field("total").value(total).end_object();
  co_return http::json_response(200, std::move(w).text());
}

// `POST /bff/v1/comp/chat/start`.
asio::awaitable<http::Response> bff_start_chat(AppState state, http::Request request) {
  auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(std::move(body.error()));
  }
  auto req = http::decode_json(*body, &read_bff_start_request);
  if (!req) {
    co_return http::rejection_response(std::move(req.error()));
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = *request.user;
  const auto resolved = co_await resolve_or_create_session(state, user_id, std::move(req->start));
  if (!resolved) {
    co_return into_response(resolved.error());
  }
  Page history;
  if (!resolved->is_new) {
    const std::int64_t limit = std::clamp<std::int64_t>(req->history_limit.value_or(50), 1, 50);
    auto rows = co_await chat::history_slim(state.pool, resolved->session_id, limit, 0);
    if (!rows) {
      co_return into_response(AppError::sqlx(rows.error()));
    }
    // A start resolves 1:1 sessions only.
    auto page = co_await page_of(state.pool, std::move(*rows), false);
    if (!page) {
      co_return into_response(page.error());
    }
    history = std::move(*page);
  }
  StructWriter w;
  w.begin_object()
      .field("session_id")
      .value(resolved->session_id.to_string())
      .field("instance_id")
      .value(resolved->instance_id.to_string())
      .field("persona_name")
      .value(resolved->persona_name)
      .field("is_new")
      .value(resolved->is_new)
      .field("history");
  write_entries(w, std::move(history));
  w.end_object();
  co_return http::json_response(200, std::move(w).text());
}

} // namespace

BffStartRequest read_bff_start_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 6> kFields{
      "instance_id", "genome_id", "is_demo", "history_limit", "channel", "force_new",
  };
  // As in `StartChatRequest`, the two ids are `Option`s without `#[serde(default)]`.
  static constexpr std::array kDefaults{false, false, true, true, true, true};
  BffStartRequest out;
  dto::read_struct(reader, "struct BffStartRequest", kFields, kDefaults, false, [&](std::size_t i) {
    switch (i) {
    case 0:
      out.start.instance_id = dto::optional(reader, core::json::read_uuid);
      break;
    case 1:
      out.start.genome_id = dto::optional(reader, core::json::read_uuid);
      break;
    case 2:
      out.start.is_demo = dto::read_optional_bool(reader);
      break;
    case 3:
      out.history_limit = dto::optional(reader, [](JsonReader& r) { return r.read_i64(); });
      break;
    case 4:
      out.start.channel = dto::read_optional_string(reader);
      break;
    default:
      out.start.force_new = dto::read_optional_bool(reader);
      break;
    }
  });
  return out;
}

void bff_companion(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::get, "/bff/v1/comp/chat/{session_id}/history",
      [state](http::Request request) { return bff_get_history(state, std::move(request)); },
      authenticated(state));
  router.add(
      boost::beast::http::verb::post, "/bff/v1/comp/chat/start",
      [state](http::Request request) { return bff_start_chat(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
