// SPDX-License-Identifier: MIT
#pragma once

// The golden JSON of a value: the shapes the golden files write, built the way
// `tools/llm-golden/src/golden.rs` builds them. A result of another shape is built by hand: a
// struct is an object with the Rust field names, `None` is `null`, a data enum is
// `{"Variant": payload}` and a unit variant `"Variant"`.

#include "eros/core/json.hpp"

#include <chrono>
#include <optional>
#include <utility>

namespace eros::llm::testing {

// A finite float as a number; a non-finite one as `{"$f64": "inf" | "-inf" | "nan"}`.
core::Value golden_f64(double x);

// The exact double value of an `f32` (`0.7f` is `0.699999988079071`), non-finite as `golden_f64`.
core::Value golden_f32(float x);

// `{"secs", "nanos"}`.
core::Value golden_duration(std::chrono::nanoseconds d);

// `null` for none, else `to_value` of the held value.
template <class T, class F>
core::Value golden_optional(const std::optional<T>& value, F&& to_value) {
  if (!value) {
    return nullptr;
  }
  return std::forward<F>(to_value)(*value);
}

// `null` for none, else the held value as JSON.
template <class T> core::Value golden_optional(const std::optional<T>& value) {
  if (!value) {
    return nullptr;
  }
  return core::Value(*value);
}

} // namespace eros::llm::testing
