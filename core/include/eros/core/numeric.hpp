// SPDX-License-Identifier: MIT
#pragma once

#include <cmath>
#include <concepts>
#include <limits>

namespace eros::core {

// Rust's `f64 as` an integer: NaN is 0, a value beyond the range saturates, anything else
// truncates toward zero.
template <std::integral I> I saturating_cast(double value) {
  if (std::isnan(value)) {
    return 0;
  }
  // 2^digits is the first value above the range, and exact in a double for every width.
  const double above = std::ldexp(1.0, std::numeric_limits<I>::digits);
  const auto below = static_cast<double>(std::numeric_limits<I>::min());
  if (value <= below) {
    return std::numeric_limits<I>::min();
  }
  if (value >= above) {
    return std::numeric_limits<I>::max();
  }
  return static_cast<I>(value);
}

} // namespace eros::core
