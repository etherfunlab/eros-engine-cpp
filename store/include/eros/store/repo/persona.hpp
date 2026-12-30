// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `PersonaRepo` (`persona.rs`): persona genomes and instances. The functions that take
// the pool run their statement on a connection acquired from it, on the pool's execution context.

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

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace eros::store::repo::persona {

// What `upsert_genome` or `create_genome` did: the genome's id, and whether its row is new.
struct UpsertedGenome {
  core::Uuid id;
  bool created = false;

  bool operator==(const UpsertedGenome&) const = default;
};

// `GenomeGate`: the genome's name, for the chat-start path.
struct GenomeGate {
  std::string name;

  bool operator==(const GenomeGate&) const = default;
};

std::expected<GenomeGate, Error> from_row(const Row& row, std::type_identity<GenomeGate> type);

// `InstanceGate`: an active instance's owner, and its genome's id and name, which a BYOC instance
// has none of.
struct InstanceGate {
  core::Uuid instance_id;
  std::optional<core::Uuid> genome_id;
  core::Uuid owner_uid;
  std::optional<std::string> genome_name;

  bool operator==(const InstanceGate&) const = default;
};

std::expected<InstanceGate, Error> from_row(const Row& row, std::type_identity<InstanceGate> type);

// `ByocInstance`: an active BYOC instance, the key that opens its card, and its own item rows.
struct ByocInstance {
  core::Uuid instance_id;
  core::Uuid owner_uid;
  std::vector<std::uint8_t> key;
  std::vector<core::PersonaItem> items;

  bool operator==(const ByocInstance&) const = default;
};

// `InstanceItemRow`: one row of `engine.persona_instance_items`.
struct InstanceItemRow {
  core::Uuid id;
  std::string kind;
  std::string name;
  std::string source;
  std::optional<core::Uuid> user_message_id;
  core::Timestamp created_at;

  bool operator==(const InstanceItemRow&) const = default;
};

std::expected<InstanceItemRow, Error> from_row(const Row& row,
                                               std::type_identity<InstanceItemRow> type);

// `NewGenome`: the four card columns of a genome, as a write takes them.
struct NewGenome {
  std::string name;
  std::string system_prompt;
  std::optional<std::string> tip_personality;
  core::Value art_metadata;
};

// `PROMPT_ITEMS_PER_KIND`: at most this many of an instance's own names per list reach the
// prompt, newest first.
inline constexpr std::int64_t PROMPT_ITEMS_PER_KIND = 20;

// `PersonaRepo::upsert_genome`: the genome named `genome.name` gets `genome`'s system prompt,
// tip personality and art metadata in place, keeping its id; without one a new row is inserted.
// `genome.id` is not read. The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<UpsertedGenome, Error>>
upsert_genome(Connection& connection, const core::PersonaGenome& genome);

// `create_genome`: insert a genome, the database making its id when `id` is none. When a genome
// already has `id`, nothing is written and it is not `created`.
boost::asio::awaitable<std::expected<UpsertedGenome, Error>>
create_genome(Pool pool, std::optional<core::Uuid> id, NewGenome card);

// `update_genome`: overwrite a genome's four card columns. False when no genome has `id`.
boost::asio::awaitable<std::expected<bool, Error>> update_genome(Pool pool, core::Uuid id,
                                                                 NewGenome card);

// `get_genome`: none for an unknown genome.
boost::asio::awaitable<std::expected<std::optional<core::PersonaGenome>, Error>>
get_genome(Pool pool, core::Uuid genome_id);

// `get_genome_gate`: none for an unknown genome.
boost::asio::awaitable<std::expected<std::optional<GenomeGate>, Error>>
get_genome_gate(Pool pool, core::Uuid genome_id);

// `load_instance_gate`: none for an archived instance or an unknown id.
boost::asio::awaitable<std::expected<std::optional<InstanceGate>, Error>>
load_instance_gate(Pool pool, core::Uuid instance_id);

// `instance_owner`: the instance's owner, whatever its status.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
instance_owner(Pool pool, core::Uuid instance_id);

// `load_companion`: an active genome instance joined to its genome, with the genome's presets and
// the instance's own items merged by `core::merge_items`. None for a BYOC instance, an archived one
// or an unknown id.
boost::asio::awaitable<std::expected<std::optional<core::CompanionPersona>, Error>>
load_companion(Pool pool, core::Uuid instance_id);

// `load_byoc_instance`: none for a genome instance, an archived one or an unknown id.
boost::asio::awaitable<std::expected<std::optional<ByocInstance>, Error>>
load_byoc_instance(Pool pool, core::Uuid instance_id);

// `create_instance`: a new instance of the genome; a second one of the pair is a database error.
boost::asio::awaitable<std::expected<core::Uuid, Error>>
create_instance(Pool pool, core::Uuid genome_id, core::Uuid owner_uid);

// `find_active_instance`: the id of the owner's active instance of the genome, if any.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
find_active_instance(Pool pool, core::Uuid genome_id, core::Uuid owner_uid);

// `ensure_active_instance`: the pair's instance, created or set back to active.
boost::asio::awaitable<std::expected<core::Uuid, Error>>
ensure_active_instance(Pool pool, core::Uuid genome_id, core::Uuid owner_uid);

// `create_byoc_instance`: the BYOC instance that holds `key`, created for `owner_uid` or, whoever
// owns it, set back to active.
boost::asio::awaitable<std::expected<core::Uuid, Error>>
create_byoc_instance(Pool pool, core::Uuid owner_uid, std::array<std::uint8_t, 32> key);

// `list_items`: the instance's item rows, newest first; the genome's presets are no rows.
boost::asio::awaitable<std::expected<std::vector<InstanceItemRow>, Error>>
list_items(Pool pool, core::Uuid instance_id);

// `insert_item`: a row of source `caller`.
boost::asio::awaitable<std::expected<InstanceItemRow, Error>>
insert_item(Pool pool, core::Uuid instance_id, core::ItemKind kind, std::string name);

// `delete_item`: delete one of the instance's rows. False when the instance has no such row.
boost::asio::awaitable<std::expected<bool, Error>> delete_item(Pool pool, core::Uuid instance_id,
                                                               core::Uuid item_id);

} // namespace eros::store::repo::persona
