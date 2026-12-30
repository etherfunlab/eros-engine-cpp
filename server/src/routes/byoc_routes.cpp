// SPDX-License-Identifier: MIT
#include "routes/byoc_routes.hpp"

#include "byoc.hpp"
#include "byok.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/response.hpp"
#include "routes/router.hpp"

#include "eros/core/json_struct_write.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
using Bytes32 = std::array<std::uint8_t, 32>;

// base64url of exactly 32 bytes.
std::optional<Bytes32> decode_32(std::string_view text) {
  const auto bytes = server::byoc::b64_decode(text);
  if (!bytes || bytes->size() != std::tuple_size_v<Bytes32>) {
    return std::nullopt;
  }
  Bytes32 out{};
  std::ranges::transform(*bytes, out.begin(), [](char c) { return static_cast<std::uint8_t>(c); });
  return out;
}

asio::awaitable<http::Response> byoc_init(AppState state, http::Request request) {
  const auto keys = state.config->keys(config::Gate::Byoc);
  const auto secret = server::byoc::admit(keys, request.head);
  if (!secret) {
    co_return into_response(secret.error());
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = *request.user;
  const Bytes32 key = server::byoc::mint_key();
  core::json::StructWriter body;
  body.begin_object()
      .field("key")
      .value(server::byoc::b64_encode(key))
      .field("ticket")
      .value(server::byoc::b64_encode(server::byoc::ticket(*secret, user_id, key)))
      .end_object();
  co_return http::json_response(200, std::move(body).text());
}

asio::awaitable<http::Response> byoc_create(AppState state, http::Request request) {
  const auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  const auto req = http::decode_json(*body, &read_byoc_create_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  const auto keys = state.config->keys(config::Gate::Byoc);
  const auto secret = server::byoc::admit(keys, request.head);
  if (!secret) {
    co_return into_response(secret.error());
  }
  const auto key = decode_32(req->key);
  const auto ticket = decode_32(req->ticket);
  if (!key || !ticket) {
    co_return into_response(byok::pre_error(400, "invalid_payload",
                                            "key and ticket must be base64url of 32 bytes each"));
  }
  // `require_auth` sets the user on every request of the authenticated tree, before the handler.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid user_id = *request.user;
  if (!server::byoc::verify_ticket(*secret, user_id, *key, *ticket)) {
    co_return into_response(
        byok::pre_error(403, "byoc_forbidden", "key was not issued to this user"));
  }
  const auto instance_id =
      co_await store::repo::persona::create_byoc_instance(state.pool, user_id, *key);
  if (!instance_id) {
    co_return into_response(AppError::sqlx(instance_id.error()));
  }
  core::json::StructWriter out;
  out.begin_object().field("instance_id").value(instance_id->to_string()).end_object();
  co_return http::json_response(200, std::move(out).text());
}

} // namespace

ByocCreateRequest read_byoc_create_request(core::json::JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"key", "ticket"};
  static constexpr std::array kDefaults{false, false};
  std::optional<std::string> key;
  std::optional<std::string> ticket;
  dto::read_struct(reader, "struct ByocCreateRequest", kFields, kDefaults, true,
                   [&](std::size_t i) { (i == 0 ? key : ticket) = reader.read_string(); });
  if (!key) {
    reader.missing_field("key");
  }
  if (!ticket) {
    reader.missing_field("ticket");
  }
  return ByocCreateRequest{.key = std::move(*key), .ticket = std::move(*ticket)};
}

void byoc(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  const http::Layers layers = authenticated(state);
  router.add(
      verb::post, "/v2/comp/byoc/init",
      [state](http::Request request) { return byoc_init(state, std::move(request)); }, layers);
  router.add(
      verb::post, "/v2/comp/byoc/create",
      [state](http::Request request) { return byoc_create(state, std::move(request)); }, layers);
}

} // namespace eros::server::routes
