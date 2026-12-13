// SPDX-License-Identifier: MIT
#include "support/golden_json.hpp"

#include <cmath>
#include <cstdint>

namespace eros::llm::testing {

core::Value golden_f64(double x) {
  if (std::isnan(x)) {
    return core::Value::object({{"$f64", "nan"}});
  }
  if (std::isinf(x)) {
    return core::Value::object({{"$f64", x > 0 ? "inf" : "-inf"}});
  }
  return x;
}

core::Value golden_f32(float x) { return golden_f64(static_cast<double>(x)); }

core::Value golden_duration(std::chrono::nanoseconds d) {
  const auto secs = std::chrono::duration_cast<std::chrono::seconds>(d);
  const auto nanos = d - secs;
  return core::Value::object({
      {"secs", static_cast<std::uint64_t>(secs.count())},
      {"nanos", static_cast<std::uint32_t>(nanos.count())},
  });
}

} // namespace eros::llm::testing
