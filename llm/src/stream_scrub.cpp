// SPDX-License-Identifier: MIT
#include "eros/llm/stream_scrub.hpp"

#include "eros/core/text.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/llm/regex.hpp"
#include "stream_scrub_internal.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::stream_scrub {

namespace {

// Decode a HIR `Literal` that is exactly one `char`.
std::optional<char32_t> single_char_literal(const regex::Hir& hir) {
  const auto* lit = std::get_if<regex::Hir::Literal>(&hir.kind());
  if (lit == nullptr) {
    return std::nullopt;
  }
  std::size_t pos = 0;
  const char32_t c = core::next_char(lit->_0, pos);
  if (pos != lit->_0.size()) {
    return std::nullopt;
  }
  return c;
}

// True iff `hir` is exactly the Unicode class `[^close]` — every scalar except `close`. Verified by
// negating the class and checking the result is precisely the single char `close`. This is what
// makes the span transform's `open`→`close` scan equivalent to the regex: the run between the
// delimiters must be "anything but the close char" (not `.`, which excludes newline, and not a
// bounded/other class).
bool class_is_not_char(const regex::Hir& hir, char32_t close) {
  const auto* cls = std::get_if<regex::ClassUnicode>(&hir.kind());
  if (cls == nullptr) {
    return false;
  }
  regex::ClassUnicode negated = *cls;
  negated.negate();
  const std::span<const regex::ClassUnicodeRange> ranges = negated.ranges();
  return ranges.size() == 1 && ranges[0].first == close && ranges[0].second == close;
}

} // namespace

std::optional<std::size_t> head_decision_bound(const regex::Hir& hir) {
  const auto* concat = std::get_if<regex::Hir::Concat>(&hir.kind());
  if (concat == nullptr) {
    return hir.properties().maximum_len;
  }
  const std::vector<regex::Hir>& parts = concat->_0;
  std::size_t end = parts.size();
  while (end > 0 && parts[end - 1].properties().minimum_len == std::optional<std::size_t>{0}) {
    --end;
  }
  return regex::Hir::concat({parts.begin(), parts.begin() + static_cast<std::ptrdiff_t>(end)})
      .properties()
      .maximum_len;
}

RuleShape classify(std::string_view pattern) {
  const auto hir = regex::parse(pattern);
  if (!hir) {
    return RuleShape{RuleShape::Opaque{}};
  }
  // Head: every match is anchored to the start of the haystack, and the pattern contains NO other
  // look-around (`$`/`\z` would make matches depend on where the haystack ENDS — undecidable
  // mid-stream). `look_set` == {Start} exactly.
  const regex::Properties& props = hir->properties();
  if (props.look_set == regex::LookSet::singleton(regex::Look::Start) &&
      props.look_set_prefix.contains(regex::Look::Start)) {
    return RuleShape{RuleShape::Head{}};
  }
  // A span rule must be EXACTLY `open [^close]* close`: Concat of a literal open, a `*` (min 0,
  // unbounded) repetition of the negated-close class, and a literal close. Anything looser
  // (`a.+b`, `a.*b`, a bounded `{2,5}`, a capture group) is not what the span transform
  // implements, so it stays Opaque (buffered).
  const auto* concat = std::get_if<regex::Hir::Concat>(&hir->kind());
  if (concat == nullptr || concat->_0.size() != 3) {
    return RuleShape{RuleShape::Opaque{}};
  }
  const std::vector<regex::Hir>& parts = concat->_0;
  const std::optional<char32_t> open = single_char_literal(parts[0]);
  const auto* rep = std::get_if<regex::Hir::Repetition>(&parts[1].kind());
  const std::optional<char32_t> close = single_char_literal(parts[2]);
  if (open && rep != nullptr && close && *open != *close && rep->min == 0 && !rep->max &&
      class_is_not_char(*rep->sub, *close)) {
    return RuleShape{RuleShape::Span{.open = *open, .close = *close}};
  }
  return RuleShape{RuleShape::Opaque{}};
}

namespace detail {

// One streaming transform. `push` returns the text now safe to hand downstream; `finish` flushes
// whatever remains held. The invariant every transform keeps: the concatenation of all `push`
// outputs plus `finish` equals its regex applied (via `replace_all`) to the concatenation of all
// `push` inputs.
class Transform {
public:
  Transform() = default;
  Transform(const Transform&) = delete;
  Transform& operator=(const Transform&) = delete;
  Transform(Transform&&) = delete;
  Transform& operator=(Transform&&) = delete;
  virtual ~Transform() = default;

  virtual std::string push(std::string_view input) = 0;
  virtual std::string finish() = 0;
};

} // namespace detail

namespace {

// `^`-anchored rule (whole `look_set` is exactly {Start}): hold input until the leading match is
// DECIDED, then apply once and pass everything after through untouched. A decision is reached
// when:
//
// - a match exists and ends strictly BEFORE the buffer end (greedy/lazy extension already stopped
//   at a real char, alternation preference is structural, and with no `$`/`\b` in the pattern no
//   later input can alter the leftmost-first anchored match) → apply + emit; or
// - no match exists and the buffer exceeds `head_decision_bound` (an anchored core match would
//   have to lie entirely within that many bytes) → provably dead, emit verbatim; or
// - end-of-stream → apply to whatever is held.
//
// A match that reaches exactly the buffer end stays held (it may still grow — e.g. a trailing
// `\s*` mid-run). Never emits a prefix of a still-viable match, so the wire can never show text
// the whole-text apply would strip.
class HeadTransform final : public detail::Transform {
public:
  HeadTransform(regex::Regex regex, std::string replacement,
                std::optional<std::size_t> decision_bound)
      : regex_{std::move(regex)}, replacement_{std::move(replacement)},
        decision_bound_{decision_bound} {}

