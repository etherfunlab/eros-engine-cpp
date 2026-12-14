// SPDX-License-Identifier: MIT
#pragma once

// The list of floats a sweep case holds: an element is a JSON number (read as a double and cast to
// `float`) or `{"bits": u32}` (`f32::from_bits`, for the values a decimal cannot name: `-0.0`, NaN,
// the infinities, subnormals). The Rust side is `floats_of` in
// `tools/llm-golden/src/ops/voyage.rs`.

#include "eros/core/json.hpp"

#include <bit>
#include <cstdint>
#include <vector>

namespace eros::llm::testing {

inline float float_of(const core::Value& x) {
  if (x.is_object()) {
    return std::bit_cast<float>(x.at("bits").get<std::uint32_t>());
  }
  return static_cast<float>(x.get<double>());
}

inline std::vector<float> floats_of(const core::Value& input) {
  std::vector<float> floats;
  for (const core::Value& x : input) {
    floats.push_back(float_of(x));
  }
  return floats;
}

} // namespace eros::llm::testing
