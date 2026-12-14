// SPDX-License-Identifier: MIT
// The HIR of the regular-expression subset: code-point classes (`hir/interval.rs`), the smart
// constructors and the properties of `hir/mod.rs` in regex-syntax 0.8.11.

#include "eros/core/text.hpp"
#include "eros/llm/regex.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::regex {

namespace {

constexpr char32_t MAX_CHAR = 0x10FFFF;

// The UTF-8 length of `c`.
std::size_t len_utf8(char32_t c) {
  if (c < 0x80) {
    return 1;
  }
  if (c < 0x800) {
    return 2;
  }
  if (c < 0x10000) {
    return 3;
  }
  return 4;
}

// `char`'s `Bound::increment` / `decrement`: the next code point, skipping the surrogates.
char32_t increment(char32_t c) { return c == 0xD7FF ? char32_t{0xE000} : c + 1; }
char32_t decrement(char32_t c) { return c == 0xE000 ? char32_t{0xD7FF} : c - 1; }

// `Interval::create`: the bounds in order.
ClassUnicodeRange create(char32_t lower, char32_t upper) {
  return lower <= upper ? ClassUnicodeRange{lower, upper} : ClassUnicodeRange{upper, lower};
}

// `Interval::is_contiguous`: overlapping or adjacent by code-point value.
bool is_contiguous(const ClassUnicodeRange& a, const ClassUnicodeRange& b) {
  return std::max(a.first, b.first) <= std::min(a.second, b.second) + 1;
}

std::optional<std::size_t> checked_add(std::optional<std::size_t> a, std::size_t b) {
  if (!a || *a > std::numeric_limits<std::size_t>::max() - b) {
    return std::nullopt;
  }
  return *a + b;
}

std::size_t saturating_add(std::size_t a, std::size_t b) {
  return a > std::numeric_limits<std::size_t>::max() - b ? std::numeric_limits<std::size_t>::max()
                                                         : a + b;
}

std::size_t saturating_mul(std::size_t a, std::size_t b) {
  if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a) {
    return std::numeric_limits<std::size_t>::max();
  }
  return a * b;
}

std::optional<std::size_t> checked_mul(std::size_t a, std::size_t b) {
  if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a) {
    return std::nullopt;
  }
  return a * b;
}

Properties empty_properties() { return Properties{.minimum_len = 0, .maximum_len = 0}; }

Properties class_properties(const ClassUnicode& cls) {
  return Properties{.minimum_len = cls.minimum_len(), .maximum_len = cls.maximum_len()};
}

Properties repetition_properties(const Hir::Repetition& rep) {
  const Properties& p = rep.sub->properties();
  Properties props;
  if (p.minimum_len) {
    props.minimum_len = saturating_mul(*p.minimum_len, rep.min);
  }
  if (rep.max && p.maximum_len) {
    props.maximum_len = checked_mul(*p.maximum_len, *rep.max);
  }
  props.look_set = p.look_set;
  props.explicit_captures_len = p.explicit_captures_len;
  // If the repetition can match the empty string, its look-around prefix and suffix are no
  // longer required to match.
  if (rep.min > 0) {
    props.look_set_prefix = p.look_set_prefix;
    props.look_set_suffix = p.look_set_suffix;
  }
  return props;
}

Properties concat_properties(const std::vector<Hir>& concat) {
  Properties props = empty_properties();
  for (const Hir& x : concat) {
    const Properties& p = x.properties();
    props.look_set.set_union(p.look_set);
    props.explicit_captures_len =
        saturating_add(props.explicit_captures_len, p.explicit_captures_len);
    if (props.minimum_len) {
      props.minimum_len = p.minimum_len
                              ? std::optional{saturating_add(*props.minimum_len, *p.minimum_len)}
                              : std::nullopt;
    }
    if (props.maximum_len) {
      props.maximum_len =
          p.maximum_len ? checked_add(props.maximum_len, *p.maximum_len) : std::nullopt;
    }
  }
  // The prefix looks: every child up to the first that can match more than the empty string.
  for (const Hir& x : concat) {
    props.look_set_prefix.set_union(x.properties().look_set_prefix);
    if (x.properties().maximum_len.value_or(1) > 0) {
      break;
    }
  }
  for (const Hir& x : std::views::reverse(concat)) {
    props.look_set_suffix.set_union(x.properties().look_set_suffix);
    if (x.properties().maximum_len.value_or(1) > 0) {
      break;
    }
  }
  return props;
}

