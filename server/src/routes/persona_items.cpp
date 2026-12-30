// SPDX-License-Identifier: MIT
#include "routes/persona_items.hpp"

#include "byoc.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/response.hpp"
#include "routes/companion_stream.hpp"
#include "routes/owned.hpp"
#include "routes/router.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace persona = store::repo::persona;
using core::json::JsonReader;
using core::json::StructWriter;

// `AddItemRequest`.
struct AddItemRequest {
  core::ItemKind kind = core::ItemKind::Item;
  std::string name;
};

AddItemRequest read_add_item_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"kind", "name"};
  static constexpr std::array kDefaults{false, false};
  static constexpr std::array<std::string_view, 2> kKinds{"item", "clothing"};
  std::optional<core::ItemKind> kind;
  std::optional<std::string> name;
  dto::read_struct(reader, "struct AddItemRequest", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 0) {
      kind = static_cast<core::ItemKind>(reader.read_unit_variant(kKinds));
    } else {
      name = reader.read_string();
    }
  });
  if (!kind) {
    reader.missing_field("kind");
  }
  if (!name) {
    reader.missing_field("name");
  }
  return AddItemRequest{.kind = *kind, .name = std::move(*name)};
}

// `PersonaItemView` of a genome's preset, which has no row.
void write_preset(StructWriter& w, core::ItemKind kind, std::string_view name) {
  w.begin_object()
      .field("id")
      .value(nullptr)
      .field("kind")
      .value(core::as_str(kind))
      .field("name")
      .value(name)
      .field("source")
      .value("preset")
      .field("user_message_id")
      .value(nullptr)
      .field("created_at")
      .value(nullptr)
      .end_object();
}

// `PersonaItemView::from_row(row)`. False, with nothing written, for a kind this build does not
// know.
bool write_row(StructWriter& w, const persona::InstanceItemRow& row) {
  const auto kind = core::ItemKind_parse(row.kind);
  if (!kind) {
    return false;
  }
  w.begin_object()
      .field("id")
      .value(row.id.to_string())
      .field("kind")
      .value(core::as_str(*kind))
      .field("name")
      .value(row.name)
      .field("source")
      .value(row.source == "gift" ? "gift" : "caller")
      .field("user_message_id")
      .value(row.user_message_id.transform(&core::Uuid::to_string))
      .field("created_at")
      .value(core::format_rfc3339(row.created_at))
      .end_object();
  return true;
}

// `GET /v2/comp/instance/{instance_id}/items`.
asio::awaitable<http::Response> list_items(AppState state, http::Request request) {
  const auto instance_id = http::path_uuid(request, "instance_id");
  if (!instance_id) {
    co_return http::rejection_response(instance_id.error());
  }
  const auto loaded = co_await byoc::load_instance(state, *instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!loaded) {
    co_return into_response(loaded.error());
  }
  if (!*loaded) {
    co_return into_response(AppError::not_found("no such instance"));
  }
  if (const auto own = owner_only((*loaded)->owner_uid(), request); !own) {
    co_return into_response(own.error());
  }
  const auto rows = co_await persona::list_items(state.pool, *instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!rows) {
    co_return into_response(AppError::sqlx(rows.error()));
  }
  StructWriter w;
  w.begin_object().field("items").begin_array();
  if (const auto* companion = std::get_if<core::CompanionPersona>(&(*loaded)->value)) {
    for (const auto& [kind, name] : core::preset_items(companion->genome.art_metadata)) {
      write_preset(w, kind, name);
    }
  }
  for (const persona::InstanceItemRow& row : *rows) {
    write_row(w, row);
  }
  w.end_array().end_object();
  co_return http::json_response(200, std::move(w).text());
}

// `POST /v2/comp/instance/{instance_id}/items`.
asio::awaitable<http::Response> add_item(AppState state, http::Request request) {
  const auto instance_id = http::path_uuid(request, "instance_id");
  if (!instance_id) {
    co_return http::rejection_response(instance_id.error());
  }
  auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(std::move(body.error()));
  }
  auto req = http::decode_json(*body, &read_add_item_request);
  if (!req) {
    co_return http::rejection_response(std::move(req.error()));
  }
  const auto owned = co_await require_owned_instance(state, *instance_id, caller_of(request));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!owned) {
    co_return into_response(owned.error());
  }
  auto name = item_name(req->name, "name");
  if (!name) {
    co_return into_response(AppError::unprocessable(std::move(name.error())));
  }
  const auto row =
      co_await persona::insert_item(state.pool, *instance_id, req->kind, std::move(*name));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!row) {
    co_return into_response(AppError::sqlx(row.error()));
  }
  StructWriter w;
  if (!write_row(w, *row)) {
    co_return into_response(AppError::internal("stored item kind unreadable"));
  }
  co_return http::json_response(201, std::move(w).text());
}

// `DELETE /v2/comp/instance/{instance_id}/items/{item_id}`.
asio::awaitable<http::Response> delete_item(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "instance_id", "item_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  const auto [instance_id, item_id] = *ids;
  const auto owned = co_await require_owned_instance(state, instance_id, caller_of(request));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!owned) {
    co_return into_response(owned.error());
  }
  const auto deleted = co_await persona::delete_item(state.pool, instance_id, item_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!deleted) {
    co_return into_response(AppError::sqlx(deleted.error()));
  }
  if (!*deleted) {
    co_return into_response(AppError::not_found("no such item"));
  }
  co_return http::empty_response(204);
}

} // namespace

void persona_items(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  const auto add = [&](verb method, std::string_view path, auto handler) {
    router.add(
        method, path,
        [state, handler](http::Request request) { return handler(state, std::move(request)); },
        authenticated(state));
  };
  add(verb::get, "/v2/comp/instance/{instance_id}/items", list_items);
  add(verb::post, "/v2/comp/instance/{instance_id}/items", add_item);
  add(verb::delete_, "/v2/comp/instance/{instance_id}/items/{item_id}", delete_item);
}

} // namespace eros::server::routes
