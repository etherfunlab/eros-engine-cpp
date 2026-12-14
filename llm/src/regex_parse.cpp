// SPDX-License-Identifier: MIT
// `regex_syntax::parse` 0.8.11 over the regular-expression subset: the concrete syntax parser of
// `ast/parse.rs` (its error detection, spans and the nest limit), the translation of
// `hir/translate.rs`, and the error formatter of `error.rs`. The syntax tree is internal: a flat
// arena of nodes, so that neither building nor dropping a deeply nested pattern recurses.

#include "eros/core/text.hpp"
#include "eros/llm/regex.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::regex {

namespace {

struct UnicodeClassName {
  std::string_view name;
  std::span<const ClassUnicodeRange> ranges;
};

#include "regex_unicode_tables.inc"

constexpr std::uint32_t NEST_LIMIT = 250;
// RE2's repetition cap: a count above it is outside the subset.
constexpr std::uint32_t MAX_COUNT = 1000;

struct Position {
  Position() = default;
  Position(std::size_t offset, std::size_t line, std::size_t column)
      : offset{offset}, line{line}, column{column} {}

  std::size_t offset = 0;
  std::size_t line = 1;
  std::size_t column = 1;
};

struct Span {
  Span() = default;
  Span(Position start, Position end) : start{start}, end{end} {}

  Position start;
  Position end;

