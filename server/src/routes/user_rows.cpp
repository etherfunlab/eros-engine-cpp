// SPDX-License-Identifier: MIT
#include "routes/user_rows.hpp"

#include "cancelled.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/query.hpp"
#include "http/response.hpp"
#include "routes/owned.hpp"
#include "routes/router.hpp"

#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/human_fact.hpp"
#include "eros/store/repo/memory.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace human_fact = store::repo::human_fact;
namespace memory = store::repo::memory;
using core::json::StructWriter;

constexpr std::int64_t DEFAULT_LIMIT = 100;
constexpr std::int64_t MAX_LIMIT = 500;

using Cursor = std::pair<core::Timestamp, core::Uuid>;

struct OwnedRowsQuery {
  std::optional<std::int64_t> limit;
  std::optional<core::Timestamp> before;
  std::optional<core::Uuid> before_id;
};

// Whose rows a list shows, and which page of them.
struct OwnedPage {
  core::Uuid user_id;
  std::int64_t limit = 0;
  std::optional<Cursor> before;
};

// The page asked for, or the first refusal: of the path, the query, the user, the cursor.
std::expected<OwnedPage, http::Response> owned_page(const http::Request& request) {
  const auto user_id = http::path_uuid(request, "user_id");
  if (!user_id) {
    return std::unexpected(http::rejection_response(user_id.error()));
  }
  const auto query = http::read_query(request, http::query_field("limit", &OwnedRowsQuery::limit),
                                      http::query_field("before", &OwnedRowsQuery::before),
                                      http::query_field("before_id", &OwnedRowsQuery::before_id));
  if (!query) {
    return std::unexpected(http::rejection_response(query.error()));
  }
  if (const auto own = owner_only(*user_id, request); !own) {
    return std::unexpected(into_response(own.error()));
  }
  if (query->before.has_value() != query->before_id.has_value()) {
    return std::unexpected(
        into_response(AppError::bad_request("before and before_id come together")));
  }
  OwnedPage page{
      .user_id = *user_id,
      .limit = std::clamp<std::int64_t>(query->limit.value_or(DEFAULT_LIMIT), 1, MAX_LIMIT),
      .before = std::nullopt,
  };
  if (query->before && query->before_id) {
    page.before = Cursor{*query->before, *query->before_id};
  }
  return page;
}

// The names of a list: its rows, and the two halves of its cursor.
struct List {
  std::string_view rows;
  std::string_view at;
  std::string_view id;
};

// `{"<rows>": [..], "next": ..}`: `next` is the last row's `position` when the page is full.
template <class Row, class Position>
http::Response page_response(const List& list, const std::vector<Row>& rows, std::int64_t limit,
                             void (*write_row)(StructWriter&, const Row&), Position position) {
  StructWriter w;
  w.begin_object().field(list.rows).begin_array();
  for (const Row& row : rows) {
    write_row(w, row);
  }
  w.end_array().field("next");
  if (std::ssize(rows) == limit) {
    const Cursor next = position(rows.back());
    w.begin_object()
        .field(list.at)
        .value(core::format_rfc3339(next.first))
        .field(list.id)
        .value(next.second.to_string())
        .end_object();
  } else {
    w.value(nullptr);
  }
  w.end_object();
  return http::json_response(200, std::move(w).text());
}

// `OwnedFact`.
void write_fact(StructWriter& w, const human_fact::HumanFactRow& r) {
  w.begin_object()
      .field("id")
      .value(r.id.to_string())
      .field("content")
      .value(r.content)
      .field("category")
      .value(r.category)
      .field("domain")
      .value(r.domain)
      .field("evidence_type")
      .value(r.evidence_type)
      .field("temporality")
      .value(r.temporality)
      .field("persistence")
      .value(r.persistence)
      .field("confidence")
      .value(r.confidence)
      .field("occurrences")
      .value(r.occurrences)
      .field("session_count")
      .value(r.session_count)
      .field("recurrence")
      .value(human_fact::as_str(r.recurrence()))
      .field("first_seen_at")
      .value(core::format_rfc3339(r.first_seen_at))
      .field("last_seen_at")
      .value(core::format_rfc3339(r.last_seen_at))
      .field("group_id")
      .value(r.group_id.to_string())
      .end_object();
}

// `OwnedFactGroup`.
void write_group(StructWriter& w, const human_fact::FactGroup& g) {
  w.begin_object()
      .field("group_id")
      .value(g.group_id.to_string())
      .field("content")
      .value(g.facts.front().content)
      .field("roleplay")
      .value(g.roleplay())
      .field("occurrences")
      .value(g.occurrences())
      .field("session_count")
      .value(g.session_count())
      .field("recurrence")
      .value(human_fact::as_str(g.recurrence()))
      .field("first_seen_at")
      .value(core::format_rfc3339(g.first_seen_at()))
      .field("last_seen_at")
      .value(core::format_rfc3339(g.last_seen_at()))
      .field("facts")
      .begin_array();
  for (const human_fact::HumanFactRow& fact : g.facts) {
    write_fact(w, fact);
  }
  w.end_array().end_object();
}

