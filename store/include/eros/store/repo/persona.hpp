// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `PersonaRepo` (`persona.rs`): persona genomes and instances.

#include "eros/core/persona.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>

namespace eros::store::repo::persona {

// What `upsert_genome` did: the genome's id, and whether its row is new.
struct UpsertedGenome {
  core::Uuid id;
  bool created = false;

  bool operator==(const UpsertedGenome&) const = default;
};

// `PersonaRepo::upsert_genome`: the genome named `genome.name` gets `genome`'s system prompt,
// tip personality and art metadata in place, keeping its id; without one a new row is inserted.
// `genome.id` is not read. The connection must outlive the returned operation.
boost::asio::awaitable<std::expected<UpsertedGenome, Error>>
upsert_genome(Connection& connection, const core::PersonaGenome& genome);

} // namespace eros::store::repo::persona