  [[nodiscard]] bool is_one_line() const { return start.line == end.line; }
  [[nodiscard]] Span with_end(Position pos) const { return Span{start, pos}; }
};

// `Span`'s order: by start, then end offset.
std::pair<std::size_t, std::size_t> span_key(const Span& span) {
  return {span.start.offset, span.end.offset};
}

Span splat(Position pos) { return Span{pos, pos}; }

// The `ast::ErrorKind`s the subset grammar reaches.
enum class ErrorKind : std::uint8_t {
  CaptureLimitExceeded,
  ClassEscapeInvalid,
  ClassRangeInvalid,
  ClassRangeLiteral,
  ClassUnclosed,
  DecimalEmpty,
  DecimalInvalid,
  EscapeUnexpectedEof,
  EscapeUnrecognized,
  FlagDanglingNegation,
  FlagDuplicate,
  FlagRepeatedNegation,
  FlagUnexpectedEof,
  FlagUnrecognized,
  GroupNameDuplicate,
  GroupNameEmpty,
  GroupNameInvalid,
  GroupNameUnexpectedEof,
  GroupUnclosed,
  GroupUnopened,
  NestLimitExceeded,
  RepetitionCountInvalid,
  RepetitionCountDecimalEmpty,
  RepetitionCountUnclosed,
  RepetitionMissing,
  UnicodeClassInvalid,
  UnsupportedBackreference,
  UnsupportedLookAround,
};

// `ast::ErrorKind`'s Display.
std::string message(ErrorKind kind) {
  switch (kind) {
  case ErrorKind::CaptureLimitExceeded:
    return "exceeded the maximum number of capturing groups (" +
           std::to_string(std::numeric_limits<std::uint32_t>::max()) + ")";
  case ErrorKind::ClassEscapeInvalid:
    return "invalid escape sequence found in character class";
  case ErrorKind::ClassRangeInvalid:
    return "invalid character class range, the start must be <= the end";
  case ErrorKind::ClassRangeLiteral:
    return "invalid range boundary, must be a literal";
  case ErrorKind::ClassUnclosed:
    return "unclosed character class";
  case ErrorKind::DecimalEmpty:
    return "decimal literal empty";
  case ErrorKind::DecimalInvalid:
    return "decimal literal invalid";
  case ErrorKind::EscapeUnexpectedEof:
    return "incomplete escape sequence, reached end of pattern prematurely";
  case ErrorKind::EscapeUnrecognized:
    return "unrecognized escape sequence";
  case ErrorKind::FlagDanglingNegation:
    return "dangling flag negation operator";
  case ErrorKind::FlagDuplicate:
    return "duplicate flag";
  case ErrorKind::FlagRepeatedNegation:
    return "flag negation operator repeated";
  case ErrorKind::FlagUnexpectedEof:
    return "expected flag but got end of regex";
  case ErrorKind::FlagUnrecognized:
    return "unrecognized flag";
  case ErrorKind::GroupNameDuplicate:
    return "duplicate capture group name";
  case ErrorKind::GroupNameEmpty:
    return "empty capture group name";
  case ErrorKind::GroupNameInvalid:
    return "invalid capture group character";
  case ErrorKind::GroupNameUnexpectedEof:
    return "unclosed capture group name";
  case ErrorKind::GroupUnclosed:
    return "unclosed group";
  case ErrorKind::GroupUnopened:
    return "unopened group";
  case ErrorKind::NestLimitExceeded:
    return "exceed the maximum number of nested parentheses/brackets (" +
           std::to_string(NEST_LIMIT) + ")";
  case ErrorKind::RepetitionCountInvalid:
    return "invalid repetition count range, the start must be <= the end";
  case ErrorKind::RepetitionCountDecimalEmpty:
    return "repetition quantifier expects a valid decimal";
  case ErrorKind::RepetitionCountUnclosed:
    return "unclosed counted repetition";
  case ErrorKind::RepetitionMissing:
    return "repetition operator missing expression";
  case ErrorKind::UnicodeClassInvalid:
    return "invalid Unicode character class";
  case ErrorKind::UnsupportedBackreference:
    return "backreferences are not supported";
  case ErrorKind::UnsupportedLookAround:
    return "look-around, including look-ahead and look-behind, is not supported";
  }
  throw std::logic_error("unknown regex error kind");
}

struct SyntaxError {
  ErrorKind kind;
  Span span;
  std::optional<Span> aux;
};

using Failure = std::variant<SyntaxError, Error::Refused>;
template <class T> using Result = std::expected<T, Failure>;

// --- The formatter of `error.rs` ---

// Rust's `str::lines`: split at `\n`, a `\r` before it dropped, no last empty line.
std::vector<std::string_view> lines(std::string_view text) {
  std::vector<std::string_view> out;
  while (!text.empty()) {
    const std::size_t nl = text.find('\n');
    std::string_view line = text.substr(0, nl);
    if (nl == std::string_view::npos) {
      out.push_back(line);
      break;
    }
    if (line.ends_with('\r')) {
      line.remove_suffix(1);
    }
    out.push_back(line);
    text.remove_prefix(nl + 1);
  }
  return out;
}

std::string format_error(std::string_view pattern, const SyntaxError& err) {
  const std::vector<std::string_view> pattern_lines = lines(pattern);
  std::size_t line_count = pattern_lines.size();
  // A span can sit just after a last `\n`, on a line `lines` does not yield.
  if (pattern.ends_with('\n')) {
    ++line_count;
  }
  const std::size_t width = line_count <= 1 ? 0 : std::to_string(line_count).size();
  std::vector<std::vector<Span>> by_line(line_count);
  std::vector<Span> multi_line;
  const auto add = [&](const Span& span) {
    if (span.is_one_line()) {
      std::vector<Span>& spans = by_line.at(span.start.line - 1);
      spans.push_back(span);
      std::ranges::sort(spans, {}, span_key);
    } else {
      multi_line.push_back(span);
      std::ranges::sort(multi_line, {}, span_key);
    }
  };
  add(err.span);
  if (err.aux) {
    add(*err.aux);
  }
  const std::size_t padding = width == 0 ? 4 : 2 + width;
  std::string notated;
  for (std::size_t i = 0; i < pattern_lines.size(); ++i) {
    if (width > 0) {
      const std::string n = std::to_string(i + 1);
      notated.append(width - n.size(), ' ');
      notated += n;
      notated += ": ";
    } else {
      notated += "    ";
    }
    notated += pattern_lines[i];
    notated += '\n';
    if (!by_line[i].empty()) {
      std::string notes(padding, ' ');
      std::size_t pos = 0;
      for (const Span& span : by_line[i]) {
        for (; pos < span.start.column - 1; ++pos) {
          notes += ' ';
        }
        const std::size_t note_len =
            span.end.column > span.start.column ? span.end.column - span.start.column : 0;
        notes.append(std::max<std::size_t>(1, note_len), '^');
        pos += std::max<std::size_t>(1, note_len);
      }
      notated += notes;
      notated += '\n';
    }
  }
  std::string text = "regex parse error:\n";
  if (pattern.contains('\n')) {
    const std::string divider(79, '~');
    text += divider + "\n" + notated + divider + "\n";
    if (!multi_line.empty()) {
      std::string notes;
      for (const Span& span : multi_line) {
        if (!notes.empty()) {
          notes += '\n';
        }
        notes += "on line " + std::to_string(span.start.line) + " (column " +
                 std::to_string(span.start.column) + ") through line " +
                 std::to_string(span.end.line) + " (column " + std::to_string(span.end.column - 1) +
                 ")";
      }
      text += notes + "\n";
    }
  } else {
    text += notated;
  }
  return text + "error: " + message(err.kind);
}

// --- The syntax tree ---

enum class AssertionKind : std::uint8_t { StartLine, EndLine, StartText, EndText };

// The `s` and `m` flags a group or a flag directive sets: unset, enabled or disabled.
struct Flags {
  std::optional<bool> multi_line = std::nullopt;
  std::optional<bool> dot_matches_new_line = std::nullopt;
};

struct EmptyNode {};
struct FlagsNode {
  Flags flags;
};
struct LiteralNode {
  char32_t c;
};
struct DotNode {};
struct AssertionNode {
  AssertionKind kind;
};
// A Perl, Unicode or bracketed class, already resolved to its code points (no flag of the subset
// changes them). A bracketed class counts one level towards the nest limit, and its union of items
// one more when it holds two or more.
struct ClassNode {
  ClassUnicode cls;
  bool bracketed = false;
  std::optional<Span> union_span = std::nullopt;
};
struct RepetitionNode {
  std::uint32_t min;
  std::optional<std::uint32_t> max;
  bool greedy;
  std::size_t sub;
};
struct GroupNode {
  enum class Kind : std::uint8_t { CaptureIndex, CaptureName, NonCapturing };
  Kind kind;
  std::uint32_t index = 0;
  std::string name;
  Flags flags{};
  std::size_t sub = 0;
};
struct AlternationNode {
  std::vector<std::size_t> asts;
};
struct ConcatNode {
  std::vector<std::size_t> asts;
};

struct Node {
  Span span;
  std::variant<EmptyNode, FlagsNode, LiteralNode, DotNode, AssertionNode, ClassNode, RepetitionNode,
               GroupNode, AlternationNode, ConcatNode>
      kind;
};

// A concatenation being built, and the parser's stack of groups and alternations.
struct Concat {
  Span span;
  std::vector<std::size_t> asts;
};
struct GroupFrame {
  Concat concat;
  GroupNode group;
  Span span;
};
struct AlternationFrame {
  Span span;
  std::vector<std::size_t> asts;
};
using GroupState = std::variant<GroupFrame, AlternationFrame>;

// A primitive: a literal, an assertion, `.`, or a Perl or Unicode class.
struct Primitive {
  enum class Kind : std::uint8_t { Literal, Assertion, Dot, Class };
  Kind kind;
  Span span;
  char32_t c = 0;
  AssertionKind assertion = AssertionKind::StartLine;
  ClassUnicode cls;
};

// A union of class items being built, with its span. The ranges are gathered as they come and
// made a class once, sorted and merged, at the closing bracket: the set regex-syntax's
// `IntervalSet::push` builds one range at a time.
struct ClassUnion {
  Span span;
  std::size_t items = 0;
  std::vector<ClassUnicodeRange> ranges;

