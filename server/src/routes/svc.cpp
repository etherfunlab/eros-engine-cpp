// SPDX-License-Identifier: MIT
#include "routes/svc.hpp"

#include "byok.hpp"
#include "http/extract.hpp"
#include "http/query.hpp"
#include "http/response.hpp"

#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/erasure.hpp"
#include "eros/store/repo/human_fact.hpp"
#include "eros/store/repo/human_insight.hpp"
#include "eros/store/repo/memory.hpp"
#include "eros/store/repo/row_deletion.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace repo = store::repo;
using core::json::StructWriter;
using Head = boost::beast::http::request_header<>;

constexpr std::int64_t DEFAULT_LIMIT = 500;
constexpr std::int64_t MAX_LIMIT = 1000;

std::expected<void, AppError> admit(const AppState& state, const Head& head) {
  return admit_with(head, state.config->keys(config::Gate::InsightsExport), EXPORT_SECRET_HEADER,
                    "insights export");
}

std::expected<void, AppError> admit_facts(const AppState& state, const Head& head) {
  return admit_with(head, state.config->keys(config::Gate::FactsExport), FACTS_SECRET_HEADER,
                    "facts export");
}

// Either read secret, each under its own header. When neither admits, the error is the facts
// tree's.
std::expected<void, AppError> admit_either_read(const AppState& state, const Head& head) {
  if (auto admitted = admit(state, head)) {
    return admitted;
  }
  return admit_facts(state, head);
}

// `ChangesQuery` and its like: the keyset position a page starts after, and its size. The names
// differ only in the second, `after_user` or `after_id`.
struct PageQuery {
  std::optional<core::Timestamp> since;
  std::optional<core::Uuid> after;
  std::optional<std::int64_t> limit;
};
struct Page {
  core::Timestamp since;
  core::Uuid after;
  std::int64_t limit;
};

// The page asked for: from the Unix epoch and the nil UUID, `limit` 500 clamped to 1..=1000.
std::expected<Page, AppError> page_of(const http::Request& request, std::string_view after) {
  auto query = http::read_query(request, http::query_field("since", &PageQuery::since),
                                http::query_field(after, &PageQuery::after),
                                http::query_field("limit", &PageQuery::limit));
  if (!query) {
    return std::unexpected(AppError::bad_request(std::move(query.error().body)));
  }
  return Page{
      .since = query->since.value_or(core::Timestamp{}),
      .after = query->after.value_or(core::Uuid::nil()),
      .limit = std::clamp(query->limit.value_or(DEFAULT_LIMIT), std::int64_t{1}, MAX_LIMIT),
  };
}

// The names of a feed: its rows, and the two columns of its keyset, which are the fields of a row
// and of `next` alike.
struct Feed {
  std::string_view rows;
  std::string_view at;
  std::string_view id;
};

// `{"<rows>": [..], "next": ..}`: `next` is the last row's position when the page is full. `row`
// writes a row's fields, `position` gives its instant and id.
template <class Row, class WriteRow, class Position>
http::Response page_response(const Feed& feed, const std::vector<Row>& rows, std::int64_t limit,
                             WriteRow write_row, Position position) {
  StructWriter w;
  w.begin_object().field(feed.rows).begin_array();
  for (const Row& row : rows) {
    w.begin_object();
    write_row(w, row);
    w.end_object();
  }
  w.end_array().field("next");
  if (std::ssize(rows) == limit) {
    const auto [at, id] = position(rows.back());
    w.begin_object()
        .field(feed.at)
        .value(core::format_rfc3339(at))
        .field(feed.id)
        .value(id.to_string())
        .end_object();
  } else {
    w.value(nullptr);
  }
  w.end_object();
  return http::json_response(200, std::move(w).text());
}

void write_list(StructWriter& w, std::string_view field, const std::vector<std::string>& items) {
  w.field(field).begin_array();
  for (const std::string& item : items) {
    w.value(item);
  }
  w.end_array();
}