// `Properties::union` over the branches of an alternation (never empty here).
Properties alternation_properties(const std::vector<Hir>& alts) {
  Properties props{.look_set_prefix = LookSet::full(), .look_set_suffix = LookSet::full()};
  bool min_poisoned = false;
  bool max_poisoned = false;
  for (const Hir& alt : alts) {
    const Properties& p = alt.properties();
    props.look_set.set_union(p.look_set);
    props.look_set_prefix.set_intersect(p.look_set_prefix);
    props.look_set_suffix.set_intersect(p.look_set_suffix);
    props.explicit_captures_len =
        saturating_add(props.explicit_captures_len, p.explicit_captures_len);
    if (!min_poisoned) {
      if (p.minimum_len) {
        if (!props.minimum_len || *p.minimum_len < *props.minimum_len) {
          props.minimum_len = p.minimum_len;
        }
      } else {
        props.minimum_len = std::nullopt;
        min_poisoned = true;
      }
    }
    if (!max_poisoned) {
      if (p.maximum_len) {
        if (!props.maximum_len || *p.maximum_len > *props.maximum_len) {
          props.maximum_len = p.maximum_len;
        }
      } else {
        props.maximum_len = std::nullopt;
        max_poisoned = true;
      }
    }
  }
  return props;
}

// The `char`s of the branches when every branch is a literal of exactly one `char`.
std::optional<std::vector<char32_t>> singleton_chars(const std::vector<Hir>& hirs) {
  std::vector<char32_t> singletons;
  for (const Hir& hir : hirs) {
    const auto* literal = std::get_if<Hir::Literal>(&hir.kind());
    if (literal == nullptr) {
      return std::nullopt;
    }
    std::size_t pos = 0;
    const char32_t ch = core::next_char(literal->_0, pos);
    if (pos != literal->_0.size()) {
      return std::nullopt;
    }
    singletons.push_back(ch);
  }
  return singletons;
}

// The union of the branches when every branch is a class.
std::optional<ClassUnicode> class_chars(const std::vector<Hir>& hirs) {
  ClassUnicode cls;
  for (const Hir& hir : hirs) {
    const auto* other = std::get_if<ClassUnicode>(&hir.kind());
    if (other == nullptr) {
      return std::nullopt;
    }
    cls.union_(*other);
  }
  return cls;
}

// The concatenation's parts (`hirs` holds only concatenations when this is called).
const std::vector<Hir>& concat_parts(const Hir& hir) {
  return std::get<Hir::Concat>(hir.kind())._0;
}

// `lift_common_prefix`: when every branch is a concatenation and they share leading parts, those
// parts followed by the alternation of what remains of each branch.
std::optional<Hir> lift_common_prefix(const std::vector<Hir>& hirs) {
  if (!std::ranges::all_of(
          hirs, [](const Hir& h) { return std::holds_alternative<Hir::Concat>(h.kind()); })) {
    return std::nullopt;
  }
  const std::vector<Hir>& first = concat_parts(hirs.front());
  std::size_t len = first.size();
  for (std::size_t i = 1; i < hirs.size(); ++i) {
    const std::vector<Hir>& concat = concat_parts(hirs[i]);
    std::size_t common = 0;
    while (common < len && common < concat.size() && first[common] == concat[common]) {
      ++common;
    }
    len = common;
    if (len == 0) {
      return std::nullopt;
    }
  }
  std::vector<Hir> suffix_alts;
  for (const Hir& h : hirs) {
    const std::vector<Hir>& concat = concat_parts(h);
    suffix_alts.push_back(
        Hir::concat({concat.begin() + static_cast<std::ptrdiff_t>(len), concat.end()}));
  }
  std::vector<Hir> concat{first.begin(), first.begin() + static_cast<std::ptrdiff_t>(len)};
  concat.push_back(Hir::alternation(std::move(suffix_alts)));
  return Hir::concat(std::move(concat));
}

} // namespace

std::string to_string(const Error& error) {
  return std::visit(
      [](const auto& e) -> std::string {
        using E = std::decay_t<decltype(e)>;
        if constexpr (std::is_same_v<E, Error::Syntax>) {
          return e.text;
        } else if constexpr (std::is_same_v<E, Error::CompiledTooBig>) {
          return "Compiled regex exceeds size limit of " + std::to_string(e.limit) + " bytes.";
        } else {
          return "pattern uses " + e.construct + " at byte " + std::to_string(e.offset) +
                 ", outside the supported regular-expression subset";
        }
      },
      error.value);
}

