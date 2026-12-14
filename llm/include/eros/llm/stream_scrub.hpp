// SPDX-License-Identifier: MIT
#pragma once

// Streaming-safe application of `output_regex` rules: the shape each rule's pattern takes decides
// how it can be applied to a delta stream without ever showing text the whole-text apply strips.
//
// Each rule becomes a small streaming transform that holds text until its match is decided; the
// transforms are chained in declaration order, so the composition equals the sequential
// `replace_all` per rule that `model_config::apply_output_regex` performs. Concatenating everything
// a scrubber emits equals `apply_output_regex` over the same full text, except that
// `apply_output_regex` collapses a stripped result that is only whitespace to empty and the
// scrubber keeps that whitespace. The wire never shows
// text the whole-text apply would strip: text is held while a match is still viable and released
// once it is applied, provably dead, or the stream ends. There is no fixed cap that could flush a
// still-viable match. A rule whose shape is neither head-anchored nor a bracket span is buffered
// to the end of the stream, which is correct for any rule.

#include "eros/llm/output_regex.hpp"

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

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

namespace detail {
// One streaming transform of a rule; defined in `stream_scrub.cpp`.
class Transform;
} // namespace detail

// Applies a model's `output_regex` rules to a delta stream incrementally. Build one per attempt
// with the rules that target the served model; feed each delta through `push` and flush with
// `finish`.
class StreamScrubber {
public:
  // Builds a scrubber for `model_id` from the full compiled rule set. Rules that do not target the
  // model are skipped; the rest become transforms in declaration order. With no matching rule the
  // scrubber is pure passthrough. The text of every delta is valid UTF-8.
  StreamScrubber(std::span<const model_config::CompiledRegexRule> rules, std::string_view model_id);
  ~StreamScrubber();
  StreamScrubber(StreamScrubber&&) noexcept;
  StreamScrubber& operator=(StreamScrubber&&) noexcept;
  StreamScrubber(const StreamScrubber&) = delete;
  StreamScrubber& operator=(const StreamScrubber&) = delete;

  // Feeds one delta; returns the text now safe to emit to the client (empty while text is held
  // back).
  [[nodiscard]] std::string push(std::string_view delta);

  // The stream ended: flushes every transform's held state, cascading each one's flush through the
  // transforms after it.
  [[nodiscard]] std::string finish();

private:
  std::vector<std::unique_ptr<detail::Transform>> transforms_;
};

} // namespace eros::llm::stream_scrub
