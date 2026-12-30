// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `PersonaRepo` (`persona.rs`): persona genomes and instances. The functions that take
// the pool run their statement on a connection acquired from it, on the pool's execution context.

#include "eros/core/persona.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace eros::store::repo::persona {

// What `upsert_genome` did: the genome's id, and whether its row is new.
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

// `PROMPT_ITEMS_PER_KIND`: at most this many of an instance's own names per list reach the
// prompt, newest first.
inline constexpr std::int64_t PROMPT_ITEMS_PER_KIND = 20;

// `PersonaRepo::upsert_genome`: the genome named `genome.name` gets `genome`'s system prompt,
// tip personality and art metadata in place, keeping its id; without one a new row is inserted.
// `genome.id` is not read. The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<UpsertedGenome, Error>>
upsert_genome(Connection& connection, const core::PersonaGenome& genome);

// `get_genome_gate`: none for an unknown genome.
boost::asio::awaitable<std::expected<std::optional<GenomeGate>, Error>>
get_genome_gate(Pool pool, core::Uuid genome_id);

// `load_instance_gate`: none for an archived instance or an unknown id.
boost::asio::awaitable<std::expected<std::optional<InstanceGate>, Error>>
load_instance_gate(Pool pool, core::Uuid instance_id);

// `load_companion`: an active genome instance joined to its genome, with the genome's presets and
// the instance's own items merged by `core::merge_items`. None for a BYOC instance, an archived one
// or an unknown id.
boost::asio::awaitable<std::expected<std::optional<core::CompanionPersona>, Error>>
load_companion(Pool pool, core::Uuid instance_id);

// `load_byoc_instance`: none for a genome instance, an archived one or an unknown id.
boost::asio::awaitable<std::expected<std::optional<ByocInstance>, Error>>
load_byoc_instance(Pool pool, core::Uuid instance_id);

// `find_active_instance`: the id of the owner's active instance of the genome, if any.
boost::asio::awaitable<std::expected<std::optional<core::Uuid>, Error>>
find_active_instance(Pool pool, core::Uuid genome_id, core::Uuid owner_uid);

// `ensure_active_instance`: the pair's instance, created or set back to active.
boost::asio::awaitable<std::expected<core::Uuid, Error>>
ensure_active_instance(Pool pool, core::Uuid genome_id, core::Uuid owner_uid);

} // namespace eros::store::repo::persona