// `InsightExportRow`: every profile column but `kinks`, `ideology` and `mental_health`, which this
// export never carries.
void write_insight(StructWriter& w, const repo::human_insight::HumanInsightsRow& r) {
  w.field("user_id")
      .value(r.user_id.to_string())
      .field("occupation")
      .value(r.occupation)
      .field("mbti_guess")
      .value(r.mbti_guess)
      .field("love_values")
      .value(r.love_values)
      .field("emotional_needs")
      .value(r.emotional_needs)
      .field("life_rhythm")
      .value(r.life_rhythm);
  write_list(w, "interests", r.interests);
  write_list(w, "personality_traits", r.personality_traits);
  write_list(w, "deal_breakers", r.deal_breakers);
  w.field("education")
      .value(r.education)
      .field("education_level")
      .value(r.education_level)
      .field("education_status")
      .value(r.education_status)
      .field("family")
      .value(r.family)
      .field("relationship_history")
      .value(r.relationship_history)
      .field("social_pattern")
      .value(r.social_pattern)
      .field("future_plans")
      .value(r.future_plans)
      .field("finance_status")
      .value(r.finance_status)
      .field("updated_at")
      .value(core::format_rfc3339(r.updated_at));
}

// `MemoryExportRow`.
void write_memory(StructWriter& w, const repo::memory::ProfileMemoryChange& r) {
  w.field("id")
      .value(r.id.to_string())
      .field("user_id")
      .value(r.user_id.to_string())
      .field("content")
      .value(r.content)
      .field("category")
      .value(r.category)
      .field("metadata")
      .value(r.metadata)
      .field("created_at")
      .value(core::format_rfc3339(r.created_at));
}

// `FactExportRow`.
void write_fact(StructWriter& w, const repo::human_fact::HumanFactRow& r) {
  w.field("id")
      .value(r.id.to_string())
      .field("user_id")
      .value(r.user_id.to_string())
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
      .value(repo::human_fact::as_str(r.recurrence()))
      .field("first_seen_at")
      .value(core::format_rfc3339(r.first_seen_at))
      .field("last_seen_at")
      .value(core::format_rfc3339(r.last_seen_at));
}

asio::awaitable<http::Response> insights_changes(AppState state, http::Request request) {
  // Admission is told before what is wrong with the query.
  if (const auto admitted = admit(state, request.head); !admitted) {
    co_return into_response(admitted.error());
  }
  const auto page = page_of(request, "after_user");
  if (!page) {
    co_return into_response(page.error());
  }
  const auto rows =
      co_await repo::human_insight::list_changes(state.pool, page->since, page->after, page->limit);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  co_return page_response({.rows = "profiles", .at = "updated_at", .id = "user_id"}, *rows,
                          page->limit, write_insight,
                          [](const auto& r) { return std::pair(r.updated_at, r.user_id); });
}

asio::awaitable<http::Response> memories_changes(AppState state, http::Request request) {
  if (const auto admitted = admit(state, request.head); !admitted) {
    co_return into_response(admitted.error());
  }
  const auto page = page_of(request, "after_id");
  if (!page) {
    co_return into_response(page.error());
  }
  const auto rows = co_await repo::memory::list_profile_changes(state.pool, page->since,
                                                                page->after, page->limit);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  co_return page_response({.rows = "memories", .at = "created_at", .id = "id"}, *rows, page->limit,
                          write_memory,
                          [](const auto& r) { return std::pair(r.created_at, r.id); });
}

asio::awaitable<http::Response> facts_changes(AppState state, http::Request request) {
  if (const auto admitted = admit_facts(state, request.head); !admitted) {
    co_return into_response(admitted.error());
  }
  const auto page = page_of(request, "after_id");
  if (!page) {
    co_return into_response(page.error());
  }
  const auto rows =
      co_await repo::human_fact::list_changes(state.pool, page->since, page->after, page->limit);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  co_return page_response({.rows = "facts", .at = "last_seen_at", .id = "id"}, *rows, page->limit,
                          write_fact,
                          [](const auto& r) { return std::pair(r.last_seen_at, r.id); });
}

// `insights_deletions` and `facts_deletions`: one stream behind either tree's admission.
asio::awaitable<http::Response> erasures(AppState state, http::Request request,
                                         std::expected<void, AppError> admitted) {
  if (!admitted) {
    co_return into_response(admitted.error());
  }
  const auto page = page_of(request, "after_user");
  if (!page) {
    co_return into_response(page.error());
  }
  const auto rows =
      co_await repo::erasure::list_changes(state.pool, page->since, page->after, page->limit);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  co_return page_response(
      {.rows = "erasures", .at = "erased_at", .id = "user_id"}, *rows, page->limit,
      [](StructWriter& w, const repo::erasure::ErasureRow& r) {
        w.field("user_id")
            .value(r.user_id.to_string())
            .field("erased_at")
            .value(core::format_rfc3339(r.erased_at));
      },
      [](const auto& r) { return std::pair(r.erased_at, r.user_id); });
}

