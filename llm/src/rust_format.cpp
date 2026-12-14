// SPDX-License-Identifier: MIT
#include "rust_format.hpp"

#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace eros::llm::detail {

namespace {

// The shortest-digits layout `f64_display` and `f32_display` share, for `T` a `float` or a
// `double`.
template <class T> std::string shortest_display(T x) {
  if (std::isnan(x)) {
    return "NaN";
  }
  std::string text = std::signbit(x) ? "-" : "";
  x = std::fabs(x);
  if (std::isinf(x)) {
    return text + "inf";
  }
  if (x == T{0}) {
    return text + "0";
  }

  // The shortest digits in scientific form (`d.ddde+XX`), read as `0.ddd` times a power of ten.
  std::array<char, 40> buffer{};
  const auto written =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), x, std::chars_format::scientific);
  const std::string_view scientific{buffer.data(),
                                    static_cast<std::size_t>(written.ptr - buffer.data())};
  const std::size_t mark = scientific.find('e');
  std::string digits;
  for (const char c : scientific.substr(0, mark)) {
    if (c != '.') {
      digits += c;
    }
  }
  const auto before_point = std::stoi(std::string{scientific.substr(mark + 1)}) + 1;

  if (before_point <= 0) {
    text += "0.";
    text.append(static_cast<std::size_t>(-before_point), '0');
    text += digits;
  } else if (static_cast<std::size_t>(before_point) < digits.size()) {
    text.append(digits, 0, static_cast<std::size_t>(before_point));
    text += '.';
    text.append(digits, static_cast<std::size_t>(before_point));
  } else {
    text += digits;
    text.append(static_cast<std::size_t>(before_point) - digits.size(), '0');
  }
  return text;
}

// The decimal digits of `mantissa * 2^exponent`, for a mantissa below 10^9 and a non-negative
// `exponent`: base 10^9 limbs, doubled `exponent` times.
std::string whole_digits(std::uint32_t mantissa, int exponent) {
  constexpr std::uint32_t LIMB = 1'000'000'000U;
  std::vector<std::uint32_t> limbs{mantissa};
  for (int i = 0; i < exponent; ++i) {
    std::uint32_t carry = 0;
    for (std::uint32_t& limb : limbs) {
      const std::uint32_t doubled = (limb * 2U) + carry;
      carry = doubled / LIMB;
      limb = doubled % LIMB;
    }
    if (carry != 0) {
      limbs.push_back(carry);
    }
  }
  std::string digits = std::to_string(limbs.back());
  for (auto limb = limbs.rbegin() + 1; limb != limbs.rend(); ++limb) {
    const std::string part = std::to_string(*limb);
    digits.append(9 - part.size(), '0');
    digits += part;
  }
  return digits;
}

} // namespace

std::string f32_fixed6(float x) {
  const auto bits = std::bit_cast<std::uint32_t>(x);
  const std::uint32_t biased_exponent = (bits >> 23U) & 0xFFU;
  const std::uint32_t fraction = bits & 0x7FFFFFU;
  if (biased_exponent == 0xFFU) {
    if (fraction != 0) {
      return "NaN";
    }
    return (bits >> 31U) != 0 ? "-inf" : "inf";
  }
  std::string text = (bits >> 31U) != 0 ? "-" : "";

  // The float is `mantissa * 2^exponent`.
  const std::uint32_t mantissa = biased_exponent == 0 ? fraction : (fraction | 0x800000U);
  const int exponent = static_cast<int>(biased_exponent == 0 ? 1U : biased_exponent) - 150;
  if (exponent >= 0) {
    return text + whole_digits(mantissa, exponent) + ".000000";
  }

  // `mantissa * 10^6 / 2^shift` rounded half to even: the numerator is below 2^44.
  const auto shift = static_cast<unsigned>(-exponent);
  const std::uint64_t scaled = static_cast<std::uint64_t>(mantissa) * 1'000'000U;
  std::uint64_t millionths = 0;
  if (shift < 64) {
    millionths = scaled >> shift;
    const std::uint64_t rest = scaled & ((std::uint64_t{1} << shift) - 1U);
    const std::uint64_t half = std::uint64_t{1} << (shift - 1);
    if (rest > half || (rest == half && (millionths & 1U) != 0)) {
      ++millionths;
    }
  }
  const std::string fractional = std::to_string(millionths % 1'000'000U);
  text += std::to_string(millionths / 1'000'000U);
  text += '.';
  text.append(6 - fractional.size(), '0');
  text += fractional;
  return text;
}

std::string f64_display(double x) { return shortest_display(x); }

std::string f32_display(float x) { return shortest_display(x); }

} // namespace eros::llm::detail
