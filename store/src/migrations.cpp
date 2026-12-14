// SPDX-License-Identifier: MIT
#include "eros/store/migrations.hpp"

#include "migrations_internal.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace eros::store {

namespace {

std::vector<Migration> build() {
  std::vector<Migration> migrations;
  for (const detail::EmbeddedFile& file : detail::embedded_files()) {
    Migration migration{
        .version = file.version,
        .description = file.description,
        .sql = std::string_view(reinterpret_cast<const char*>(file.sql), file.size),
        .checksum = {},
        .no_tx = file.no_tx,
    };
    unsigned int length = 0;
    if (EVP_Digest(file.sql, file.size, migration.checksum.data(), &length, EVP_sha384(),
                   nullptr) != 1 ||
        length != migration.checksum.size()) {
      throw std::runtime_error("SHA-384 of a migration failed");
    }
    migrations.push_back(std::move(migration));
  }
  std::ranges::sort(migrations, {}, &Migration::version);
  return migrations;
}

} // namespace

std::span<const Migration> embedded_migrations() {
  static const std::vector<Migration> migrations = build();
  return migrations;
}

} // namespace eros::store