// `OwnedMemory`.
void write_memory(StructWriter& w, const memory::ProfileMemoryChange& r) {
  w.begin_object()
      .field("id")
      .value(r.id.to_string())
      .field("content")
      .value(r.content)
      .field("category")
      .value(r.category)
      .field("metadata")
      .value(r.metadata)
      .field("created_at")
      .value(core::format_rfc3339(r.created_at))
      .end_object();
}

// `GET /v2/comp/user/{user_id}/facts`.
asio::awaitable<http::Response> list_facts(AppState state, http::Request request) {
  auto page = owned_page(request);
  if (!page) {
    co_return std::move(page.error());
  }
  const auto rows =
      co_await human_fact::list_owned(state.pool, page->user_id, page->before, page->limit);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  co_return page_response(
      {.rows = "facts", .at = "first_seen_at", .id = "id"}, *rows, page->limit, write_fact,
      [](const human_fact::HumanFactRow& r) { return Cursor{r.first_seen_at, r.id}; });
}

// `GET /v2/comp/user/{user_id}/fact-groups`.
asio::awaitable<http::Response> list_fact_groups(AppState state, http::Request request) {
  auto page = owned_page(request);
  if (!page) {
    co_return std::move(page.error());
  }
  const auto groups =
      co_await human_fact::list_groups_owned(state.pool, page->user_id, page->before, page->limit);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!groups) {
    co_return into_response(AppError::sqlx(groups.error()));
  }
  co_return page_response({.rows = "groups", .at = "first_seen_at", .id = "group_id"}, *groups,
                          page->limit, write_group, [](const human_fact::FactGroup& g) {
                            return Cursor{g.first_seen_at(), g.group_id};
                          });
}

// `GET /v2/comp/user/{user_id}/memories`.
asio::awaitable<http::Response> list_memories(AppState state, http::Request request) {
  auto page = owned_page(request);
  if (!page) {
    co_return std::move(page.error());
  }
  const auto rows =
      co_await memory::list_profile_owned(state.pool, page->user_id, page->before, page->limit);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  co_return page_response(
      {.rows = "memories", .at = "created_at", .id = "id"}, *rows, page->limit, write_memory,
      [](const memory::ProfileMemoryChange& r) { return Cursor{r.created_at, r.id}; });
}

// What the three deletions differ in: the second id of the path, what removes the row, and what a
// row that is not there is called.
struct Deletion {
  std::string_view path;
  std::string_view id;
  asio::awaitable<std::expected<bool, store::Error>> (*remove)(store::Pool, core::Uuid, core::Uuid);
  std::string_view missing;
};

// `DELETE /v2/comp/user/{user_id}/<rows>/{id}`.
asio::awaitable<http::Response> delete_row(AppState state, http::Request request,
                                           Deletion deletion) {
  const auto ids = http::path_uuids(request, "user_id", deletion.id);
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  const auto [user_id, row_id] = *ids;
  if (const auto own = owner_only(user_id, request); !own) {
    co_return into_response(own.error());
  }
  const auto deleted = co_await deletion.remove(state.pool, user_id, row_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!deleted) {
    co_return into_response(AppError::sqlx(deleted.error()));
  }
  if (!*deleted) {
    co_return into_response(AppError::not_found(std::string{deletion.missing}));
  }
  co_return http::empty_response(204);
}

} // namespace

void user_rows(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  const auto list = [&](std::string_view path, auto handler) {
    router.add(
        verb::get, path,
        [state, handler](http::Request request) { return handler(state, std::move(request)); },
        authenticated(state));
  };
  const auto remove = [&](Deletion deletion) {
    router.add(
        verb::delete_, deletion.path,
        [state, deletion](http::Request request) {
          return delete_row(state, std::move(request), deletion);
        },
        authenticated(state));
  };
  list("/v2/comp/user/{user_id}/facts", list_facts);
  list("/v2/comp/user/{user_id}/fact-groups", list_fact_groups);
  list("/v2/comp/user/{user_id}/memories", list_memories);
  remove({
      .path = "/v2/comp/user/{user_id}/facts/{fact_id}",
      .id = "fact_id",
      .remove = human_fact::delete_owned,
      .missing = "fact not found",
  });
  remove({
      .path = "/v2/comp/user/{user_id}/fact-groups/{group_id}",
      .id = "group_id",
      .remove = human_fact::delete_group_owned,
      .missing = "fact group not found",
  });
  remove({
      .path = "/v2/comp/user/{user_id}/memories/{memory_id}",
      .id = "memory_id",
      .remove = memory::delete_profile_owned,
      .missing = "memory not found",
  });
}

} // namespace eros::server::routes