ClassUnicode::ClassUnicode(std::vector<ClassUnicodeRange> ranges) : ranges_{std::move(ranges)} {
  for (ClassUnicodeRange& range : ranges_) {
    range = create(range.first, range.second);
  }
  canonicalize();
}

void ClassUnicode::canonicalize() {
  std::ranges::sort(ranges_);
  std::vector<ClassUnicodeRange> merged;
  for (const ClassUnicodeRange& range : ranges_) {
    if (!merged.empty() && is_contiguous(merged.back(), range)) {
      merged.back() = ClassUnicodeRange{std::min(merged.back().first, range.first),
                                        std::max(merged.back().second, range.second)};
    } else {
      merged.push_back(range);
    }
  }
  ranges_ = std::move(merged);
}

// `IntervalSet::push`: the range merged into the one before it and every one after it that it
// touches, in place of them, so that the set stays canonical without sorting it again.
void ClassUnicode::push(ClassUnicodeRange range) {
  ClassUnicodeRange interval = create(range.first, range.second);
  const auto at = std::ranges::lower_bound(ranges_, interval);
  if (at != ranges_.end() && *at == interval) {
    return;
  }
  const auto union_of = [](const ClassUnicodeRange& a, const ClassUnicodeRange& b) {
    return ClassUnicodeRange{std::min(a.first, b.first), std::max(a.second, b.second)};
  };
  auto start = at;
  if (at != ranges_.begin() && is_contiguous(*std::prev(at), interval)) {
    start = std::prev(at);
    interval = union_of(*start, interval);
  }
  auto end = at;
  while (end != ranges_.end() && is_contiguous(interval, *end)) {
    interval = union_of(interval, *end);
    ++end;
  }
  if (start == end) {
    ranges_.insert(start, std::move(interval));
    return;
  }
  *start = std::move(interval);
  ranges_.erase(std::next(start), end);
}

void ClassUnicode::union_(const ClassUnicode& other) {
  if (other.ranges_.empty() || ranges_ == other.ranges_) {
    return;
  }
  ranges_.insert(ranges_.end(), other.ranges_.begin(), other.ranges_.end());
  canonicalize();
}

void ClassUnicode::negate() {
  if (ranges_.empty()) {
    ranges_.emplace_back(0, MAX_CHAR);
    return;
  }
  std::vector<ClassUnicodeRange> negated;
  if (ranges_.front().first > 0) {
    negated.push_back(create(0, decrement(ranges_.front().first)));
  }
  for (std::size_t i = 1; i < ranges_.size(); ++i) {
    negated.push_back(create(increment(ranges_[i - 1].second), decrement(ranges_[i].first)));
  }
  if (ranges_.back().second < MAX_CHAR) {
    negated.push_back(create(increment(ranges_.back().second), MAX_CHAR));
  }
  ranges_ = std::move(negated);
}

std::optional<std::size_t> ClassUnicode::minimum_len() const {
  if (ranges_.empty()) {
    return std::nullopt;
  }
  return len_utf8(ranges_.front().first);
}

std::optional<std::size_t> ClassUnicode::maximum_len() const {
  if (ranges_.empty()) {
    return std::nullopt;
  }
  return len_utf8(ranges_.back().second);
}

std::optional<std::string> ClassUnicode::literal() const {
  if (ranges_.size() != 1 || ranges_[0].first != ranges_[0].second) {
    return std::nullopt;
  }
  std::string bytes;
  core::push_char(bytes, ranges_[0].first);
  return bytes;
}

bool Hir::Repetition::operator==(const Repetition& other) const {
  return min == other.min && max == other.max && greedy == other.greedy && *sub == *other.sub;
}

bool Hir::Capture::operator==(const Capture& other) const {
  return index == other.index && name == other.name && *sub == *other.sub;
}

Hir Hir::empty() { return Hir{Empty{}, empty_properties()}; }

Hir Hir::fail() {
  ClassUnicode cls;
  Properties props = class_properties(cls);
  return Hir{std::move(cls), props};
}

Hir Hir::literal(std::string bytes) {
  if (bytes.empty()) {
    return empty();
  }
  const std::size_t len = bytes.size();
  return Hir{Literal{std::move(bytes)}, Properties{.minimum_len = len, .maximum_len = len}};
}

