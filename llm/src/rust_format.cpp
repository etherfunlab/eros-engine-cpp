// SPDX-License-Identifier: MIT
#include "rust_format.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>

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

} // namespace

std::string f64_display(double x) { return shortest_display(x); }

std::string f32_display(float x) { return shortest_display(x); }

} // namespace eros::llm::detail
