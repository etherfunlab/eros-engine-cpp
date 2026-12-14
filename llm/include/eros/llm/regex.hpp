// SPDX-License-Identifier: MIT
#pragma once

// The regular-expression subset (stage 2 spec, "Regular expressions"): a parser that turns a
// pattern into the HIR `regex_syntax::parse` 0.8.11 builds, with its smart constructors and
// properties, for the patterns the subset grammar admits. Invalid patterns get regex-syntax's
// error text byte for byte; the first construct outside the subset stops parsing with `Refused`.
// `Regex` matches such a pattern on RE2 and iterates and replaces as the `regex` crate 1.13.1 does.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::regex {

struct Error {
  // regex-syntax's formatted error (`regex_syntax::Error`'s Display).
  struct Syntax {
    std::string text;
    bool operator==(const Syntax&) const = default;
  };
  // The compiled program exceeds the size limit (`regex::Error::CompiledTooBig`), as the crate
  // reports it; `Regex::compile` refuses such a pattern with `Refused` instead.
  struct CompiledTooBig {
    std::size_t limit;
    bool operator==(const CompiledTooBig&) const = default;
  };
  // A construct outside the subset, and the byte offset where it starts.
  struct Refused {
    std::string construct;
    std::size_t offset;
    bool operator==(const Refused&) const = default;
  };
  std::variant<Syntax, CompiledTooBig, Refused> value;
  bool operator==(const Error&) const = default;
};

std::string to_string(const Error& error);

// The look-around assertions the subset reaches, in regex-syntax's bit order.
enum class Look : std::uint8_t { Start, End, StartLF, EndLF };

class LookSet {
public:
  LookSet() = default;

  [[nodiscard]] static LookSet empty() { return LookSet{}; }
  [[nodiscard]] static LookSet full() { return LookSet{~std::uint32_t{0}}; }
  [[nodiscard]] static LookSet singleton(Look look) { return LookSet{bit(look)}; }

  [[nodiscard]] bool contains(Look look) const { return (bits_ & bit(look)) != 0; }
  [[nodiscard]] bool is_empty() const { return bits_ == 0; }
  void set_union(LookSet other) { bits_ |= other.bits_; }
  void set_intersect(LookSet other) { bits_ &= other.bits_; }

  bool operator==(const LookSet&) const = default;

private:
  explicit LookSet(std::uint32_t bits) : bits_{bits} {}
  static std::uint32_t bit(Look look) { return std::uint32_t{1} << static_cast<unsigned>(look); }

  std::uint32_t bits_ = 0;
};

// A closed range of code points. Ranges never start or end on a surrogate.
using ClassUnicodeRange = std::pair<char32_t, char32_t>;

// A set of code points kept as sorted, non-overlapping, non-adjacent ranges (regex-syntax's
// `IntervalSet` over `char`: adjacency is by code-point value, so `U+D7FF` and `U+E000` stay two
// ranges unless a negation joined them).
class ClassUnicode {
public:
  ClassUnicode() = default;
  explicit ClassUnicode(std::vector<ClassUnicodeRange> ranges);

  void push(ClassUnicodeRange range);
  void union_(const ClassUnicode& other);
  void negate();

  [[nodiscard]] std::span<const ClassUnicodeRange> ranges() const { return ranges_; }
  // The UTF-8 length of the shortest and longest code point; `nullopt` for the empty class.
  [[nodiscard]] std::optional<std::size_t> minimum_len() const;
  [[nodiscard]] std::optional<std::size_t> maximum_len() const;
  // The UTF-8 bytes of the only code point, when the class holds exactly one.
  [[nodiscard]] std::optional<std::string> literal() const;

  bool operator==(const ClassUnicode&) const = default;

private:
  void canonicalize();

  std::vector<ClassUnicodeRange> ranges_;
};

// The two forms `.` takes in the subset.
enum class Dot : std::uint8_t { AnyChar, AnyCharExceptLF };

struct Properties {
  std::optional<std::size_t> minimum_len = std::nullopt;
  std::optional<std::size_t> maximum_len = std::nullopt;
  LookSet look_set = LookSet::empty();
  LookSet look_set_prefix = LookSet::empty();
  LookSet look_set_suffix = LookSet::empty();
  std::size_t explicit_captures_len = 0;
  bool operator==(const Properties&) const = default;
};

