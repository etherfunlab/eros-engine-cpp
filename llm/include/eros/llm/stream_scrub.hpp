// SPDX-License-Identifier: MIT
#pragma once

// Streaming-safe application of `output_regex` rules: the shape each rule's pattern takes decides
// how it can be applied to a delta stream without ever showing text the whole-text apply strips.

#include <string_view>
#include <variant>

namespace eros::llm::stream_scrub {

// The streaming strategy inferred for one compiled rule.
struct RuleShape {
  // `^`-anchored (start-of-haystack): can only match a leading prefix.
  struct Head {
    bool operator==(const Head&) const = default;
  };
  // A `open [^close]* close` bracket span (delete/replace a bounded region).
  struct Span {
    char32_t open;
    char32_t close;
    bool operator==(const Span&) const = default;
  };
  // Anything else — must buffer fully to apply safely.
  struct Opaque {
    bool operator==(const Opaque&) const = default;
  };
  std::variant<Head, Span, Opaque> value;
  bool operator==(const RuleShape&) const = default;
};

// Classify a rule's regex pattern into a streaming strategy, structurally from the parsed HIR. A
// pattern the parser rejects or refuses is `Opaque`.
RuleShape classify(std::string_view pattern);

} // namespace eros::llm::stream_scrub
