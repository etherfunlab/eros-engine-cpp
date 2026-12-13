// SPDX-License-Identifier: MIT
#pragma once

#include <cmath>
#include <concepts>
#include <limits>
#include <type_traits>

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

// Rust's `wrapping_add`: the sum modulo 2^N. Rust's release build wraps where `+` overflows; the
// same sum on a signed C++ integer is undefined, so a sum that a caller's value can overflow goes
// through here.
template <std::signed_integral I> constexpr I wrapping_add(I lhs, I rhs) {
  using Unsigned = std::make_unsigned_t<I>;
  return static_cast<I>(
      static_cast<Unsigned>(static_cast<Unsigned>(lhs) + static_cast<Unsigned>(rhs)));
}

} // namespace eros::core
