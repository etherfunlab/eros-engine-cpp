// SPDX-License-Identifier: MIT
#include "prompt/holiday.hpp"

#include "eros/core/text.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::holiday {

namespace {

// The longest raw locale value kept.
constexpr std::size_t MAX_RAW_LEN = 64;

} // namespace

std::optional<std::string> bounded_raw(const std::optional<std::string>& value) {
  if (!value) {
    return std::nullopt;
  }
  const std::string_view trimmed = core::trim(*value);
  if (trimmed.empty() || trimmed.size() > MAX_RAW_LEN) {
    return std::nullopt;
  }
  return std::string{trimmed};
}

} // namespace eros::server::holiday
