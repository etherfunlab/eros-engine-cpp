// SPDX-License-Identifier: MIT
#pragma once

// The part of `model_config` that the request types of `openrouter` need: `model_config.hpp`
// includes `error.hpp`, which includes `openrouter_types.hpp`, so a type both use sits here.

#include <optional>

namespace eros::llm::model_config {

// The optional sampling knobs a task may set, grouped so that every resolver and call site carries
// them as one value. None on a field means the wire param is omitted.
struct Sampling {
  std::optional<float> top_p = std::nullopt;
  std::optional<float> frequency_penalty = std::nullopt;
  std::optional<float> presence_penalty = std::nullopt;
  std::optional<float> repetition_penalty = std::nullopt;

  bool operator==(const Sampling&) const = default;
};

} // namespace eros::llm::model_config
