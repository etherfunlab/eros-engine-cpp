// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/uuid.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>

namespace eros::server {

// `Uuid::new_v4()`: 122 bits from the system's random source.
inline core::Uuid new_v4() {
  std::random_device source;
  std::array<std::uint8_t, 16> bytes{};
  for (std::size_t i = 0; i < bytes.size(); i += 4) {
    const std::uint32_t word = source();
    for (std::size_t j = 0; j < 4; ++j) {
      bytes.at(i + j) = static_cast<std::uint8_t>(word >> (8U * j));
    }
  }
  bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0FU) | 0x40U);
  bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3FU) | 0x80U);
  return core::Uuid::from_bytes(bytes);
}

} // namespace eros::server
