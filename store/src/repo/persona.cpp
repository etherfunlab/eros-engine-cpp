// SPDX-License-Identifier: MIT
#include "eros/store/repo/persona.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::store::repo::persona {

namespace {

namespace asio = boost::asio;

// The `items` column of the instance reads: the instance's own item rows as a JSON array of
// `{kind, name, gifted}`, at most `$2` names per kind, newest first. Needs `pi` in scope.
constexpr std::string_view INSTANCE_ITEMS_SQL =
    "COALESCE(( SELECT json_agg(json_build_object( 'kind', t.kind, 'name', t.name, 'gifted', "
    "t.gifted) ORDER BY t.kind, t.last_at DESC, t.name) FROM ( SELECT kind, name, "
    "bool_or(source = 'gift') AS gifted, max(created_at) AS last_at, row_number() OVER ( "
    "PARTITION BY kind ORDER BY max(created_at) DESC, name) AS rn FROM "
    "engine.persona_instance_items WHERE instance_id = pi.id GROUP BY kind, name ) t WHERE "
    "t.rn <= $2 ), '[]'::json) AS items";

// `load_companion`'s row.
struct Joined {
  core::Uuid instance_id;
  std::optional<core::Uuid> genome_id;
  core::Uuid owner_uid;
  std::string status;
  std::optional<core::Uuid> g_id;
  std::string name;
  std::string system_prompt;
  std::optional<std::string> tip_personality;
  core::Value art_metadata;
  core::Value items;
};

std::expected<Joined, Error> from_row(const Row& row, std::type_identity<Joined> /*type*/) {
  RowReader r{row};
  return r.finish(Joined{
      .instance_id = r.get<core::Uuid>("instance_id"),
      .genome_id = r.get<std::optional<core::Uuid>>("genome_id"),
      .owner_uid = r.get<core::Uuid>("owner_uid"),
      .status = r.get<std::string>("status"),
      .g_id = r.get<std::optional<core::Uuid>>("g_id"),
      .name = r.get<std::string>("name"),
      .system_prompt = r.get<std::string>("system_prompt"),
      .tip_personality = r.get<std::optional<std::string>>("tip_personality"),
      .art_metadata = r.get<core::Value>("art_metadata"),
      .items = r.get<core::Value>("items"),
  });
}

// `load_byoc_instance`'s row.
struct ByocRow {
  core::Uuid instance_id;
  core::Uuid owner_uid;
  std::vector<std::uint8_t> key;
  core::Value items;
};

std::expected<ByocRow, Error> from_row(const Row& row, std::type_identity<ByocRow> /*type*/) {
  RowReader r{row};
  return r.finish(ByocRow{
      .instance_id = r.get<core::Uuid>("instance_id"),
      .owner_uid = r.get<core::Uuid>("owner_uid"),
      .key = r.get<std::vector<std::uint8_t>>("key"),
      .items = r.get<core::Value>("items"),
  });
}

// `serde_json::from_value::<Vec<PersonaItem>>(items).unwrap_or_default()`.
std::vector<core::PersonaItem> items_of(const core::Value& items) {
  try {
    return core::Json(items).get<std::vector<core::PersonaItem>>();
  } catch (const core::Json::exception&) {
    return {};
  }
}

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

std::expected<GenomeGate, Error> from_row(const Row& row, std::type_identity<GenomeGate> /*type*/) {
  RowReader r{row};
  return r.finish(GenomeGate{.name = r.get<std::string>("name")});
}

std::expected<InstanceGate, Error> from_row(const Row& row,
                                            std::type_identity<InstanceGate> /*type*/) {
  RowReader r{row};
  return r.finish(InstanceGate{
      .instance_id = r.get<core::Uuid>("instance_id"),
      .genome_id = r.get<std::optional<core::Uuid>>("genome_id"),
      .owner_uid = r.get<core::Uuid>("owner_uid"),
      .genome_name = r.get<std::optional<std::string>>("genome_name"),
  });
}

asio::awaitable<std::expected<UpsertedGenome, Error>>
upsert_genome(Connection& connection, const core::PersonaGenome& genome) {
  return upsert(&connection, genome);
}

asio::awaitable<std::expected<std::optional<GenomeGate>, Error>>
get_genome_gate(Pool pool, core::Uuid genome_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<GenomeGate>("SELECT name FROM engine.persona_genomes WHERE id = $1")
      .bind(genome_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::optional<InstanceGate>, Error>>
load_instance_gate(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<InstanceGate>(
      "SELECT pi.id        AS instance_id, pi.genome_id AS genome_id, pi.owner_uid AS owner_uid, "
      "pg.name      AS genome_name FROM engine.persona_instances pi LEFT JOIN "
      "engine.persona_genomes pg ON pg.id = pi.genome_id WHERE pi.id = $1 AND pi.status = "
      "'active'")
      .bind(instance_id)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<std::optional<core::CompanionPersona>, Error>>
load_companion(Pool pool, core::Uuid instance_id) {
  std::string sql = "SELECT pi.id          AS instance_id, pi.genome_id   AS genome_id, "
                    "pi.owner_uid   AS owner_uid, pi.status      AS status, pg.id          AS "
                    "g_id, pg.name        AS name, pg.system_prompt    AS system_prompt, "
                    "pg.tip_personality  AS tip_personality, pg.art_metadata     AS "
                    "art_metadata, ";
  sql += INSTANCE_ITEMS_SQL;
  sql += " FROM engine.persona_instances pi JOIN engine.persona_genomes pg ON pg.id = "
         "pi.genome_id WHERE pi.id = $1 AND pi.status = 'active'";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await query_as<Joined>(std::move(sql))
                 .bind(instance_id)
                 .bind(PROMPT_ITEMS_PER_KIND)
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<core::CompanionPersona>{};
  }
  Joined& r = **row;
  std::vector<core::PersonaItem> items = core::merge_items(r.art_metadata, items_of(r.items));
  co_return core::CompanionPersona{
      .instance_id = r.instance_id,
      .genome =
          core::PersonaGenome{
              .id = r.g_id,
              .name = std::move(r.name),
              .system_prompt = std::move(r.system_prompt),
              .tip_personality = std::move(r.tip_personality),
              .art_metadata = std::move(r.art_metadata),
          },
      .instance =
          core::PersonaInstance{
              .id = r.instance_id,
              .genome_id = r.genome_id,
              .owner_uid = r.owner_uid,
              .status = std::move(r.status),
          },
      .items = std::move(items),
  };
}

asio::awaitable<std::expected<std::optional<ByocInstance>, Error>>
load_byoc_instance(Pool pool, core::Uuid instance_id) {
  std::string sql = "SELECT pi.id        AS instance_id, pi.owner_uid AS owner_uid, pi.byoc_key  "
                    "AS key, ";
  sql += INSTANCE_ITEMS_SQL;
  sql += " FROM engine.persona_instances pi WHERE pi.id = $1 AND pi.status = 'active' AND "
         "pi.byoc_key IS NOT NULL";
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await query_as<ByocRow>(std::move(sql))
                 .bind(instance_id)
                 .bind(PROMPT_ITEMS_PER_KIND)
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<ByocInstance>{};
  }
  ByocRow& r = **row;
  co_return ByocInstance{
      .instance_id = r.instance_id,
      .owner_uid = r.owner_uid,
      .key = std::move(r.key),
      .items = items_of(r.items),
  };
}

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
find_active_instance(Pool pool, core::Uuid genome_id, core::Uuid owner_uid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Uuid>(
      "SELECT id FROM engine.persona_instances WHERE genome_id = $1 AND owner_uid = $2 AND "
      "status = 'active'")
      .bind(genome_id)
      .bind(owner_uid)
      .fetch_optional(**connection);
}

asio::awaitable<std::expected<core::Uuid, Error>>
ensure_active_instance(Pool pool, core::Uuid genome_id, core::Uuid owner_uid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.persona_instances (genome_id, owner_uid) VALUES ($1, $2) ON CONFLICT "
      "(genome_id, owner_uid) DO UPDATE SET status = 'active' RETURNING id")
      .bind(genome_id)
      .bind(owner_uid)
      .fetch_one(**connection);
}

} // namespace eros::store::repo::persona
