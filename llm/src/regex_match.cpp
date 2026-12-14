// SPDX-License-Identifier: MIT
// Matching for the regular-expression subset: the HIR is written out as an RE2 pattern in which
// every class is an explicit list of code-point ranges, so RE2's own Unicode tables never decide a
// match, and RE2 finds the matches. Iteration after an empty match, the UTF-8 rule for empty
// matches and the expansion of replacements are those of regex 1.13.1 (regex-automata 0.4.18's
// `util/iter.rs`, `util/empty.rs` and `util/interpolate.rs`), written here and not taken from RE2.

#include "eros/llm/regex.hpp"

#include "eros/core/text.hpp"
#include "regex_size_internal.hpp"

#include <re2/re2.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::regex {

namespace {

// How far under `size_limit` a pattern must count for `compile` to take it.
constexpr std::size_t SIZE_MARGIN = 4096;

constexpr std::string_view HEX_DIGITS = "0123456789abcdef";

// A code point as RE2 reads it: an ASCII letter or digit as it is, anything else as `\x{…}`.
void write_char(std::string& out, char32_t c) {
  if ((c >= U'0' && c <= U'9') || (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z')) {
    out.push_back(static_cast<char>(c));
    return;
  }
  std::string digits;
  auto rest = static_cast<std::uint32_t>(c);
  do {
    digits.push_back(HEX_DIGITS[rest & 0xFU]);
    rest >>= 4U;
  } while (rest != 0);
  out += "\\x{";
  out.append(digits.rbegin(), digits.rend());
  out.push_back('}');
}

// A class as one bracket expression of ranges. The empty class matches nothing, which a bracket
// holding no range cannot say: it is the negation of every code point.
void write_class(std::string& out, const ClassUnicode& cls) {
  const std::span<const ClassUnicodeRange> ranges = cls.ranges();
  if (ranges.empty()) {
    out += "[^\\x{0}-\\x{10ffff}]";
    return;
  }
  out.push_back('[');
  for (const auto& [first, last] : ranges) {
    write_char(out, first);
    if (last != first) {
      out.push_back('-');
      write_char(out, last);
    }
  }
  out.push_back(']');
}

// Where a node sits in the RE2 pattern, which decides whether it needs a group of its own.
enum class Place : std::uint8_t { Top, InConcat, InRepeat };

struct Translation {
  std::string text;
  // The HIR index of each RE2 group, in RE2's numbering (group 1 first).
  std::vector<std::uint32_t> captures;
  std::vector<std::pair<std::string, std::uint32_t>> names;
};

void write_node(const Hir& hir, Place place, Translation& out);

void write_repetition(const Hir::Repetition& rep, Translation& out) {
  write_node(*rep.sub, Place::InRepeat, out);
  if (rep.min == 0 && !rep.max) {
    out.text.push_back('*');
  } else if (rep.min == 1 && !rep.max) {
    out.text.push_back('+');
  } else if (rep.min == 0 && rep.max == 1U) {
    out.text.push_back('?');
  } else if (!rep.max) {
    out.text += "{" + std::to_string(rep.min) + ",}";
  } else if (*rep.max == rep.min) {
    out.text += "{" + std::to_string(rep.min) + "}";
  } else {
    out.text += "{" + std::to_string(rep.min) + "," + std::to_string(*rep.max) + "}";
  }
  if (!rep.greedy) {
    out.text.push_back('?');
  }
}

// Writes `hir` so that it reads as one unit where `place` needs one.
void write_node(const Hir& hir, Place place, Translation& out) {
  const auto grouped = [&out](const auto& body) {
    out.text += "(?:";
    body();
    out.text.push_back(')');
  };
  std::visit(
      [&](const auto& kind) {
        using K = std::decay_t<decltype(kind)>;
        if constexpr (std::is_same_v<K, Hir::Empty>) {
          out.text += "(?:)";
        } else if constexpr (std::is_same_v<K, Hir::Literal>) {
          const auto write = [&] {
            for (std::size_t pos = 0; pos < kind._0.size();) {
              write_char(out.text, core::next_char(kind._0, pos));
            }
          };
          if (place == Place::InRepeat && core::char_count(kind._0) > 1) {
            grouped(write);
          } else {
            write();
          }
        } else if constexpr (std::is_same_v<K, ClassUnicode>) {
          write_class(out.text, kind);
        } else if constexpr (std::is_same_v<K, Look>) {
          switch (kind) {
          case Look::Start:
            out.text += "\\A";
            break;
          case Look::End:
            out.text += "\\z";
            break;
          case Look::StartLF:
            out.text += "(?m:^)";
            break;
          case Look::EndLF:
            out.text += "(?m:$)";
            break;
          }
        } else if constexpr (std::is_same_v<K, Hir::Repetition>) {
          if (place == Place::InRepeat) {
            grouped([&] { write_repetition(kind, out); });
          } else {
            write_repetition(kind, out);
          }
        } else if constexpr (std::is_same_v<K, Hir::Capture>) {
          out.captures.push_back(kind.index);
          if (kind.name) {
            out.names.emplace_back(*kind.name, kind.index);
          }
          out.text.push_back('(');
          write_node(*kind.sub, Place::Top, out);
          out.text.push_back(')');
        } else if constexpr (std::is_same_v<K, Hir::Concat>) {
          const auto write = [&] {
            for (const Hir& sub : kind._0) {
              write_node(sub, Place::InConcat, out);
            }
          };
          if (place == Place::InRepeat) {
            grouped(write);
          } else {
            write();
          }
        } else {
          const auto write = [&] {
            for (std::size_t i = 0; i < kind._0.size(); ++i) {
              if (i != 0) {
                out.text.push_back('|');
              }
              write_node(kind._0[i], Place::Top, out);
            }
          };
          if (place == Place::Top) {
            write();
          } else {
            grouped(write);
          }
        }
      },
      hir.kind());
}

// `offset` is a boundary between code points of `haystack` (`utf8::is_boundary`).
bool is_char_boundary(std::string_view haystack, std::size_t offset) {
  if (offset >= haystack.size()) {
    return offset == haystack.size();
  }
  const auto byte = static_cast<unsigned char>(haystack[offset]);
  return byte <= 0x7FU || byte >= 0xC0U;
}

// `part` is a view into `haystack`; the match it makes.
Match match_of(std::string_view haystack, std::string_view part) {
  const auto start = static_cast<std::size_t>(part.data() - haystack.data());
  return Match{.start = start, .end = start + part.size()};
}

// `usize::from_str`: an optional `+`, then decimal digits that fit in 64 bits.
std::optional<std::uint64_t> parse_usize(std::string_view text) {
  if (text.starts_with('+')) {
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    const auto digit = static_cast<std::uint64_t>(c - '0');
    if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10U) {
      return std::nullopt;
    }
    value = (value * 10U) + digit;
  }
  return value;
}

// A capture reference of a replacement: a group number, or else a group name, and where the
// reference ends in the replacement (`find_cap_ref` of `util/interpolate.rs`).
struct CaptureRef {
  std::optional<std::uint64_t> number;
  std::string_view name;
  std::size_t end;
};

CaptureRef capture_ref_of(std::string_view cap, std::size_t end) {
  return CaptureRef{.number = parse_usize(cap), .name = cap, .end = end};
}

bool is_valid_cap_letter(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

// `replacement` starts with `$`.
std::optional<CaptureRef> find_cap_ref(std::string_view replacement) {
  if (replacement.size() <= 1) {
    return std::nullopt;
  }
  if (replacement[1] == '{') {
    const std::size_t close = replacement.find('}', 2);
    if (close == std::string_view::npos) {
      return std::nullopt;
    }
    return capture_ref_of(replacement.substr(2, close - 2), close + 1);
  }
  std::size_t end = 1;
  while (end < replacement.size() && is_valid_cap_letter(replacement[end])) {
    ++end;
  }
  if (end == 1) {
    return std::nullopt;
  }
  return capture_ref_of(replacement.substr(1, end - 1), end);
}

// Where the search of `Searcher` stands: where the next search starts, and where the last match
// ended (`util/iter.rs`).
struct Cursor {
  std::size_t start = 0;
  std::optional<std::size_t> last_match_end;
};

} // namespace

struct Regex::Impl {
  std::string pattern;
  Hir hir;
  std::unique_ptr<const RE2> re2;
  // The RE2 group of each capture of the HIR by its index, 0 where the HIR has none: a group under
  // a `{0}` repetition leaves no capture behind but keeps its number.
  std::vector<std::size_t> re2_group;
  // Capture names to RE2 groups.
  std::map<std::string, std::size_t, std::less<>> names;

