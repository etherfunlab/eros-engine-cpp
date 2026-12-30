// SPDX-License-Identifier: MIT
#include "routes/genomes.hpp"

#include "byoc.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/response.hpp"
#include "routes/svc.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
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
namespace persona = store::repo::persona;
using core::json::JsonReader;

// `CreateGenomeRequest` and `UpdateGenomeRequest` (`deny_unknown_fields`); an update has no `id`.
struct GenomeRequest {
  std::optional<core::Uuid> id;
  core::Value card;
};

GenomeRequest read_create_genome_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"id", "card"};
  static constexpr std::array kDefaults{false, false};
  std::optional<core::Uuid> id;
  std::optional<core::Value> card;
  dto::read_struct(reader, "struct CreateGenomeRequest", kFields, kDefaults, true,
                   [&](std::size_t i) {
                     if (i == 0) {
                       id = dto::optional(reader, core::json::read_uuid);
                     } else {
                       card = reader.read_value();
                     }
                   });
  if (!card) {
    reader.missing_field("card");
  }
  return GenomeRequest{.id = id, .card = std::move(*card)};
}

GenomeRequest read_update_genome_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 1> kFields{"card"};
  static constexpr std::array kDefaults{false};
  std::optional<core::Value> card;
  dto::read_struct(reader, "struct UpdateGenomeRequest", kFields, kDefaults, true,
                   [&](std::size_t /*i*/) { card = reader.read_value(); });
  if (!card) {
    reader.missing_field("card");
  }
  return GenomeRequest{.id = std::nullopt, .card = std::move(*card)};
}

std::expected<void, AppError> admit_genomes(const AppState& state,
                                            const boost::beast::http::request_header<>& head) {
  return admit_with(head, state.config->keys(config::Gate::GenomeWrite), GENOME_SECRET_HEADER,
                    "genome write");
}

// `Json<T>`, whatever refuses the body answered with one fixed text, as serde's own quotes the
// input.
std::expected<GenomeRequest, AppError>
decoded(const std::expected<std::string, http::Rejection>& body,
        GenomeRequest (*read)(JsonReader&)) {
  if (body) {
    if (auto req = http::decode_json(*body, read)) {
      return std::move(*req);
    }
  }
  return std::unexpected(
      AppError::bad_request("body must be a JSON object of the documented fields"));
}

// `contains_nul`: whether any string in `v`, a key included, holds U+0000, which Postgres refuses.
// `v` is no deeper than the reader's recursion limit. NOLINTNEXTLINE(misc-no-recursion)
bool contains_nul(const core::Value& v) {
  if (const auto* text = v.get_ptr<const std::string*>()) {
    return text->contains('\0');
  }
  if (const auto* items = v.get_ptr<const core::Value::array_t*>()) {
    return std::ranges::any_of(*items, contains_nul);
  }
  if (const auto* members = v.get_ptr<const core::Value::object_t*>()) {
    // NOLINTNEXTLINE(misc-no-recursion)
    return std::ranges::any_of(*members, [](const auto& member) {
      return member.first.contains('\0') || contains_nul(member.second);
    });
  }
  return false;
}

// `checked_card`: the size is that of the card written again, not of the request.
std::expected<persona::NewGenome, AppError> checked_card(const core::Value& card) {
  const std::string text = core::json::value_text(card);
  if (text.size() > server::byoc::MAX_PLAINTEXT_LEN) {
    return std::unexpected(AppError::bad_request("card exceeds 64 KiB"));
  }
  auto parsed = server::byoc::parse_card_v1(text);
  if (!parsed) {
    return std::unexpected(AppError::bad_request(std::string{parsed.error()}));
  }
  if (contains_nul(card)) {
    return std::unexpected(AppError::bad_request("card contains a NUL character"));
  }
  return persona::NewGenome{
      .name = std::move(parsed->name),
      .system_prompt = std::move(parsed->system_prompt),
      .tip_personality = std::move(parsed->tip_personality),
      .art_metadata = std::move(parsed->art_metadata),
  };
}

asio::awaitable<http::Response> create_genome(AppState state, http::Request request) {
  // The body is read before admission, and what is wrong with it is told after.
  const auto body = co_await http::json_body(request);
  if (const auto admitted = admit_genomes(state, request.head); !admitted) {
    co_return into_response(admitted.error());
  }
  const auto req = decoded(body, &read_create_genome_request);
  if (!req) {
    co_return into_response(req.error());
  }
  auto card = checked_card(req->card);
  if (!card) {
    co_return into_response(card.error());
  }
  const auto genome = co_await persona::create_genome(state.pool, req->id, std::move(*card));
  if (!genome) {
    co_return into_response(AppError::sqlx(genome.error()));
  }
  core::json::StructWriter out;
  out.begin_object().field("id").value(genome->id.to_string()).end_object();
  co_return http::json_response(genome->created ? 201 : 200, std::move(out).text());
}

asio::awaitable<http::Response> update_genome(AppState state, http::Request request) {
  const auto id = http::path_uuid(request, "id");
  const auto body = co_await http::json_body(request);
  if (const auto admitted = admit_genomes(state, request.head); !admitted) {
    co_return into_response(admitted.error());
  }
  if (!id) {
    co_return into_response(AppError::bad_request("id must be a uuid"));
  }
  const auto req = decoded(body, &read_update_genome_request);
  if (!req) {
    co_return into_response(req.error());
  }
  auto card = checked_card(req->card);
  if (!card) {
    co_return into_response(card.error());
  }
  const auto updated = co_await persona::update_genome(state.pool, *id, std::move(*card));
  if (!updated) {
    co_return into_response(AppError::sqlx(updated.error()));
  }
  if (!*updated) {
    co_return into_response(AppError::not_found("genome"));
  }
  co_return http::empty_response(204);
}

} // namespace

void genomes(http::Router& router, const AppState& state) {
  using boost::beast::http::verb;
  if (state.config->keys(config::Gate::GenomeWrite).empty()) {
    return;
  }
  router.add(verb::post, "/svc/v1/genomes",
             [state](http::Request request) { return create_genome(state, std::move(request)); });
  router.add(verb::put, "/svc/v1/genomes/{id}",
             [state](http::Request request) { return update_genome(state, std::move(request)); });
}

} // namespace eros::server::routes
