// SPDX-License-Identifier: MIT
#pragma once

// Rust's `Display` of the numbers, where upstream writes one into a message with `{x}`.

#include <string>

namespace eros::llm::detail {

// `format!("{}", x)` of an `f64`: the shortest decimal that reads back to `x`, never in scientific
// notation and with no `.0` on a whole number (`1.5`, `-0.1`, `1000000000000000000000`,
// `0.0000001`, `-0`), and `NaN`, `inf` and `-inf` for the values that are not finite.
std::string f64_display(double x);

// The same for an `f32`: the shortest decimal that reads back to the same `float` (`1.1`, not
// `1.100000023841858`), `-0` for negative zero.
std::string f32_display(float x);

// `format!("{:.6}", x)` of an `f32`: the exact decimal expansion of the float rounded to six
// places, a tie going to the even last digit (`0.007812` for 0.0078125, `0.023438` for 0.0234375).
// The sign of a negative number is kept when the digits round to zero (`-0.000000`); `NaN`, `inf`
// and `-inf` for the values that are not finite.
std::string f32_fixed6(float x);

} // namespace eros::llm::detail
