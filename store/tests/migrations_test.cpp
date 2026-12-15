// SPDX-License-Identifier: MIT
#include "eros/store/migrations.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace eros::store;

namespace {

std::string hex(std::span<const std::uint8_t> bytes) {
  static constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out;
  for (const std::uint8_t byte : bytes) {
    out.push_back(kDigits[byte >> 4U]);
    out.push_back(kDigits[byte & 0x0FU]);
  }
  return out;
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

const Migration& by_version(std::span<const Migration> all, std::int64_t version) {
  const auto it = std::ranges::find(all, version, &Migration::version);
  REQUIRE(it != all.end());
  return *it;
}

} // namespace

TEST_CASE("migrations::embedded_metadata") {
  const std::span<const Migration> all = embedded_migrations();

  std::vector<std::int64_t> expected(22);
  std::iota(expected.begin() + 1, expected.end(), 78);
  expected.front() = 0;
  std::vector<std::int64_t> versions;
  for (const Migration& migration : all) {
    versions.push_back(migration.version);
  }
  REQUIRE(versions == expected);

  CHECK(by_version(all, 0).description == "baseline");
  CHECK(by_version(all, 78).description == "chat images events event");
  CHECK(by_version(all, 98).description == "llm generations served model");

  // `shasum -a 384 carried/crates/eros-engine-store/migrations/0000_baseline.sql`
  CHECK(hex(by_version(all, 0).checksum) ==
        "36dee22457e174da8003b5efe9730bd877745eef9334d275eb8ae40662863d9d"
        "02880c73185e5f672a5da8f589f141c2");

  for (const Migration& migration : all) {
    CHECK_FALSE(migration.no_tx);
  }

  const std::filesystem::path dir =
      std::filesystem::path(EROS_SOURCE_DIR) / "carried/crates/eros-engine-store/migrations";
  std::map<std::int64_t, std::string> files;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    const std::string name = entry.path().filename().string();
    files[std::stoll(name.substr(0, name.find('_')))] = read_file(entry.path());
  }
  REQUIRE(files.size() == all.size());
  for (const Migration& migration : all) {
    INFO("version " << migration.version);
    CHECK(std::string(migration.sql) == files.at(migration.version));
  }
}