  // The first match at or after `start` whose end does not split a UTF-8 sequence: an empty match
  // that does is dropped and the search goes on past it (`skip_splits_fwd` of `util/empty.rs`; the
  // search it repeats one byte at a time finds the same match until `start` passes it, so it
  // resumes there). `groups` receives group 0 and the capture groups.
  [[nodiscard]] bool search(std::string_view haystack, std::size_t start,
                            std::span<std::string_view> groups) const {
    while (start <= haystack.size()) {
      if (!re2->Match(haystack, start, haystack.size(), RE2::UNANCHORED, groups.data(),
                      static_cast<int>(groups.size()))) {
        return false;
      }
      const std::size_t end = match_of(haystack, groups[0]).end;
      if (is_char_boundary(haystack, end)) {
        return true;
      }
      start = end + 1;
    }
    return false;
  }

  // The next match as `Searcher::try_advance` finds it: an empty match where the last match ended
  // is dropped by searching again one byte further on.
  [[nodiscard]] bool advance(std::string_view haystack, Cursor& cursor,
                             std::span<std::string_view> groups) const {
    if (!search(haystack, cursor.start, groups)) {
      return false;
    }
    Match found = match_of(haystack, groups[0]);
    if (found.start == found.end && cursor.last_match_end == found.end) {
      if (!search(haystack, cursor.start + 1, groups)) {
        return false;
      }
      found = match_of(haystack, groups[0]);
    }
    cursor.start = found.end;
    cursor.last_match_end = found.end;
    return true;
  }