asio::awaitable<http::Response> rows_deletions(AppState state, http::Request request) {
  if (const auto admitted = admit_either_read(state, request.head); !admitted) {
    co_return into_response(admitted.error());
  }
  const auto page = page_of(request, "after_id");
  if (!page) {
    co_return into_response(page.error());
  }
  const auto rows =
      co_await repo::row_deletion::list_changes(state.pool, page->since, page->after, page->limit);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  co_return page_response(
      {.rows = "deletions", .at = "deleted_at", .id = "id"}, *rows, page->limit,
      [](StructWriter& w, const repo::row_deletion::RowDeletion& r) {
        w.field("kind")
            .value(r.kind)
            .field("id")
            .value(r.id.to_string())
            .field("deleted_at")
            .value(core::format_rfc3339(r.deleted_at));
      },
      [](const auto& r) { return std::pair(r.deleted_at, r.id); });
}

// How many rows of each table, the tables in byte order.
void write_counts(StructWriter& w, std::string_view field,
                  const std::map<std::string_view, std::int64_t>& counts) {
  w.field(field).begin_object();
  for (const auto& [table, count] : counts) {
    w.field(table).value(count);
  }
  w.end_object();
}

asio::awaitable<http::Response> erase_user(AppState state, http::Request request) {
  if (const auto admitted = admit_with(request.head, state.config->keys(config::Gate::UserErase),
                                       ERASE_SECRET_HEADER, "user erase");
      !admitted) {
    co_return into_response(admitted.error());
  }
  const auto user_id = http::path_uuid(request, "user_id");
  if (!user_id) {
    co_return into_response(AppError::bad_request(user_id.error().body));
  }
  const auto report = co_await repo::erasure::erase_user(state.pool, *user_id);
  if (!report) {
    co_return into_response(AppError::sqlx(report.error()));
  }
  StructWriter w;
  w.begin_object()
      .field("user_id")
      .value(user_id->to_string())
      .field("erased_at")
      .value(core::format_rfc3339(report->erased_at));
  write_counts(w, "deleted", report->deleted);
  write_counts(w, "blanked", report->blanked);
  w.end_object();
  co_return http::json_response(200, std::move(w).text());
}

} // namespace

std::expected<void, AppError> admit_with(const Head& head, std::span<const std::string_view> keys,
                                         std::string_view header, std::string_view what) {
  if (keys.empty()) {
    return std::unexpected(AppError::forbidden(std::format("{} is not enabled", what)));
  }
  const auto found = head.find(header);
  std::string_view sent;
  if (found != head.end()) {
    sent = found->value();
  }
  if (!byok::admitted_key(keys, sent)) {
    return std::unexpected(AppError::forbidden(std::format("{} secret missing or wrong", what)));
  }
  return {};
}

void svc(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  const bool insights = !state.config->keys(config::Gate::InsightsExport).empty();
  const bool facts = !state.config->keys(config::Gate::FactsExport).empty();
  if (insights) {
    router.add(verb::get, "/svc/v1/insights/changes", [state](http::Request request) {
      return insights_changes(state, std::move(request));
    });
    router.add(verb::get, "/svc/v1/memories/changes", [state](http::Request request) {
      return memories_changes(state, std::move(request));
    });
    router.add(verb::get, "/svc/v1/insights/deletions", [state](http::Request request) {
      auto admitted = admit(state, request.head);
      return erasures(state, std::move(request), std::move(admitted));
    });
  }
  if (facts) {
    router.add(verb::get, "/svc/v1/facts/changes",
               [state](http::Request request) { return facts_changes(state, std::move(request)); });
    router.add(verb::get, "/svc/v1/facts/deletions", [state](http::Request request) {
      auto admitted = admit_facts(state, request.head);
      return erasures(state, std::move(request), std::move(admitted));
    });
  }
  if (!state.config->keys(config::Gate::UserErase).empty()) {
    router.add(verb::post, "/svc/v1/users/{user_id}/erase",
               [state](http::Request request) { return erase_user(state, std::move(request)); });
  }
  if (insights || facts) {
    router.add(verb::get, "/svc/v1/rows/deletions", [state](http::Request request) {
      return rows_deletions(state, std::move(request));
    });
  }
}

} // namespace eros::server::routes