class Hir {
public:
  struct Empty {
    bool operator==(const Empty&) const = default;
  };
  struct Literal {
    std::string _0;
    bool operator==(const Literal&) const = default;
  };
  struct Repetition {
    std::uint32_t min = 0;
    std::optional<std::uint32_t> max;
    bool greedy = true;
    std::shared_ptr<const Hir> sub;
    bool operator==(const Repetition& other) const;
  };
  struct Capture {
    std::uint32_t index = 0;
    std::optional<std::string> name;
    std::shared_ptr<const Hir> sub;
    bool operator==(const Capture& other) const;
  };
  struct Concat {
    std::vector<Hir> _0;
    bool operator==(const Concat&) const = default;
  };
  struct Alternation {
    std::vector<Hir> _0;
    bool operator==(const Alternation&) const = default;
  };
  // `HirKind`; the class of the empty set is `Hir::fail()`.
  using Kind =
      std::variant<Empty, Literal, ClassUnicode, Look, Repetition, Capture, Concat, Alternation>;

  // The smart constructors of `hir/mod.rs`, with its simplifications.
  [[nodiscard]] static Hir empty();
  [[nodiscard]] static Hir fail();
  [[nodiscard]] static Hir literal(std::string bytes);
  [[nodiscard]] static Hir class_(ClassUnicode cls);
  [[nodiscard]] static Hir look(Look look);
  [[nodiscard]] static Hir repetition(Repetition rep);
  [[nodiscard]] static Hir capture(Capture capture);
  [[nodiscard]] static Hir concat(std::vector<Hir> subs);
  [[nodiscard]] static Hir alternation(std::vector<Hir> subs);
  [[nodiscard]] static Hir dot(Dot dot);

  [[nodiscard]] const Kind& kind() const { return kind_; }
  [[nodiscard]] const Properties& properties() const { return props_; }

  bool operator==(const Hir& other) const { return kind_ == other.kind_; }

private:
  Hir(Kind kind, Properties props) : kind_{std::move(kind)}, props_{props} {}

  Kind kind_;
  Properties props_;
};

// `regex_syntax::parse` over the subset.
std::expected<Hir, Error> parse(std::string_view pattern);

// The default `size_limit` of regex 1.13.1 (`nfa_size_limit`), in bytes.
inline constexpr std::size_t DEFAULT_SIZE_LIMIT = std::size_t{10} * (std::size_t{1} << 20U);

// A match: the byte offsets of its start and end in the haystack.
struct Match {
  std::size_t start;
  std::size_t end;
  bool operator==(const Match&) const = default;
};

// A compiled pattern of the subset. Copies share one immutable program and may be used from any
// number of threads. Haystacks are valid UTF-8, as Rust's `&str` is.
class Regex {
public:
  // `Regex::new` under `size_limit`. The pattern is parsed first, so a syntax error or a construct
  // outside the subset comes back as `parse` gives it. A pattern the crate might turn away as too
  // big is `Refused`: its NFA, counted as the crate counts it, passes `size_limit` less a
  // thirty-second. So is a pattern RE2 cannot compile, such as nested counts whose product passes
  // 1000. No pattern the crate refuses as too big compiles here; `CompiledTooBig` is never
  // returned, as the port cannot prove the crate's verdict on a pattern RE2 turns away.
  static std::expected<Regex, Error> compile(std::string_view pattern,
                                             std::size_t size_limit = DEFAULT_SIZE_LIMIT);

  // The pattern as given to `compile`.
  [[nodiscard]] std::string_view as_str() const&;
  std::string_view as_str() && = delete;
  // The pattern's syntax tree.
  [[nodiscard]] const Hir& hir() const&;
  const Hir& hir() && = delete;

  // `Regex::find`: the leftmost-first match.
  [[nodiscard]] std::optional<Match> find(std::string_view haystack) const;
  // `Regex::find_iter` collected: the non-overlapping matches in order. After a match, an empty
  // match at the same offset is skipped by advancing one byte; an empty match never splits a
  // UTF-8 sequence.
  [[nodiscard]] std::vector<Match> find_iter(std::string_view haystack) const;
  // `Regex::replace` and `replace_all` with a `&str` replacement: one match or every match is
  // replaced; a replacement holding `$` expands `$n`, `${n}`, `$name`, `${name}` and `$$`, an
  // unknown group giving nothing.
  [[nodiscard]] std::string replace(std::string_view text, std::string_view replacement) const;
  [[nodiscard]] std::string replace_all(std::string_view text, std::string_view replacement) const;

private:
  struct Impl;
  explicit Regex(std::shared_ptr<const Impl> impl) : impl_{std::move(impl)} {}

  std::shared_ptr<const Impl> impl_;
};

} // namespace eros::llm::regex