  // The text of the capture `index` of the HIR in a match, nothing for a capture the HIR lacks.
  [[nodiscard]] std::string_view capture(std::span<const std::string_view> groups,
                                         std::size_t index) const {
    if (index == 0) {
      return groups[0];
    }
    return index < re2_group.size() && re2_group[index] != 0 ? groups[re2_group[index]]
                                                             : std::string_view{};
  }

  // `interpolate::string`: `replacement` with its capture references replaced by the groups of the
  // match; a reference to no group gives nothing.
  void interpolate(std::string_view replacement, std::span<const std::string_view> groups,
                   std::string& out) const {
    while (!replacement.empty()) {
      const std::size_t dollar = replacement.find('$');
      if (dollar == std::string_view::npos) {
        break;
      }
      out.append(replacement.substr(0, dollar));
      replacement.remove_prefix(dollar);
      if (replacement.size() > 1 && replacement[1] == '$') {
        out.push_back('$');
        replacement.remove_prefix(2);
        continue;
      }
      const std::optional<CaptureRef> ref = find_cap_ref(replacement);
      if (!ref) {
        out.push_back('$');
        replacement.remove_prefix(1);
        continue;
      }
      replacement.remove_prefix(ref->end);
      if (ref->number) {
        out.append(capture(groups, static_cast<std::size_t>(*ref->number)));
      } else if (const auto named = names.find(ref->name); named != names.end()) {
        out.append(groups[named->second]);
      }
    }
    out.append(replacement);
  }

