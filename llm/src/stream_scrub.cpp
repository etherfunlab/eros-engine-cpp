// SPDX-License-Identifier: MIT
#include "eros/llm/stream_scrub.hpp"

#include "eros/core/text.hpp"
#include "eros/llm/regex.hpp"
#include "stream_scrub_internal.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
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

} // namespace eros::llm::stream_scrub
