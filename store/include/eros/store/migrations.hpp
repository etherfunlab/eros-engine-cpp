// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace eros::store {

// A migration as `sqlx::migrate!` derives it from its file in eros-engine-store/migrations.
struct Migration {
  std::int64_t version;
  std::string description;
  std::string_view sql;
  // SHA-384 of the file's bytes.
  std::array<std::uint8_t, 48> checksum;
  // The file starts with `-- no-transaction`.
  bool no_tx;
};

// Every embedded migration, sorted by version.
std::span<const Migration> embedded_migrations();

} // namespace eros::store