  void push(const Span& item_span) {
    if (items == 0) {
      span.start = item_span.start;
    }
    span.end = item_span.end;
    ++items;
  }
};

bool is_meta_character(char32_t c) {
  return std::u32string_view{U"\\.+*?()|[]{}^$#&-~"}.contains(c);
}

bool is_escapeable_character(char32_t c) {
  if (is_meta_character(c)) {
    return true;
  }
  if (c >= 0x80) {
    return false;
  }
  const bool alnum =
      (c >= U'0' && c <= U'9') || (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z');
  return !alnum && c != U'<' && c != U'>';
}

bool is_ascii_alpha(char32_t c) { return (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z'); }
bool is_ascii_digit(char32_t c) { return c >= U'0' && c <= U'9'; }

std::span<const ClassUnicodeRange> unicode_class(std::string_view name) {
  for (const UnicodeClassName& entry : UNICODE_CLASS_NAMES) {
    if (entry.name == name) {
      return entry.ranges;
    }
  }
  return {};
}

ClassUnicode class_of(std::span<const ClassUnicodeRange> ranges, bool negated) {
  ClassUnicode cls{{ranges.begin(), ranges.end()}};
  if (negated) {
    cls.negate();
  }
  return cls;
}

class Parser {
public:
  explicit Parser(std::string_view pattern) : pattern_{pattern} {}

  // The whole pattern as a tree (the index of its root in `nodes`), checked against the nest
  // limit.
  Result<std::size_t> parse();

  [[nodiscard]] const Node& node(std::size_t index) const { return nodes_[index]; }

private:
  // --- Position ---
  [[nodiscard]] bool is_eof() const { return pos_.offset == pattern_.size(); }
  [[nodiscard]] char32_t char_at(std::size_t offset) const {
    std::size_t at = offset;
    return core::next_char(pattern_, at);
  }
  [[nodiscard]] char32_t ch() const { return char_at(pos_.offset); }
  [[nodiscard]] Span span() const { return splat(pos_); }

  [[nodiscard]] Position next_position() const {
    std::size_t next = pos_.offset;
    const char32_t c = core::next_char(pattern_, next);
    if (c == U'\n') {
      return Position{next, pos_.line + 1, 1};
    }
    return Position{next, pos_.line, pos_.column + 1};
  }

  // The span of the current character.
  [[nodiscard]] Span span_char() const { return Span{pos_, next_position()}; }

  // Moves to the next character; false when that is the end of the pattern (or already was).
  bool bump() {
    if (is_eof()) {
      return false;
    }
    pos_ = next_position();
    return !is_eof();
  }

  bool bump_if(std::string_view prefix) {
    if (!pattern_.substr(pos_.offset).starts_with(prefix)) {
      return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
      bump();
    }
    return true;
  }

  [[nodiscard]] std::optional<char32_t> peek() const {
    if (is_eof()) {
      return std::nullopt;
    }
    const std::size_t next = next_position().offset;
    if (next == pattern_.size()) {
      return std::nullopt;
    }
    return char_at(next);
  }

  [[nodiscard]] std::string_view source(std::size_t from) const {
    return pattern_.substr(from, pos_.offset - from);
  }

  static std::unexpected<Failure> error(Span span, ErrorKind kind,
                                        std::optional<Span> aux = std::nullopt) {
    return std::unexpected<Failure>{SyntaxError{.kind = kind, .span = span, .aux = aux}};
  }
  static std::unexpected<Failure> refuse(std::string construct, std::size_t offset) {
    return std::unexpected<Failure>{
        Error::Refused{.construct = std::move(construct), .offset = offset}};
  }

  std::size_t add(Span span, decltype(Node::kind) kind) {
    nodes_.push_back(Node{.span = span, .kind = std::move(kind)});
    return nodes_.size() - 1;
  }

  [[nodiscard]] bool is_empty_or_flags(std::size_t index) const {
    const auto& kind = nodes_[index].kind;
    return std::holds_alternative<EmptyNode>(kind) || std::holds_alternative<FlagsNode>(kind);
  }

  std::size_t concat_into_ast(Concat concat) {
    if (concat.asts.empty()) {
      return add(concat.span, EmptyNode{});
    }
    if (concat.asts.size() == 1) {
      return concat.asts.front();
    }
    return add(concat.span, ConcatNode{std::move(concat.asts)});
  }

  std::size_t alternation_into_ast(AlternationFrame alt) {
    if (alt.asts.empty()) {
      return add(alt.span, EmptyNode{});
    }
    if (alt.asts.size() == 1) {
      return alt.asts.front();
    }
    return add(alt.span, AlternationNode{std::move(alt.asts)});
  }

  // --- Groups and alternations ---
  Concat push_alternate(Concat concat);
  Result<Concat> push_group(Concat concat);
  Result<Concat> pop_group(Concat group_concat);
  Result<std::size_t> pop_group_end(Concat concat);
  Result<std::variant<FlagsNode, GroupNode>> parse_group(Span& group_span);
  Result<std::string> parse_capture_name(Span& name_span);
  Result<Flags> parse_flags();
  Result<std::uint32_t> next_capture_index(Span span);

  // --- Repetitions ---
  Result<Concat> parse_uncounted_repetition(Concat concat, std::uint32_t min,
                                            std::optional<std::uint32_t> max);
  Result<Concat> parse_counted_repetition(Concat concat);
  Result<std::uint32_t> parse_decimal();

  // --- Primitives and classes ---
  Result<Primitive> parse_primitive();
  Result<Primitive> parse_escape();
  Result<ClassUnicode> parse_unicode_class(Position start);
  Primitive parse_perl_class();
  Result<std::size_t> parse_set_class();
  Result<void> parse_set_class_range(ClassUnion& items, const Span& set_span);
  Result<Primitive> parse_set_class_item();

  // --- The nest limit ---
  [[nodiscard]] std::optional<SyntaxError> check_nest(std::size_t index, std::uint32_t depth) const;

  std::string_view pattern_;
  Position pos_;
  std::uint32_t capture_index_ = 0;
  std::vector<GroupState> stack_group_;
  // Capture names and their spans, by name (regex-syntax's `capture_names`, a sorted `Vec`).
  std::map<std::string, Span, std::less<>> capture_names_;
  std::vector<Node> nodes_;
};

Result<std::size_t> Parser::parse() {
  Concat concat{.span = span(), .asts = {}};
  while (!is_eof()) {
    switch (ch()) {
    case U'(': {
      auto next = push_group(std::move(concat));
      if (!next) {
        return std::unexpected{next.error()};
      }
      concat = std::move(*next);
      break;
    }
    case U')': {
      auto next = pop_group(std::move(concat));
      if (!next) {
        return std::unexpected{next.error()};
      }
      concat = std::move(*next);
      break;
    }
    case U'|':
      concat = push_alternate(std::move(concat));
      break;
    case U'[': {
      auto cls = parse_set_class();
      if (!cls) {
        return std::unexpected{cls.error()};
      }
      concat.asts.push_back(*cls);
      break;
    }
    case U'?':
    case U'*':
    case U'+': {
      const char32_t op = ch();
      const std::uint32_t min = op == U'+' ? 1 : 0;
      const std::optional<std::uint32_t> max =
          op == U'?' ? std::optional<std::uint32_t>{1} : std::nullopt;
      auto next = parse_uncounted_repetition(std::move(concat), min, max);
      if (!next) {
        return std::unexpected{next.error()};
      }
      concat = std::move(*next);
      break;
    }
    case U'{': {
      auto next = parse_counted_repetition(std::move(concat));
      if (!next) {
        return std::unexpected{next.error()};
      }
      concat = std::move(*next);
      break;
    }
    default: {
      auto prim = parse_primitive();
      if (!prim) {
        return std::unexpected{prim.error()};
      }
      switch (prim->kind) {
      case Primitive::Kind::Literal:
        concat.asts.push_back(add(prim->span, LiteralNode{prim->c}));
        break;
      case Primitive::Kind::Assertion:
        concat.asts.push_back(add(prim->span, AssertionNode{prim->assertion}));
        break;
      case Primitive::Kind::Dot:
        concat.asts.push_back(add(prim->span, DotNode{}));
        break;
      case Primitive::Kind::Class:
        concat.asts.push_back(add(prim->span, ClassNode{.cls = std::move(prim->cls)}));
        break;
      }
    }
    }
  }
  auto root = pop_group_end(std::move(concat));
  if (!root) {
    return root;
  }
  if (auto err = check_nest(*root, 0)) {
    return std::unexpected<Failure>{*err};
  }
  return root;
}

Concat Parser::push_alternate(Concat concat) {
  concat.span.end = pos_;
  const Position start = concat.span.start;
  const std::size_t ast = concat_into_ast(std::move(concat));
  if (!stack_group_.empty()) {
    if (auto* alt = std::get_if<AlternationFrame>(&stack_group_.back())) {
      alt->asts.push_back(ast);
      bump();
      return Concat{.span = span(), .asts = {}};
    }
  }
  stack_group_.emplace_back(AlternationFrame{.span = Span{start, pos_}, .asts = {ast}});
  bump();
  return Concat{.span = span(), .asts = {}};
}

Result<Concat> Parser::push_group(Concat concat) {
  Span group_span;
  auto parsed = parse_group(group_span);
  if (!parsed) {
    return std::unexpected{parsed.error()};
  }
  if (auto* flags = std::get_if<FlagsNode>(&*parsed)) {
    concat.asts.push_back(add(group_span, *flags));
    return concat;
  }
  stack_group_.emplace_back(GroupFrame{
      .concat = std::move(concat),
      .group = std::get<GroupNode>(std::move(*parsed)),
      .span = group_span,
  });
  return Concat{.span = span(), .asts = {}};
}

Result<Concat> Parser::pop_group(Concat group_concat) {
  if (stack_group_.empty()) {
    return error(span_char(), ErrorKind::GroupUnopened);
  }
  std::optional<AlternationFrame> alt;
  if (auto* top = std::get_if<AlternationFrame>(&stack_group_.back())) {
    alt = std::move(*top);
    stack_group_.pop_back();
    if (stack_group_.empty() || !std::holds_alternative<GroupFrame>(stack_group_.back())) {
      return error(span_char(), ErrorKind::GroupUnopened);
    }
  }
  GroupFrame frame = std::get<GroupFrame>(std::move(stack_group_.back()));
  stack_group_.pop_back();
  group_concat.span.end = pos_;
  bump();
  frame.span.end = pos_;
  if (alt) {
    alt->span.end = group_concat.span.end;
    alt->asts.push_back(concat_into_ast(std::move(group_concat)));
    frame.group.sub = alternation_into_ast(std::move(*alt));
  } else {
    frame.group.sub = concat_into_ast(std::move(group_concat));
  }
  frame.concat.asts.push_back(add(frame.span, std::move(frame.group)));
  return std::move(frame.concat);
}

Result<std::size_t> Parser::pop_group_end(Concat concat) {
  concat.span.end = pos_;
  std::size_t ast = 0;
  if (stack_group_.empty()) {
    ast = concat_into_ast(std::move(concat));
  } else if (auto* alt = std::get_if<AlternationFrame>(&stack_group_.back())) {
    alt->span.end = pos_;
    alt->asts.push_back(concat_into_ast(std::move(concat)));
    ast = add(alt->span, AlternationNode{std::move(alt->asts)});
    stack_group_.pop_back();
  } else {
    return error(std::get<GroupFrame>(stack_group_.back()).span, ErrorKind::GroupUnclosed);
  }
  // Two alternations are never adjacent on the stack, so anything left is an open group.
  if (!stack_group_.empty()) {
    return error(std::get<GroupFrame>(stack_group_.back()).span, ErrorKind::GroupUnclosed);
  }
  return ast;
}

Result<std::variant<FlagsNode, GroupNode>> Parser::parse_group(Span& group_span) {
  const Span open_span = span_char();
  bump();
  if (bump_if("?=") || bump_if("?!") || bump_if("?<=") || bump_if("?<!")) {
    return error(Span{open_span.start, pos_}, ErrorKind::UnsupportedLookAround);
  }
  const Span inner_span = span();
  group_span = open_span;
  if (bump_if("?P<") || bump_if("?<")) {
    auto index = next_capture_index(open_span);
    if (!index) {
      return std::unexpected{index.error()};
    }
    Span name_span;
    auto name = parse_capture_name(name_span);
    if (!name) {
      return std::unexpected{name.error()};
    }
    return GroupNode{.kind = GroupNode::Kind::CaptureName, .index = *index, .name = *name};
  }
  if (bump_if("?")) {
    if (is_eof()) {
      return error(open_span, ErrorKind::GroupUnclosed);
    }
    auto flags = parse_flags();
    if (!flags) {
      return std::unexpected{flags.error()};
    }
    const char32_t char_end = ch();
    bump();
    if (char_end == U')') {
      if (!flags->multi_line && !flags->dot_matches_new_line) {
        // `(?)` is a repetition operator missing its argument. (Every flag the subset admits sets
        // `s` or `m`, so flags that set neither are the empty list.)
        return error(inner_span, ErrorKind::RepetitionMissing);
      }
      group_span = Span{open_span.start, pos_};
      return FlagsNode{*flags};
    }
    return GroupNode{.kind = GroupNode::Kind::NonCapturing, .name = {}, .flags = *flags};
  }
  auto index = next_capture_index(open_span);
  if (!index) {
    return std::unexpected{index.error()};
  }
  return GroupNode{.kind = GroupNode::Kind::CaptureIndex, .index = *index, .name = {}};
}

Result<std::uint32_t> Parser::next_capture_index(Span span) {
  if (capture_index_ == std::numeric_limits<std::uint32_t>::max()) {
    return error(span, ErrorKind::CaptureLimitExceeded);
  }
  return ++capture_index_;
}

Result<std::string> Parser::parse_capture_name(Span& name_span) {
  if (is_eof()) {
    return error(span(), ErrorKind::GroupNameUnexpectedEof);
  }
  const Position start = pos_;
  while (ch() != U'>') {
    const char32_t c = ch();
    if (c >= 0x80) {
      return refuse("a capture name outside [_A-Za-z][_A-Za-z0-9]*", pos_.offset);
    }
    const bool first = pos_.offset == start.offset;
    const bool valid = c == U'_' || is_ascii_alpha(c) ||
                       (!first && (c == U'.' || c == U'[' || c == U']' || is_ascii_digit(c)));
    if (!valid) {
      return error(span_char(), ErrorKind::GroupNameInvalid);
    }
    if (c == U'.' || c == U'[' || c == U']') {
      return refuse("a capture name outside [_A-Za-z][_A-Za-z0-9]*", pos_.offset);
    }
    if (!bump()) {
      break;
    }
  }
  const Position end = pos_;
  if (is_eof()) {
    return error(span(), ErrorKind::GroupNameUnexpectedEof);
  }
  bump();
  std::string name{pattern_.substr(start.offset, end.offset - start.offset)};
  if (name.empty()) {
    return error(splat(start), ErrorKind::GroupNameEmpty);
  }
  name_span = Span{start, end};
  if (const auto found = capture_names_.find(name); found != capture_names_.end()) {
    return error(name_span, ErrorKind::GroupNameDuplicate, found->second);
  }
  capture_names_.emplace(name, name_span);
  return name;
}

Result<Flags> Parser::parse_flags() {
  Flags flags;
  bool enable = true;
  // The items so far (a flag character, or `-` for the negation) and their spans, to find a
  // repeated one.
  std::vector<std::pair<char32_t, Span>> items;
  std::optional<Span> last_was_negation;
  while (ch() != U':' && ch() != U')') {
    const char32_t c = ch();
    if (c == U'-') {
      last_was_negation = span_char();
      enable = false;
    } else {
      last_was_negation.reset();
      switch (c) {
      case U'm':
        flags.multi_line = enable;
        break;
      case U's':
        flags.dot_matches_new_line = enable;
        break;
      case U'i':
      case U'U':
      case U'u':
      case U'R':
      case U'x':
        return refuse(std::string{"the flag "} + static_cast<char>(c), pos_.offset);
      default:
        return error(span_char(), ErrorKind::FlagUnrecognized);
      }
    }
    const auto original = std::ranges::find(items, c, &std::pair<char32_t, Span>::first);
    if (original != items.end()) {
      return error(span_char(),
                   c == U'-' ? ErrorKind::FlagRepeatedNegation : ErrorKind::FlagDuplicate,
                   original->second);
    }
    items.emplace_back(c, span_char());
    if (!bump()) {
      return error(span(), ErrorKind::FlagUnexpectedEof);
    }
  }
  if (last_was_negation) {
    return error(*last_was_negation, ErrorKind::FlagDanglingNegation);
  }
  if (items.empty()) {
    return Flags{};
  }
  return flags;
}

Result<Concat> Parser::parse_uncounted_repetition(Concat concat, std::uint32_t min,
                                                  std::optional<std::uint32_t> max) {
  if (concat.asts.empty() || is_empty_or_flags(concat.asts.back())) {
    return error(span(), ErrorKind::RepetitionMissing);
  }
  const std::size_t sub = concat.asts.back();
  concat.asts.pop_back();
  bool greedy = true;
  if (bump() && ch() == U'?') {
    greedy = false;
    bump();
  }
  concat.asts.push_back(add(nodes_[sub].span.with_end(pos_),
                            RepetitionNode{.min = min, .max = max, .greedy = greedy, .sub = sub}));
  return concat;
}

Result<Concat> Parser::parse_counted_repetition(Concat concat) {
  const Position start = pos_;
  if (concat.asts.empty() || is_empty_or_flags(concat.asts.back())) {
    return error(span(), ErrorKind::RepetitionMissing);
  }
  const std::size_t sub = concat.asts.back();
  concat.asts.pop_back();
  const auto unclosed = [&] {
    return error(Span{start, pos_}, ErrorKind::RepetitionCountUnclosed);
  };
  // `DecimalEmpty` reads `RepetitionCountDecimalEmpty` here.
  const auto specialize = [](Result<std::uint32_t> decimal) {
    if (!decimal) {
      if (auto* err = std::get_if<SyntaxError>(&decimal.error());
          err != nullptr && err->kind == ErrorKind::DecimalEmpty) {
        err->kind = ErrorKind::RepetitionCountDecimalEmpty;
      }
    }
    return decimal;
  };
  if (!bump()) {
    return unclosed();
  }
  const Result<std::uint32_t> count_start = specialize(parse_decimal());
  if (is_eof()) {
    return unclosed();
  }
  std::uint32_t min = 0;
  std::optional<std::uint32_t> max;
  if (ch() == U',') {
    if (!bump()) {
      return unclosed();
    }
    if (!count_start) {
      return std::unexpected{count_start.error()};
    }
    min = *count_start;
    if (ch() != U'}') {
      const Result<std::uint32_t> count_end = specialize(parse_decimal());
      if (!count_end) {
        return std::unexpected{count_end.error()};
      }
      max = *count_end;
    }
  } else {
    if (!count_start) {
      return std::unexpected{count_start.error()};
    }
    min = *count_start;
    max = min;
  }
  if (is_eof() || ch() != U'}') {
    return unclosed();
  }
  bool greedy = true;
  if (bump() && ch() == U'?') {
    greedy = false;
    bump();
  }
  const Span op_span{start, pos_};
  if (max && min > *max) {
    return error(op_span, ErrorKind::RepetitionCountInvalid);
  }
  if (min > MAX_COUNT || max.value_or(0) > MAX_COUNT) {
    return refuse("the counted repetition " + std::string{source(start.offset)}, start.offset);
  }
  concat.asts.push_back(add(nodes_[sub].span.with_end(pos_),
                            RepetitionNode{.min = min, .max = max, .greedy = greedy, .sub = sub}));
  return concat;
}

Result<std::uint32_t> Parser::parse_decimal() {
  while (!is_eof() && core::is_whitespace(ch())) {
    bump();
  }
  const Position start = pos_;
  std::uint64_t n = 0;
  bool overflow = false;
  while (!is_eof() && is_ascii_digit(ch())) {
    if (!overflow) {
      n = (n * 10) + (ch() - U'0');
      overflow = n > std::numeric_limits<std::uint32_t>::max();
    }
    bump();
  }
  const Span digits{start, pos_};
  while (!is_eof() && core::is_whitespace(ch())) {
    bump();
  }
  if (digits.start.offset == digits.end.offset) {
    return error(digits, ErrorKind::DecimalEmpty);
  }
  if (overflow) {
    return error(digits, ErrorKind::DecimalInvalid);
  }
  return static_cast<std::uint32_t>(n);
}

Result<Primitive> Parser::parse_primitive() {
  const char32_t c = ch();
  if (c == U'\\') {
    return parse_escape();
  }
  Primitive prim{.kind = Primitive::Kind::Literal, .span = span_char(), .c = c, .cls = {}};
  if (c == U'.') {
    prim.kind = Primitive::Kind::Dot;
  } else if (c == U'^' || c == U'$') {
    prim.kind = Primitive::Kind::Assertion;
    prim.assertion = c == U'^' ? AssertionKind::StartLine : AssertionKind::EndLine;
  }
  bump();
  return prim;
}

Result<Primitive> Parser::parse_escape() {
  const Position start = pos_;
  if (!bump()) {
    return error(Span{start, pos_}, ErrorKind::EscapeUnexpectedEof);
  }
  const char32_t c = ch();
  if (is_ascii_digit(c)) {
    // Octal is off, as `regex_syntax::parse` leaves it.
    return error(Span{start, span_char().end}, ErrorKind::UnsupportedBackreference);
  }
  if (c == U'x' || c == U'u' || c == U'U') {
    bump();
    return refuse(std::string{source(start.offset)}, start.offset);
  }
  if (c == U'p' || c == U'P') {
    auto cls = parse_unicode_class(start);
    if (!cls) {
      return std::unexpected{cls.error()};
    }
    return Primitive{.kind = Primitive::Kind::Class, .span = Span{start, pos_}, .cls = *cls};
  }
  if (c == U'd' || c == U's' || c == U'w' || c == U'D' || c == U'S' || c == U'W') {
    Primitive prim = parse_perl_class();
    prim.span.start = start;
    return prim;
  }
  bump();
  const Span escape_span{start, pos_};
  Primitive prim{.kind = Primitive::Kind::Literal, .span = escape_span, .c = c, .cls = {}};
  if (is_meta_character(c)) {
    return prim;
  }
  if (is_escapeable_character(c)) {
    return refuse(std::string{source(start.offset)}, start.offset);
  }
  switch (c) {
  case U't':
    prim.c = U'\t';
    return prim;
  case U'n':
    prim.c = U'\n';
    return prim;
  case U'r':
    prim.c = U'\r';
    return prim;
  case U'A':
  case U'z':
    prim.kind = Primitive::Kind::Assertion;
    prim.assertion = c == U'A' ? AssertionKind::StartText : AssertionKind::EndText;
    return prim;
  case U'a':
  case U'f':
  case U'v':
  case U'b':
  case U'B':
  case U'<':
  case U'>':
    return refuse(std::string{source(start.offset)}, start.offset);
  default:
    return error(escape_span, ErrorKind::EscapeUnrecognized);
  }
}

Result<ClassUnicode> Parser::parse_unicode_class(Position start) {
  const bool negated = ch() == U'P';
  if (!bump()) {
    return error(span(), ErrorKind::EscapeUnexpectedEof);
  }
  if (ch() != U'{') {
    if (ch() == U'\\') {
      return error(span_char(), ErrorKind::UnicodeClassInvalid);
    }
    bump();
    return refuse(std::string{source(start.offset)}, start.offset);
  }
  const std::size_t name_start = span_char().end.offset;
  while (bump() && ch() != U'}') {
  }
  if (is_eof()) {
    return error(span(), ErrorKind::EscapeUnexpectedEof);
  }
  const std::string_view name = pattern_.substr(name_start, pos_.offset - name_start);
  bump();
  const std::span<const ClassUnicodeRange> ranges = unicode_class(name);
  if (ranges.empty()) {
    return refuse(std::string{source(start.offset)}, start.offset);
  }
  return class_of(ranges, negated);
}

Primitive Parser::parse_perl_class() {
  const char32_t c = ch();
  Primitive prim{.kind = Primitive::Kind::Class, .span = span_char(), .cls = {}};
  bump();
  const bool negated = c == U'D' || c == U'S' || c == U'W';
  switch (c) {
  case U'd':
  case U'D':
    prim.cls = class_of(PERL_DIGIT, negated);
    break;
  case U's':
  case U'S':
    prim.cls = class_of(PERL_SPACE, negated);
    break;
  default:
    prim.cls = class_of(PERL_WORD, negated);
    break;
  }
  return prim;
}

Result<std::size_t> Parser::parse_set_class() {
  // `parse_set_class_open`: the `[`, an optional `^`, then any leading `-` and a leading `]` as
  // literals.
  const Position start = pos_;
  if (!bump()) {
    return error(Span{start, pos_}, ErrorKind::ClassUnclosed);
  }
  bool negated = false;
  if (ch() == U'^') {
    negated = true;
    if (!bump()) {
      return error(Span{start, pos_}, ErrorKind::ClassUnclosed);
    }
  }
  ClassUnion items{.span = span(), .items = 0, .ranges = {}};
  while (ch() == U'-') {
    items.push(span_char());
    items.ranges.emplace_back(U'-', U'-');
    if (!bump()) {
      return error(splat(start), ErrorKind::ClassUnclosed);
    }
  }
  if (items.items == 0 && ch() == U']') {
    items.push(span_char());
    items.ranges.emplace_back(U']', U']');
    if (!bump()) {
      return error(Span{start, pos_}, ErrorKind::ClassUnclosed);
    }
  }
  const Span set_span{start, pos_};
  while (true) {
    if (is_eof()) {
      return error(set_span, ErrorKind::ClassUnclosed);
    }
    const char32_t c = ch();
    if (c == U']') {
      bump();
      ClassNode node{.cls = ClassUnicode{std::move(items.ranges)}, .bracketed = true};
      if (negated) {
        node.cls.negate();
      }
      if (items.items >= 2) {
        node.union_span = items.span;
      }
      return add(Span{start, pos_}, std::move(node));
    }
    if (c == U'[') {
      // An ASCII class `[:name:]` or a nested class.
      const std::string_view rest = pattern_.substr(pos_.offset);
      const std::size_t colon = rest.find(':', 2);
      if (rest.starts_with("[:") && colon != std::string_view::npos &&
          rest.substr(colon).starts_with(":]")) {
        return refuse("the ASCII class " + std::string{rest.substr(0, colon + 2)}, pos_.offset);
      }
      return refuse("a nested class", pos_.offset);
    }
    const std::optional<char32_t> next = peek();
    if ((c == U'&' || c == U'-' || c == U'~') && next == c) {
      return refuse("the class operation " + std::string(2, static_cast<char>(c)), pos_.offset);
    }
    auto item = parse_set_class_range(items, set_span);
    if (!item) {
      return std::unexpected{item.error()};
    }
  }
}

Result<void> Parser::parse_set_class_range(ClassUnion& items, const Span& set_span) {
  auto prim1 = parse_set_class_item();
  if (!prim1) {
    return std::unexpected{prim1.error()};
  }
  if (is_eof()) {
    return error(set_span, ErrorKind::ClassUnclosed);
  }
  if (ch() != U'-' || peek() == U']' || peek() == U'-') {
    switch (prim1->kind) {
    case Primitive::Kind::Literal:
      items.ranges.emplace_back(prim1->c, prim1->c);
      break;
    case Primitive::Kind::Class:
      items.ranges.insert(items.ranges.end(), prim1->cls.ranges().begin(),
                          prim1->cls.ranges().end());
      break;
    default:
      return error(prim1->span, ErrorKind::ClassEscapeInvalid);
    }
    items.push(prim1->span);
    return {};
  }
  if (!bump()) {
    return error(set_span, ErrorKind::ClassUnclosed);
  }
  auto prim2 = parse_set_class_item();
  if (!prim2) {
    return std::unexpected{prim2.error()};
  }
  const Span range_span{prim1->span.start, prim2->span.end};
  if (prim1->kind != Primitive::Kind::Literal) {
    return error(prim1->span, ErrorKind::ClassRangeLiteral);
  }
  if (prim2->kind != Primitive::Kind::Literal) {
    return error(prim2->span, ErrorKind::ClassRangeLiteral);
  }
  if (prim1->c > prim2->c) {
    return error(range_span, ErrorKind::ClassRangeInvalid);
  }
  items.ranges.emplace_back(prim1->c, prim2->c);
  items.push(range_span);
  return {};
}

Result<Primitive> Parser::parse_set_class_item() {
  if (ch() == U'\\') {
    return parse_escape();
  }
  Primitive prim{.kind = Primitive::Kind::Literal, .span = span_char(), .c = ch(), .cls = {}};
  bump();
  return prim;
}

std::optional<SyntaxError> Parser::check_nest(std::size_t index, std::uint32_t depth) const {
  const Node& n = nodes_[index];
  const auto deeper = [&](const Span& span) -> std::optional<SyntaxError> {
    if (depth + 1 > NEST_LIMIT) {
      return SyntaxError{.kind = ErrorKind::NestLimitExceeded, .span = span, .aux = std::nullopt};
    }
    return std::nullopt;
  };
  if (const auto* cls = std::get_if<ClassNode>(&n.kind)) {
    if (!cls->bracketed) {
      return std::nullopt;
    }
    if (auto err = deeper(n.span)) {
      return err;
    }
    if (cls->union_span && depth + 2 > NEST_LIMIT) {
      return SyntaxError{
          .kind = ErrorKind::NestLimitExceeded,
          .span = *cls->union_span,
          .aux = std::nullopt,
      };
    }
    return std::nullopt;
  }
  const std::vector<std::size_t>* children = nullptr;
  std::size_t sub = 0;
  if (const auto* rep = std::get_if<RepetitionNode>(&n.kind)) {
    sub = rep->sub;
  } else if (const auto* group = std::get_if<GroupNode>(&n.kind)) {
    sub = group->sub;
  } else if (const auto* alt = std::get_if<AlternationNode>(&n.kind)) {
    children = &alt->asts;
  } else if (const auto* concat = std::get_if<ConcatNode>(&n.kind)) {
    children = &concat->asts;
  } else {
    return std::nullopt;
  }
  if (auto err = deeper(n.span)) {
    return err;
  }
  if (children == nullptr) {
    return check_nest(sub, depth + 1);
  }
  for (const std::size_t child : *children) {
    if (auto err = check_nest(child, depth + 1)) {
      return err;
    }
  }
  return std::nullopt;
}

// --- Translation (`hir/translate.rs`) ---

Flags merge(const Flags& next, const Flags& previous) {
  return Flags{
      .multi_line = next.multi_line ? next.multi_line : previous.multi_line,
      .dot_matches_new_line =
          next.dot_matches_new_line ? next.dot_matches_new_line : previous.dot_matches_new_line,
  };
}

class Translator {
public:
  explicit Translator(const Parser& parser) : parser_{parser} {}

  Hir translate(std::size_t index) {
    const Node& n = parser_.node(index);
    return std::visit([&](const auto& kind) { return visit(kind); }, n.kind);
  }

private:
  static Hir visit(const EmptyNode& /*node*/) { return Hir::empty(); }
  Hir visit(const FlagsNode& node) {
    flags_ = merge(node.flags, flags_);
    return Hir::empty();
  }
  static Hir visit(const LiteralNode& node) {
    std::string bytes;
    core::push_char(bytes, node.c);
    return Hir::literal(std::move(bytes));
  }
  [[nodiscard]] Hir visit(const DotNode& /*node*/) const {
    return Hir::dot(flags_.dot_matches_new_line.value_or(false) ? Dot::AnyChar
                                                                : Dot::AnyCharExceptLF);
  }
  [[nodiscard]] Hir visit(const AssertionNode& node) const {
    const bool multi_line = flags_.multi_line.value_or(false);
    switch (node.kind) {
    case AssertionKind::StartLine:
      return Hir::look(multi_line ? Look::StartLF : Look::Start);
    case AssertionKind::EndLine:
      return Hir::look(multi_line ? Look::EndLF : Look::End);
    case AssertionKind::StartText:
      return Hir::look(Look::Start);
    case AssertionKind::EndText:
      return Hir::look(Look::End);
    }
    throw std::logic_error("unknown assertion kind");
  }
  static Hir visit(const ClassNode& node) { return Hir::class_(node.cls); }
  Hir visit(const RepetitionNode& node) {
    return Hir::repetition(Hir::Repetition{
        .min = node.min,
        .max = node.max,
        .greedy = node.greedy,
        .sub = std::make_shared<const Hir>(translate(node.sub)),
    });
  }
  Hir visit(const GroupNode& node) {
    const Flags old_flags = flags_;
    if (node.kind == GroupNode::Kind::NonCapturing) {
      flags_ = merge(node.flags, flags_);
    }
    Hir sub = translate(node.sub);
    flags_ = old_flags;
    if (node.kind == GroupNode::Kind::NonCapturing) {
      return sub;
    }
    std::optional<std::string> name;
    if (node.kind == GroupNode::Kind::CaptureName) {
      name = node.name;
    }
    return Hir::capture(Hir::Capture{
        .index = node.index,
        .name = std::move(name),
        .sub = std::make_shared<const Hir>(std::move(sub)),
    });
  }
  Hir visit(const AlternationNode& node) {
    std::vector<Hir> exprs;
    exprs.reserve(node.asts.size());
    for (const std::size_t ast : node.asts) {
      exprs.push_back(translate(ast));
    }
    return Hir::alternation(std::move(exprs));
  }
  Hir visit(const ConcatNode& node) {
    std::vector<Hir> exprs;
    for (const std::size_t ast : node.asts) {
      Hir expr = translate(ast);
      if (!std::holds_alternative<Hir::Empty>(expr.kind())) {
        exprs.push_back(std::move(expr));
      }
    }
    return Hir::concat(std::move(exprs));
  }

  const Parser& parser_;
  Flags flags_;
};

} // namespace

std::expected<Hir, Error> parse(std::string_view pattern) {
  if (!core::is_valid_utf8(pattern)) {
    return std::unexpected{
        Error{Error::Refused{.construct = "a pattern that is not UTF-8", .offset = 0}}};
  }
  Parser parser{pattern};
  auto root = parser.parse();
  if (!root) {
    if (auto* err = std::get_if<SyntaxError>(&root.error())) {
      return std::unexpected{Error{Error::Syntax{format_error(pattern, *err)}}};
    }
    return std::unexpected{Error{std::get<Error::Refused>(std::move(root.error()))}};
  }
  return Translator{parser}.translate(*root);
}

} // namespace eros::llm::regex
