// SPDX-License-Identifier: MIT
#include "eros/store/repo/persona.hpp"

#include "eros/core/persona.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <expected>
#include <optional>
#include <utility>

namespace eros::store::repo::persona {

namespace {

namespace asio = boost::asio;

asio::awaitable<std::expected<UpsertedGenome, Error>> upsert(Connection* connection,
                                                             core::PersonaGenome genome) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await asio::this_coro::executor;
  auto existing =
      co_await query_scalar<core::Uuid>("SELECT id FROM engine.persona_genomes WHERE name = $1")
          .bind(genome.name)
          .fetch_optional(*connection);
  if (!existing) {
    co_return std::unexpected(std::move(existing.error()));
  }
  if (*existing) {
    const core::Uuid id = **existing;
    auto updated = co_await query("UPDATE engine.persona_genomes SET system_prompt = $2, "
                                  "tip_personality = $3, art_metadata = $4 WHERE id = $1")
                       .bind(id)
                       .bind(genome.system_prompt)
                       .bind(genome.tip_personality)
                       .bind(genome.art_metadata)
                       .execute(*connection);
    if (!updated) {
      co_return std::unexpected(std::move(updated.error()));
    }
    co_return UpsertedGenome{.id = id, .created = false};
  }
  auto inserted = co_await query_scalar<core::Uuid>(
                      "INSERT INTO engine.persona_genomes (name, system_prompt, tip_personality, "
                      "art_metadata) VALUES ($1, $2, $3, $4) RETURNING id")
                      .bind(genome.name)
                      .bind(genome.system_prompt)
                      .bind(genome.tip_personality)
                      .bind(genome.art_metadata)
                      .fetch_one(*connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  co_return UpsertedGenome{.id = *inserted, .created = true};
}

} // namespace

asio::awaitable<std::expected<UpsertedGenome, Error>>
upsert_genome(Connection& connection, const core::PersonaGenome& genome) {
  return upsert(&connection, genome);
}

} // namespace eros::store::repo::persona
