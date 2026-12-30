// SPDX-License-Identifier: MIT
#include "routes/insight.hpp"

#include "cancelled.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/response.hpp"
#include "routes/owned.hpp"
#include "routes/router.hpp"

#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/user_insight.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
using core::json::StructWriter;

void write_list(StructWriter& w, std::string_view name, const std::vector<std::string>& items) {
  w.field(name).begin_array();
  for (const std::string& item : items) {
    w.value(item);
  }
  w.end_array();
}

// `CharacterInsightResponse` and `UserInsightResponse`, which hold the same fields: nulls and empty
// lists without a row.
template <class Row>
std::string insight_text(const core::Uuid& instance_id, const std::optional<Row>& stored) {
  const Row row = stored.value_or(Row{});
  StructWriter w;
  w.begin_object()
      .field("instance_id")
      .value(instance_id.to_string())
      .field("location")
      .value(row.location)
      .field("occupation")
      .value(row.occupation)
      .field("current_situation")
      .value(row.current_situation)
      .field("desires")
      .value(row.desires)
      .field("vulnerabilities")
      .value(row.vulnerabilities)
      .field("habits")
      .value(row.habits)
      .field("personal_values")
      .value(row.personal_values);
  write_list(w, "likes", row.likes);
  write_list(w, "dislikes", row.dislikes);
  write_list(w, "relationships", row.relationships);
  w.field("updated_at");
  if (stored) {
    w.value(core::format_rfc3339(stored->updated_at));
  } else {
    w.value(nullptr);
  }
  w.end_object();
  return std::move(w).text();
}

template <class Row>
using Load = asio::awaitable<std::expected<std::optional<Row>, store::Error>> (*)(store::Pool,
                                                                                  core::Uuid);

// `get_character_insight` and `get_user_insight`.
template <class Row>
asio::awaitable<http::Response> get_insight(AppState state, http::Request request, Load<Row> load) {
  const auto instance_id = http::path_uuid(request, "instance_id");
  if (!instance_id) {
    co_return http::rejection_response(instance_id.error());
  }
  const auto owned = co_await require_owned_instance(state, *instance_id, caller_of(request));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!owned) {
    co_return into_response(owned.error());
  }
  const auto row = co_await load(state.pool, *instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!row) {
    co_return into_response(AppError::sqlx(row.error()));
  }
  co_return http::json_response(200, insight_text(*instance_id, *row));
}

} // namespace

void insight(http::Router& router, const AppState& state) {
  namespace repo = store::repo;
  using boost::beast::http::verb;
  router.add(
      verb::get, "/v2/comp/instance/{instance_id}/insight/character",
      [state](http::Request request) {
        return get_insight<repo::character_insight::CharacterInsightsRow>(
            state, std::move(request), repo::character_insight::load);
      },
      authenticated(state));
  router.add(
      verb::get, "/v2/comp/instance/{instance_id}/insight/user",
      [state](http::Request request) {
        return get_insight<repo::user_insight::UserInsightsRow>(state, std::move(request),
                                                                repo::user_insight::load);
      },
      authenticated(state));
}

} // namespace eros::server::routes