Hir Hir::class_(ClassUnicode cls) {
  if (cls.ranges().empty()) {
    return fail();
  }
  if (auto bytes = cls.literal()) {
    return literal(std::move(*bytes));
  }
  Properties props = class_properties(cls);
  return Hir{std::move(cls), props};
}

Hir Hir::look(Look look) {
  const LookSet set = LookSet::singleton(look);
  return Hir{look, Properties{
                       .minimum_len = 0,
                       .maximum_len = 0,
                       .look_set = set,
                       .look_set_prefix = set,
                       .look_set_suffix = set,
                   }};
}

Hir Hir::repetition(Repetition rep) {
  // If the sub-expression can only match the empty string, the maximum is forced to at most 1.
  if (rep.sub->properties().maximum_len == std::optional<std::size_t>{0}) {
    rep.min = std::min(rep.min, std::uint32_t{1});
    rep.max = std::min(rep.max.value_or(1), std::uint32_t{1});
  }
  // `a{0}` is the empty regex, even when `a` never matches; `a{1}` is `a`.
  if (rep.min == 0 && rep.max == std::optional<std::uint32_t>{0}) {
    return empty();
  }
  if (rep.min == 1 && rep.max == std::optional<std::uint32_t>{1}) {
    return *rep.sub;
  }
  Properties props = repetition_properties(rep);
  return Hir{std::move(rep), props};
}

Hir Hir::capture(Capture capture) {
  Properties props = capture.sub->properties();
  props.explicit_captures_len = saturating_add(props.explicit_captures_len, 1);
  return Hir{std::move(capture), props};
}

Hir Hir::concat(std::vector<Hir> subs) {
  // Adjacent literals are merged, and concatenations that are direct children are flattened
  // (one level suffices: this is the only way concatenations are built).
  std::vector<Hir> parts;
  std::optional<std::string> prior_lit;
  const auto take = [&](Hir&& sub) {
    if (auto* lit = std::get_if<Literal>(&sub.kind_)) {
      if (prior_lit) {
        *prior_lit += lit->_0;
      } else {
        prior_lit = std::move(lit->_0);
      }
      return;
    }
    if (prior_lit) {
      parts.push_back(literal(std::move(*prior_lit)));
      prior_lit.reset();
    }
    parts.push_back(std::move(sub));
  };
  for (Hir& sub : subs) {
    if (auto* nested = std::get_if<Concat>(&sub.kind_)) {
      for (Hir& sub2 : nested->_0) {
        take(std::move(sub2));
      }
    } else if (!std::holds_alternative<Empty>(sub.kind_)) {
      take(std::move(sub));
    }
  }
  if (prior_lit) {
    parts.push_back(literal(std::move(*prior_lit)));
  }
  if (parts.empty()) {
    return empty();
  }
  if (parts.size() == 1) {
    return std::move(parts.front());
  }
  Properties props = concat_properties(parts);
  return Hir{Concat{std::move(parts)}, props};
}

Hir Hir::alternation(std::vector<Hir> subs) {
  std::vector<Hir> alts;
  for (Hir& sub : subs) {
    if (auto* nested = std::get_if<Alternation>(&sub.kind_)) {
      std::ranges::move(nested->_0, std::back_inserter(alts));
    } else {
      alts.push_back(std::move(sub));
    }
  }
  if (alts.empty()) {
    return fail();
  }
  if (alts.size() == 1) {
    return std::move(alts.front());
  }
  // `char1|char2|…|charN` collapses into a class. (regex-syntax then tries single bytes; in Unicode
  // mode every single-byte literal is already a `char`.)
  if (auto singletons = singleton_chars(alts)) {
    std::vector<ClassUnicodeRange> ranges;
    for (const char32_t ch : *singletons) {
      ranges.emplace_back(ch, ch);
    }
    return class_(ClassUnicode{std::move(ranges)});
  }
  // So does an alternation of classes. (regex-syntax then tries byte classes, which the subset
  // never makes but for the empty class, already handled here.)
  if (auto cls = class_chars(alts)) {
    return class_(std::move(*cls));
  }
  if (auto lifted = lift_common_prefix(alts)) {
    return std::move(*lifted);
  }
  Properties props = alternation_properties(alts);
  return Hir{Alternation{std::move(alts)}, props};
}

Hir Hir::dot(Dot dot) {
  if (dot == Dot::AnyChar) {
    return class_(ClassUnicode{{{0, MAX_CHAR}}});
  }
  return class_(ClassUnicode{{{0, 0x09}, {0x0B, MAX_CHAR}}});
}

} // namespace eros::llm::regex
