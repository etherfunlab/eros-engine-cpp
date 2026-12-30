// SPDX-License-Identifier: MIT
#include "eros/store/repo/persona.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <array>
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

// `get_genome`'s row.
struct GenomeRow {
  core::PersonaGenome genome;
};

std::expected<GenomeRow, Error> from_row(const Row& row, std::type_identity<GenomeRow> /*type*/) {
  RowReader r{row};
  return r.finish(GenomeRow{
      .genome =
          core::PersonaGenome{
              .id = r.get<core::Uuid>("id"),
              .name = r.get<std::string>("name"),
              .system_prompt = r.get<std::string>("system_prompt"),
              .tip_personality = r.get<std::optional<std::string>>("tip_personality"),
              .art_metadata = r.get<core::Value>("art_metadata"),
          },
  });
}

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

std::expected<InstanceItemRow, Error> from_row(const Row& row,
                                               std::type_identity<InstanceItemRow> /*type*/) {
  RowReader r{row};
  return r.finish(InstanceItemRow{
      .id = r.get<core::Uuid>("id"),
      .kind = r.get<std::string>("kind"),
      .name = r.get<std::string>("name"),
      .source = r.get<std::string>("source"),
      .user_message_id = r.get<std::optional<core::Uuid>>("user_message_id"),
      .created_at = r.get<core::Timestamp>("created_at"),
  });
}

asio::awaitable<std::expected<UpsertedGenome, Error>>
upsert_genome(Connection& connection, const core::PersonaGenome& genome) {
  return upsert(&connection, genome);
}

asio::awaitable<std::expected<UpsertedGenome, Error>>
create_genome(Pool pool, std::optional<core::Uuid> id, NewGenome card) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto inserted = co_await query_scalar<core::Uuid>(
                      "INSERT INTO engine.persona_genomes (id, name, system_prompt, "
                      "tip_personality, art_metadata) VALUES (COALESCE($1, gen_random_uuid()), $2, "
                      "$3, $4, $5) ON CONFLICT (id) DO NOTHING RETURNING id")
                      .bind(id)
                      .bind(card.name)
                      .bind(card.system_prompt)
                      .bind(card.tip_personality)
                      .bind(card.art_metadata)
                      .fetch_optional(**connection);
  if (!inserted) {
    co_return std::unexpected(std::move(inserted.error()));
  }
  if (*inserted) {
    co_return UpsertedGenome{.id = **inserted, .created = true};
  }
  if (id) {
    co_return UpsertedGenome{.id = *id, .created = false};
  }
  co_return std::unexpected(Error{.kind = ErrorKind::RowNotFound, .message = {}});
}

asio::awaitable<std::expected<bool, Error>> update_genome(Pool pool, core::Uuid id,
                                                          NewGenome card) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto updated = co_await query("UPDATE engine.persona_genomes SET name = $2, system_prompt = $3, "
                                "tip_personality = $4, art_metadata = $5 WHERE id = $1")
                     .bind(id)
                     .bind(card.name)
                     .bind(card.system_prompt)
                     .bind(card.tip_personality)
                     .bind(card.art_metadata)
                     .execute(**connection);
  if (!updated) {
    co_return std::unexpected(std::move(updated.error()));
  }
  co_return *updated == 1;
}

asio::awaitable<std::expected<std::optional<core::PersonaGenome>, Error>>
get_genome(Pool pool, core::Uuid genome_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto row = co_await query_as<GenomeRow>("SELECT id, name, system_prompt, tip_personality, "
                                          "art_metadata FROM engine.persona_genomes WHERE id = $1")
                 .bind(genome_id)
                 .fetch_optional(**connection);
  if (!row) {
    co_return std::unexpected(std::move(row.error()));
  }
  if (!*row) {
    co_return std::optional<core::PersonaGenome>{};
  }
  co_return std::move((**row).genome);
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

asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
instance_owner(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Uuid>(
      "SELECT owner_uid FROM engine.persona_instances WHERE id = $1")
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

asio::awaitable<std::expected<core::Uuid, Error>> create_instance(Pool pool, core::Uuid genome_id,
                                                                  core::Uuid owner_uid) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.persona_instances (genome_id, owner_uid) VALUES ($1, $2) RETURNING id")
      .bind(genome_id)
      .bind(owner_uid)
      .fetch_one(**connection);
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

asio::awaitable<std::expected<core::Uuid, Error>>
create_byoc_instance(Pool pool, core::Uuid owner_uid, std::array<std::uint8_t, 32> key) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_scalar<core::Uuid>(
      "INSERT INTO engine.persona_instances (owner_uid, byoc_key) VALUES ($1, $2) ON CONFLICT "
      "(byoc_key) WHERE byoc_key IS NOT NULL DO UPDATE SET status = 'active' RETURNING id")
      .bind(owner_uid)
      .bind(std::vector<std::uint8_t>(key.begin(), key.end()))
      .fetch_one(**connection);
}

asio::awaitable<std::expected<std::vector<InstanceItemRow>, Error>>
list_items(Pool pool, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<InstanceItemRow>(
      "SELECT id, kind, name, source, user_message_id, created_at FROM "
      "engine.persona_instance_items WHERE instance_id = $1 ORDER BY created_at DESC, id")
      .bind(instance_id)
      .fetch_all(**connection);
}

asio::awaitable<std::expected<InstanceItemRow, Error>>
insert_item(Pool pool, core::Uuid instance_id, core::ItemKind kind, std::string name) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await query_as<InstanceItemRow>(
      "INSERT INTO engine.persona_instance_items (instance_id, kind, name, source) VALUES ($1, $2, "
      "$3, 'caller') RETURNING id, kind, name, source, user_message_id, created_at")
      .bind(instance_id)
      .bind(core::as_str(kind))
      .bind(name)
      .fetch_one(**connection);
}

asio::awaitable<std::expected<bool, Error>> delete_item(Pool pool, core::Uuid instance_id,
                                                        core::Uuid item_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto deleted =
      co_await query("DELETE FROM engine.persona_instance_items WHERE id = $1 AND instance_id = $2")
          .bind(item_id)
          .bind(instance_id)
          .execute(**connection);
  if (!deleted) {
    co_return std::unexpected(std::move(deleted.error()));
  }
  co_return *deleted == 1;
}

} // namespace eros::store::repo::persona
