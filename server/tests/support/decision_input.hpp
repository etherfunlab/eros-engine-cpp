// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `fixture_decision_input` of `stream.rs`'s tests: a turn the judge is asked about.

#include "support/prompt_fixtures.hpp"

#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"

#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace eros::server::testing {

inline CompanionPersona judge_persona() {
  CompanionPersona p = with_art("{}");
  p.genome.name = "Mia";
  return p;
}

// The message 「在吗」 to `judge_persona`, with `action`.
inline core::DecisionInput decision_input(std::optional<core::UserAction> action = std::nullopt) {
  core::Event::UserMessage message{};
  message.content = "在吗";
  message.action = std::move(action);
  return {
      .event = core::Event{std::move(message)},
      .affinity = make_affinity(0.4, 0.3, 0.2, 0.2, 0.2, 0.5),
      .persona = judge_persona(),
      .signals =
          {
              .message_count = 10,
              .hours_since_last_message = 1.0,
              .ghost_streak = 0,
              .hours_since_last_ghost = std::nullopt,
          },
  };
}

inline core::Event::UserMessage& message_of(core::DecisionInput& input) {
  return std::get<core::Event::UserMessage>(input.event.value);
}

} // namespace eros::server::testing