  std::string push(std::string_view input) override {
    if (done_) {
      return std::string{input};
    }
    head_ += input;
    if (const std::optional<regex::Match> m = regex_.find(head_)) {
      if (m->end < head_.size()) {
        done_ = true;
        return regex_.replace_all(std::exchange(head_, std::string{}), replacement_);
      }
      return {}; // match may still grow — keep holding
    }
    if (decision_bound_ && head_.size() > *decision_bound_) {
      // Anchored core can no longer match: dead, stream verbatim.
      done_ = true;
      return std::exchange(head_, std::string{});
    }
    return {};
  }

  std::string finish() override {
    if (done_) {
      return {};
    }
    done_ = true;
    return regex_.replace_all(std::exchange(head_, std::string{}), replacement_);
  }

private:
  regex::Regex regex_;
  std::string replacement_;
  // Byte bound past which no-match is final; `nullopt` = only a completed match or end-of-stream
  // decides.
  std::optional<std::size_t> decision_bound_;
  std::string head_;
  bool done_ = false;
};

// `open [^close]* close` rule: pass through until an `open`, then hold until the matching `close`
// (emit the replacement for the whole span) or end-of-stream (flush verbatim — the regex requires
// a close, so an unterminated open can never match). There is deliberately NO holdback cap: a cap
// would flush the prefix of a still-viable long span to the client that the whole-text apply
// strips — a wire leak. Held memory is bounded by the reply itself (max_tokens-capped); the
// latency cost hits only the pathological lone-`open` reply, whose tail is delayed to
// end-of-stream.
class SpanTransform final : public detail::Transform {
public:
  SpanTransform(regex::Regex regex, char32_t open, char32_t close, std::string replacement)
      : regex_{std::move(regex)}, open_{open}, close_{close}, replacement_{std::move(replacement)} {
  }

  std::string push(std::string_view input) override {
    std::string out;
    for (std::size_t pos = 0; pos < input.size();) {
      const std::size_t start = pos;
      const char32_t ch = core::next_char(input, pos);
      const std::string_view text = input.substr(start, pos - start);
      if (in_span_) {
        if (ch == close_) {
          // Complete span: run the regex over the matched text so the replacement is expanded
          // exactly as replace_all would, then drop the held region.
          std::string full = std::exchange(held_, std::string{});
          full += text;
          out += regex_.replace(full, replacement_);
          in_span_ = false;
        } else {
          held_ += text;
        }
      } else if (ch == open_) {
        in_span_ = true;
        held_ += text;
      } else {
        out += text;
      }
    }
    return out;
  }

  // An open span never closed: emit the held text verbatim (the regex requires a close, so an
  // unterminated open is not a match).
  std::string finish() override { return std::exchange(held_, std::string{}); }

private:
  // The full rule regex, run on the completed span so any replacement (including `$0`/capture
  // expansion) matches apply_output_regex exactly.
  regex::Regex regex_;
  char32_t open_;
  char32_t close_;
  std::string replacement_;
  // Text held since an unmatched `open` (includes the `open`). Empty when not inside a span.
  std::string held_;
  bool in_span_ = false;
};

// Fallback for any rule shape not safe to stream: buffer all input, apply the regex over the whole
// at `finish`.
class OpaqueTransform final : public detail::Transform {
public:
  OpaqueTransform(regex::Regex regex, std::string replacement)
      : regex_{std::move(regex)}, replacement_{std::move(replacement)} {}

  std::string push(std::string_view input) override {
    buf_ += input;
    return {};
  }

  std::string finish() override {
    return regex_.replace_all(std::exchange(buf_, std::string{}), replacement_);
  }

private:
  regex::Regex regex_;
  std::string replacement_;
  std::string buf_;
};

} // namespace

StreamScrubber::StreamScrubber(std::span<const model_config::CompiledRegexRule> rules,
                               std::string_view model_id) {
  for (const model_config::CompiledRegexRule& rule : rules) {
    const bool targeted = std::ranges::any_of(
        rule.models, [model_id](const std::string& model) { return model == model_id; });
    if (!targeted) {
      continue;
    }
    const RuleShape shape = classify(rule.regex.as_str());
    if (std::holds_alternative<RuleShape::Head>(shape.value)) {
      transforms_.push_back(std::make_unique<HeadTransform>(rule.regex, rule.replacement,
                                                            head_decision_bound(rule.regex.hir())));
    } else if (const auto* span = std::get_if<RuleShape::Span>(&shape.value)) {
      transforms_.push_back(
          std::make_unique<SpanTransform>(rule.regex, span->open, span->close, rule.replacement));
    } else {
      transforms_.push_back(std::make_unique<OpaqueTransform>(rule.regex, rule.replacement));
    }
  }
}

StreamScrubber::~StreamScrubber() = default;
StreamScrubber::StreamScrubber(StreamScrubber&&) noexcept = default;
StreamScrubber& StreamScrubber::operator=(StreamScrubber&&) noexcept = default;

std::string StreamScrubber::push(std::string_view delta) {
  std::string cur{delta};
  for (const std::unique_ptr<detail::Transform>& transform : transforms_) {
    cur = transform->push(cur);
  }
  return cur;
}

std::string StreamScrubber::finish() {
  std::string cur;
  for (const std::unique_ptr<detail::Transform>& transform : transforms_) {
    std::string pushed = transform->push(cur);
    pushed += transform->finish();
    cur = std::move(pushed);
  }
  return cur;
}

} // namespace eros::llm::stream_scrub
