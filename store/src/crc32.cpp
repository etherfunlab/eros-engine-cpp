// SPDX-License-Identifier: MIT
#include "crc32.hpp"

#include <array>
#include <cstdint>
#include <string_view>

namespace eros::store::detail {

namespace {

// The reflected polynomial 0x04C11DB7.
constexpr std::uint32_t POLYNOMIAL = 0xEDB88320U;

constexpr std::array<std::uint32_t, 256> make_table() {
  std::array<std::uint32_t, 256> table{};
  for (std::uint32_t i = 0; i < table.size(); ++i) {
    std::uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc & 1U) != 0 ? (crc >> 1U) ^ POLYNOMIAL : crc >> 1U;
    }
    table.at(i) = crc;
  }
  return table;
}

constexpr std::array<std::uint32_t, 256> TABLE = make_table();

} // namespace

std::uint32_t crc32_iso_hdlc(std::string_view bytes) {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (const char c : bytes) {
    crc = TABLE.at((crc ^ static_cast<std::uint8_t>(c)) & 0xFFU) ^ (crc >> 8U);
  }
  return crc ^ 0xFFFFFFFFU;
}

} // namespace eros::store::detail