  // `Regex::replacen`: the first `limit` matches replaced, every match when `limit` is 0.
  [[nodiscard]] std::string replacen(std::string_view haystack, std::size_t limit,
                                     std::string_view replacement) const {
    // Without a `$` nothing expands, and only the match itself is asked for.
    const bool expands = replacement.contains('$');
    std::vector<std::string_view> groups(
        expands ? static_cast<std::size_t>(re2->NumberOfCapturingGroups()) + 1 : 1);
    Cursor cursor;
    std::string out;
    std::size_t last_match = 0;
    bool replaced = false;
    for (std::size_t i = 0; advance(haystack, cursor, groups); ++i) {
      replaced = true;
      const Match found = match_of(haystack, groups[0]);
      out.append(haystack.substr(last_match, found.start - last_match));
      if (expands) {
        interpolate(replacement, groups, out);
      } else {
        out.append(replacement);
      }
      last_match = found.end;
      if (limit > 0 && i >= limit - 1) {
        break;
      }
    }
    if (!replaced) {
      return std::string{haystack};
    }
    out.append(haystack.substr(last_match));
    return out;
  }
};

namespace {

// A haystack that RE2 can tell from no text: an empty view with no data becomes a view of "".
std::string_view normalised(std::string_view haystack) {
  return haystack.data() == nullptr ? std::string_view{""} : haystack;
}

} // namespace

std::expected<Regex, Error> Regex::compile(std::string_view pattern, std::size_t size_limit) {
  auto hir = parse(pattern);
  if (!hir) {
    return std::unexpected{std::move(hir.error())};
  }
  // The crate turns a pattern away when its NFA, counted as `nfa_memory_usage` counts it, passes
  // the limit. RE2 counts programs otherwise and takes bigger ones, so its own limit would let
  // through patterns the crate refuses. Refuse those here, and the patterns within the last 4 KiB
  // below the limit, in case the count falls a few states short.
  const std::size_t gate = size_limit > SIZE_MARGIN ? size_limit - SIZE_MARGIN : 0;
  if (nfa_memory_usage(*hir, gate) > gate) {
    Error::Refused refused{
        .construct =
            "a compiled size that may exceed the limit of " + std::to_string(size_limit) + " bytes",
        .offset = 0,
    };
    return std::unexpected{Error{std::move(refused)}};
  }

  Translation translation;
  write_node(*hir, Place::Top, translation);

  RE2::Options options;
  options.set_log_errors(false);
  options.set_longest_match(false);
  options.set_max_mem(static_cast<std::int64_t>(size_limit));
  auto re2 = std::make_unique<const RE2>(translation.text, options);
  if (!re2->ok()) {
    // The crate accepts the pattern (the count above is under the limit), so this is a pattern
    // the port cannot run, not one the crate refuses.
    Error::Refused refused{
        .construct = "a construct RE2 cannot compile (" + re2->error() + ")",
        .offset = 0,
    };
    return std::unexpected{Error{std::move(refused)}};
  }

  auto impl = std::make_shared<Impl>(Impl{
      .pattern = std::string{pattern},
      .hir = std::move(*hir),
      .re2 = std::move(re2),
      .re2_group = {},
      .names = {},
  });
  if (!translation.captures.empty()) {
    impl->re2_group.assign(std::size_t{*std::ranges::max_element(translation.captures)} + 1, 0);
  }
  for (std::size_t group = 0; group < translation.captures.size(); ++group) {
    impl->re2_group[translation.captures[group]] = group + 1;
  }
  for (auto& [name, index] : translation.names) {
    impl->names.emplace(std::move(name), impl->re2_group[index]);
  }
  return Regex{std::move(impl)};
}

std::string_view Regex::as_str() const& { return impl_->pattern; }

const Hir& Regex::hir() const& { return impl_->hir; }

std::optional<Match> Regex::find(std::string_view haystack) const {
  haystack = normalised(haystack);
  std::string_view whole;
  if (!impl_->search(haystack, 0, std::span{&whole, 1})) {
    return std::nullopt;
  }
  return match_of(haystack, whole);
}

std::vector<Match> Regex::find_iter(std::string_view haystack) const {
  haystack = normalised(haystack);
  std::vector<Match> matches;
  Cursor cursor;
  std::string_view whole;
  while (impl_->advance(haystack, cursor, std::span{&whole, 1})) {
    matches.push_back(match_of(haystack, whole));
  }
  return matches;
}

std::string Regex::replace(std::string_view text, std::string_view replacement) const {
  return impl_->replacen(normalised(text), 1, replacement);
}

std::string Regex::replace_all(std::string_view text, std::string_view replacement) const {
  return impl_->replacen(normalised(text), 0, replacement);
}

} // namespace eros::llm::regex
