// SPDX-License-Identifier: MIT
#include "toml_bridge.hpp"

#include "rust_parse.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// A port of `toml_edit` 0.22.27's parser (`src/parser/*.rs`), which `toml` 0.8.23 reads documents
// with. The grammar functions follow its combinators: where winnow backtracks they return nothing
// and leave the position where they found it, where it commits (`cut_err`) they throw `Failure`.
// Tables follow `parser/state.rs`: the table a header opens is built apart and put in its place
// when the next header or the end comes.

namespace eros::llm::detail {

namespace {

using core::Json;

// `RecursionCheck`'s limit: the 80th array or inline table open at once is refused, and so is a
// key of 80 parts.
constexpr std::size_t RECURSION_LIMIT = 80;

constexpr std::string_view BOM = "\xEF\xBB\xBF";

// A document the grammar refuses, and where; thrown inside this file only.
struct Failure : std::exception {
  Failure(std::size_t at_offset, std::string text) : at(at_offset), message(std::move(text)) {}

  std::size_t at;
  std::string message;
};

[[noreturn]] void refuse(std::size_t at, std::string message) {
  throw Failure{at, std::move(message)};
}

// ---------------------------------------------------------------------------------------------
// Tables

struct Node {
  enum class Kind : std::uint8_t { Table, ArrayOfTables, Value };

  // Where toml_edit's deserializer places the item: a value's text, a header that defines the
  // table, the key a path made the table at, the first header of an array of tables.
  TomlSpan span;

  Kind kind = Kind::Table;
  // Made by the path of a header or a dotted key, not written as a table of its own.
  bool implicit = false;
  // Made by a dotted key.
  bool dotted = false;
  // A table's entries in the order their keys first appeared. A header takes its table out of
  // its entry (a null node) while it is built and puts it back.
  std::vector<std::pair<std::string, std::unique_ptr<Node>>> items;
  // The place of each key in `items`, as toml_edit's `IndexMap` finds it.
  std::unordered_map<std::string, std::size_t> index;
  std::vector<std::unique_ptr<Node>> elements;
  Json value;
};

std::unique_ptr<Node> make_table(bool implicit = false, bool dotted = false) {
  auto node = std::make_unique<Node>();
  node->implicit = implicit;
  node->dotted = dotted;
  return node;
}

std::unique_ptr<Node> make_value(Json value) {
  auto node = std::make_unique<Node>();
  node->kind = Node::Kind::Value;
  node->value = std::move(value);
  return node;
}

using Entry = std::pair<std::string, std::unique_ptr<Node>>;

Entry* find_entry(Node& table, const std::string& key) {
  const auto found = table.index.find(key);
  return found == table.index.end() ? nullptr : &table.items[found->second];
}

Node& add_entry(Node& table, std::string key, std::unique_ptr<Node> node) {
  table.index.emplace(key, table.items.size());
  table.items.emplace_back(std::move(key), std::move(node));
  return *table.items.back().second;
}

std::string join(std::span<const std::string> path) {
  std::string joined;
  for (const std::string& key : path) {
    if (!joined.empty()) {
      joined += '.';
    }
    joined += key;
  }
  return joined;
}

std::string_view type_name(const Json& value) {
  if (value.is_string()) {
    return "string";
  }
  if (value.is_number_integer()) {
    return "integer";
  }
  if (value.is_number_float()) {
    return "float";
  }
  if (value.is_boolean()) {
    return "boolean";
  }
  if (value.is_array()) {
    return "array";
  }
  return value.contains("$__toml_private_datetime") ? "datetime" : "inline table";
}

[[noreturn]] void duplicate_key(std::size_t at, std::string_view key) {
  refuse(at, "duplicate key `" + std::string{key} + "`");
}

// `State::descend_path`: the table `path` leads to from `table`, making the tables that are not
// there. A dotted key may only pass through tables a path made.
// `spans` holds the place of each key of `path`, or nothing.
Node& descend(Node& table, std::span<const std::string> path, bool dotted, std::size_t at,
              std::span<const TomlSpan> spans = {}) {
  Node* current = &table;
  for (std::size_t i = 0; i < path.size(); ++i) {
    Entry* entry = find_entry(*current, path[i]);
    if (entry == nullptr) {
      current = &add_entry(*current, path[i], make_table(true, dotted));
      if (i < spans.size()) {
        current->span = spans[i];
      }
      continue;
    }
    Node& found = *entry->second;
    switch (found.kind) {
    case Node::Kind::Value:
      refuse(at, "dotted key `" + join(path.first(i + 1)) +
                     "` attempted to extend non-table type (" +
                     std::string{type_name(found.value)} + ")");
    case Node::Kind::ArrayOfTables:
      current = found.elements.back().get();
      break;
    case Node::Kind::Table:
      if (dotted && !found.implicit) {
        duplicate_key(at, path[i]);
      }
      current = &found;
      break;
    }
  }
  return *current;
}

// A key and value in `table`, with the dotted path in front of it.
void insert_keyval(Node& table, std::span<const std::string> path, const std::string& key,
                   Json value, std::size_t at, std::span<const TomlSpan> path_spans = {},
                   TomlSpan value_span = {}) {
  Node& target = descend(table, path, true, at, path_spans);
  // A dotted key writes into a table dotted keys made; a plain key into one they did not.
  if (target.dotted == path.empty()) {
    duplicate_key(at, key);
  }
  if (find_entry(target, key) != nullptr) {
    duplicate_key(at, key);
  }
  add_entry(target, key, make_value(std::move(value))).span = value_span;
}

Json to_json(const Node& node) {
  switch (node.kind) {
  case Node::Kind::Value:
    return node.value;
  case Node::Kind::ArrayOfTables: {
    Json array = Json::array();
    for (const auto& element : node.elements) {
      array.push_back(to_json(*element));
    }
    return array;
  }
  case Node::Kind::Table:
    break;
  }
  // The keys of a table are distinct: appended without the ordered map's search for each.
  Json::object_t members;
  members.reserve(node.items.size());
  for (const Entry& entry : node.items) {
    members.emplace_back(entry.first, to_json(*entry.second));
  }
  Json object(std::move(members));
  return object;
}

// `parser/state.rs`.
class Document {
public:
  Document() : root_{make_table()}, current_{make_table()} {}

  void on_keyval(std::span<const std::string> path, const std::string& key, Json value,
                 std::size_t at, std::span<const TomlSpan> path_spans, TomlSpan value_span) {
    insert_keyval(*current_, path, key, std::move(value), at, path_spans, value_span);
  }

  void on_std_header(std::vector<std::string> path, std::size_t at, std::vector<TomlSpan> spans,
                     TomlSpan header) {
    finalize(at);
    // The table is looked up on start so that the error points at the right header.
    Node& parent = descend(*root_, std::span{path}.first(path.size() - 1), false, at, spans);
    if (Entry* entry = find_entry(parent, path.back()); entry != nullptr) {
      const Node& found = *entry->second;
      // A table may be written once, and one a dotted key made not at all; only the path of a
      // longer header leaves a table to write.
      if (found.kind != Node::Kind::Table || !found.implicit || found.dotted) {
        duplicate_key(at, path.back());
      }
      current_ = std::move(entry->second);
    }
    current_->implicit = false;
    current_->dotted = false;
    current_->span = header;
    current_path_ = std::move(path);
    current_spans_ = std::move(spans);
    current_is_array_ = false;
  }

  void on_array_header(std::vector<std::string> path, std::size_t at, std::vector<TomlSpan> spans,
                       TomlSpan header) {
    finalize(at);
    Node& parent = descend(*root_, std::span{path}.first(path.size() - 1), false, at, spans);
    array_of_tables_in(parent, path.back(), at, header);
    current_->implicit = false;
    current_->dotted = false;
    current_->span = header;
    current_path_ = std::move(path);
    current_spans_ = std::move(spans);
    current_is_array_ = true;
  }

  Json finish(std::size_t at) {
    finalize(at);
    return to_json(*root_);
  }

  // The places of the root table's entries, in its order; after `finish`.
  [[nodiscard]] std::vector<TomlSpan> root_spans() const {
    std::vector<TomlSpan> spans;
    spans.reserve(root_->items.size());
    for (const Entry& entry : root_->items) {
      spans.push_back(entry.second->span);
    }
    return spans;
  }

private:
  // The array of tables `key` names in `parent`, made when it is not there.
  static Node& array_of_tables_in(Node& parent, const std::string& key, std::size_t at,
                                  TomlSpan header = {}) {
    Entry* entry = find_entry(parent, key);
    if (entry == nullptr) {
      auto array = std::make_unique<Node>();
      array->kind = Node::Kind::ArrayOfTables;
      array->span = header;
      return add_entry(parent, key, std::move(array));
    }
    if (entry->second->kind != Node::Kind::ArrayOfTables) {
      duplicate_key(at, key);
    }
    return *entry->second;
  }

  // `finalize_table`: the table the last header opened goes where its path says.
  void finalize(std::size_t at) {
    std::unique_ptr<Node> table = std::exchange(current_, make_table());
    const std::vector<std::string> path = std::exchange(current_path_, {});
    const std::vector<TomlSpan> spans = std::exchange(current_spans_, {});
    if (path.empty()) {
      root_ = std::move(table);
      return;
    }
    Node& parent = descend(*root_, std::span{path}.first(path.size() - 1), false, at, spans);
    if (current_is_array_) {
      array_of_tables_in(parent, path.back(), at).elements.push_back(std::move(table));
      return;
    }
    Entry* entry = find_entry(parent, path.back());
    if (entry == nullptr) {
      add_entry(parent, path.back(), std::move(table));
    } else if (entry->second == nullptr ||
               (entry->second->kind == Node::Kind::Table && entry->second->implicit)) {
      entry->second = std::move(table);
    } else {
      duplicate_key(at, path.back());
    }
  }

  std::unique_ptr<Node> root_;
  std::unique_ptr<Node> current_;
  std::vector<std::string> current_path_;
  std::vector<TomlSpan> current_spans_;
  bool current_is_array_ = false;
};

// ---------------------------------------------------------------------------------------------
// Grammar

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_hex_digit(char c) {
  return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool is_bare_key_char(char c) {
  return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
}

bool is_non_ascii(char c) { return static_cast<unsigned char>(c) >= 0x80; }

// The bytes of a comment: tab, 0x20 to 0x7E and anything non-ASCII (so not DEL).
bool is_non_eol(char c) { return c == '\t' || (c >= ' ' && c <= '~') || is_non_ascii(c); }

// The unescaped bytes of a basic string: space, tab and 0x21 to 0x7E but `"` and `\`.
bool is_basic_unescaped(char c) {
  return c == ' ' || c == '\t' || c == '!' || (c >= '#' && c <= '[') || (c >= ']' && c <= '~') ||
         is_non_ascii(c);
}

// The bytes of a literal string: tab, 0x20 to 0x7E but `'`, and anything non-ASCII.
bool is_literal_char(char c) {
  return c == '\t' || (c >= ' ' && c <= '&') || (c >= '(' && c <= '~') || is_non_ascii(c);
}

unsigned hex_value(char c) {
  if (is_digit(c)) {
    return static_cast<unsigned>(c - '0');
  }
  const unsigned lower = static_cast<unsigned>(static_cast<unsigned char>(c)) | 0x20U;
  return lower - static_cast<unsigned>('a') + 10U;
}

struct Date {
  unsigned year;
  unsigned month;
  unsigned day;
};

struct Time {
  unsigned hour;
  unsigned minute;
  unsigned second;
  std::uint32_t nanosecond;
};

std::string two_digits(unsigned value) {
  return std::string{static_cast<char>('0' + (value / 10)), static_cast<char>('0' + (value % 10))};
}

// `toml_datetime`'s Display of a date: `0000-00-00`.
std::string date_text(const Date& date) {
  std::string text = two_digits(date.year / 100) + two_digits(date.year % 100);
  return text + '-' + two_digits(date.month) + '-' + two_digits(date.day);
}

// Its Display of a time: `00:00:00`, then the fraction without trailing zeros.
std::string time_text(const Time& time) {
  std::string text =
      two_digits(time.hour) + ':' + two_digits(time.minute) + ':' + two_digits(time.second);
  if (time.nanosecond != 0) {
    std::string fraction = std::to_string(time.nanosecond);
    fraction.insert(0, 9 - fraction.size(), '0');
    while (fraction.back() == '0') {
      fraction.pop_back();
    }
    text += '.' + fraction;
  }
  return text;
}

class Parser {
public:
  explicit Parser(std::string_view text) : text_{text} {}

  SpannedToml document() {
    if (text_.starts_with(BOM)) {
      pos_ = BOM.size();
    }
    ws();
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == '#') {
        comment();
        line_ending();
      } else if (c == '[') {
        header();
      } else if (c == '\n' || c == '\r') {
        if (!newline()) {
          refuse(pos_, "expected a line feed after the carriage return");
        }
      } else {
        keyval_line();
      }
      ws();
    }
    Json value = document_.finish(pos_);
    return SpannedToml{.document = std::move(value), .spans = document_.root_spans()};
  }

private:
  // -- characters -------------------------------------------------------------------------------

  [[nodiscard]] bool at_end() const { return pos_ >= text_.size(); }

  // The next byte, or 0 at the end (a NUL byte is never part of a token the grammar accepts).
  [[nodiscard]] char peek() const { return at_end() ? '\0' : text_[pos_]; }

  [[nodiscard]] bool looking_at(std::string_view prefix) const {
    return text_.substr(pos_).starts_with(prefix);
  }

  bool eat(char c) {
    if (!at_end() && text_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  void expect(char c, std::string_view what) {
    if (!eat(c)) {
      refuse(pos_, "expected " + std::string{what});
    }
  }

  // -- trivia -----------------------------------------------------------------------------------

  void ws() {
    while (peek() == ' ' || peek() == '\t') {
      ++pos_;
    }
  }

  // `\n` or `\r\n`; a `\r` alone is not a newline.
  bool newline() {
    if (peek() == '\n') {
      ++pos_;
      return true;
    }
    if (peek() == '\r' && pos_ + 1 < text_.size() && text_[pos_ + 1] == '\n') {
      pos_ += 2;
      return true;
    }
    return false;
  }

  void comment() {
    ++pos_;
    while (!at_end() && is_non_eol(text_[pos_])) {
      ++pos_;
    }
  }

  void line_ending() {
    if (!at_end() && !newline()) {
      refuse(pos_, "expected a newline or the end of the document");
    }
  }

  // `line-trailing`: white space, a comment, the end of the line.
  void line_trailing() {
    ws();
    if (peek() == '#') {
      comment();
    }
    line_ending();
  }

  // `ws-comment-newline`: white space, comments and newlines, as inside an array.
  void ws_comment_newline() {
    for (;;) {
      ws();
      if (peek() == '#') {
        comment();
        if (!newline()) {
          refuse(pos_, "expected a newline after the comment");
        }
      } else if (peek() == '\n' || peek() == '\r') {
        if (!newline()) {
          refuse(pos_, "expected a line feed after the carriage return");
        }
      } else {
        return;
      }
    }
  }

  // -- keys and lines ---------------------------------------------------------------------------

  std::string simple_key() {
    if (peek() == '"') {
      return basic_string();
    }
    if (peek() == '\'') {
      return literal_string();
    }
    const std::size_t start = pos_;
    while (!at_end() && is_bare_key_char(text_[pos_])) {
      ++pos_;
    }
    if (pos_ == start) {
      refuse(pos_, "expected a key");
    }
    return std::string{text_.substr(start, pos_ - start)};
  }

  // `key`: the parts of a dotted key, and their places when `spans` is given.
  std::vector<std::string> key(std::vector<TomlSpan>* spans = nullptr) {
    std::vector<std::string> path;
    for (;;) {
      ws();
      const std::size_t start = pos_;
      path.push_back(simple_key());
      if (spans != nullptr) {
        spans->push_back({.start = start, .end = pos_});
      }
      ws();
      if (!eat('.')) {
        break;
      }
    }
    if (path.size() >= RECURSION_LIMIT) {
      refuse(pos_, "recursion limit exceeded");
    }
    return path;
  }

  void keyval_line() {
    const std::size_t start = pos_;
    std::vector<TomlSpan> spans;
    std::vector<std::string> path = key(&spans);
    expect('=', "`.` or `=`");
    ws();
    const std::size_t value_start = pos_;
    Json parsed = value();
    const TomlSpan value_span{.start = value_start, .end = pos_};
    line_trailing();
    const std::string last = std::move(path.back());
    path.pop_back();
    spans.pop_back();
    document_.on_keyval(path, last, std::move(parsed), start, spans, value_span);
  }

  void header() {
    const std::size_t start = pos_;
    const bool array = looking_at("[[");
    pos_ += array ? 2 : 1;
    std::vector<TomlSpan> spans;
    std::vector<std::string> path = key(&spans);
    if (array) {
      expect(']', "`.` or `]]`");
      expect(']', "`.` or `]]`");
    } else {
      expect(']', "`.` or `]`");
    }
    const TomlSpan span{.start = start, .end = pos_};
    line_trailing();
    if (array) {
      document_.on_array_header(std::move(path), start, std::move(spans), span);
    } else {
      document_.on_std_header(std::move(path), start, std::move(spans), span);
    }
  }

  // -- values -----------------------------------------------------------------------------------

  Json value() {
    const char c = peek();
    // Built in a local: a braced `Json` of one element is an array.
    Json result;
    switch (c) {
    case '"':
    case '\'':
      result = string();
      return result;
    case '[':
      return array();
    case '{':
      return inline_table();
    case '+':
    case '-':
      return number_or_datetime();
    case 't':
      keyword("true");
      result = true;
      return result;
    case 'f':
      keyword("false");
      result = false;
      return result;
    case 'i':
      keyword("inf");
      result = std::numeric_limits<double>::infinity();
      return result;
    case 'n':
      keyword("nan");
      result = std::numeric_limits<double>::quiet_NaN();
      return result;
    default:
      break;
    }
    if (is_digit(c)) {
      return number_or_datetime();
    }
    refuse(pos_, "expected a value");
  }

  void keyword(std::string_view word) {
    if (!looking_at(word)) {
      refuse(pos_, "expected `" + std::string{word} + "`");
    }
    pos_ += word.size();
  }

  struct Nesting {
    explicit Nesting(Parser& parser) : parser_{parser} {
      if (++parser_.depth_ >= RECURSION_LIMIT) {
        refuse(parser_.pos_, "recursion limit exceeded");
      }
    }
    Nesting(const Nesting&) = delete;
    Nesting& operator=(const Nesting&) = delete;
    ~Nesting() { --parser_.depth_; }

  private:
    Parser& parser_;
  };

  Json array() {
    ++pos_;
    const Nesting nesting{*this};
    Json items = Json::array();
    for (;;) {
      ws_comment_newline();
      if (eat(']')) {
        break;
      }
      items.push_back(value());
      ws_comment_newline();
      if (eat(',')) {
        continue;
      }
      expect(']', "`,` or `]`");
      break;
    }
    return items;
  }

  Json inline_table() {
    ++pos_;
    const Nesting nesting{*this};
    const auto table = make_table();
    ws();
    if (!eat('}')) {
      for (;;) {
        const std::size_t start = pos_;
        std::vector<std::string> path = key();
        expect('=', "`.` or `=`");
        ws();
        Json parsed = value();
        ws();
        const std::string last = std::move(path.back());
        path.pop_back();
        insert_keyval(*table, path, last, std::move(parsed), start);
        if (eat(',')) {
          continue;
        }
        expect('}', "`,` or `}`");
        break;
      }
    }
    return to_json(*table);
  }

  // -- strings ----------------------------------------------------------------------------------

  std::string string() {
    if (looking_at(R"(""")")) {
      return ml_basic_string();
    }
    if (peek() == '"') {
      return basic_string();
    }
    if (looking_at("'''")) {
      return ml_literal_string();
    }
    return literal_string();
  }

  // The `n` hex digits of a `\u` or `\U` escape as a character.
  void unicode_escape(std::string& out, std::size_t digits) {
    if (pos_ + digits > text_.size() ||
        !std::ranges::all_of(text_.substr(pos_, digits), is_hex_digit)) {
      refuse(pos_, "expected " + std::to_string(digits) + " hex digits");
    }
    std::uint32_t code = 0;
    for (std::size_t i = 0; i < digits; ++i) {
      code = (code << 4U) | hex_value(text_[pos_ + i]);
    }
    if (code > 0x10FFFFU || (code >= 0xD800U && code <= 0xDFFFU)) {
      refuse(pos_, "value is out of range");
    }
    pos_ += digits;
    core::push_char(out, static_cast<char32_t>(code));
  }

  // After a backslash.
  void escape_sequence(std::string& out) {
    const char c = peek();
    ++pos_;
    switch (c) {
    case 'b':
      out += '\b';
      return;
    case 'f':
      out += '\f';
      return;
    case 'n':
      out += '\n';
      return;
    case 'r':
      out += '\r';
      return;
    case 't':
      out += '\t';
      return;
    case '\\':
      out += '\\';
      return;
    case '"':
      out += '"';
      return;
    case 'u':
      unicode_escape(out, 4);
      return;
    case 'U':
      unicode_escape(out, 8);
      return;
    default:
      refuse(pos_ - 1, "invalid escape sequence");
    }
  }

  std::string basic_string() {
    ++pos_;
    std::string out;
    for (;;) {
      const char c = peek();
      if (c == '"') {
        ++pos_;
        return out;
      }
      if (c == '\\') {
        ++pos_;
        escape_sequence(out);
      } else if (!at_end() && is_basic_unescaped(c)) {
        out += c;
        ++pos_;
      } else {
        refuse(pos_, "invalid basic string");
      }
    }
  }

  std::string literal_string() {
    ++pos_;
    const std::size_t start = pos_;
    while (!at_end() && is_literal_char(text_[pos_])) {
      ++pos_;
    }
    const std::string out{text_.substr(start, pos_ - start)};
    expect('\'', "`'`");
    return out;
  }

  // `escape ws newline *( wschar / newline )`, one or more times: the line-ending backslash.
  bool ml_escaped_newline() {
    bool any = false;
    for (;;) {
      const std::size_t start = pos_;
      if (!eat('\\')) {
        return any;
      }
      ws();
      if (!newline()) {
        pos_ = start;
        return any;
      }
      for (;;) {
        if (newline()) {
          continue;
        }
        if (peek() != ' ' && peek() != '\t') {
          break;
        }
        ws();
      }
      any = true;
    }
  }

  // `mlb-content`: one run of what a multi-line basic string holds; false where none follows.
  bool ml_basic_content(std::string& out) {
    if (!at_end() && is_basic_unescaped(text_[pos_])) {
      while (!at_end() && is_basic_unescaped(text_[pos_])) {
        out += text_[pos_];
        ++pos_;
      }
      return true;
    }
    if (ml_escaped_newline()) {
      return true;
    }
    if (eat('\\')) {
      escape_sequence(out);
      return true;
    }
    if (newline()) {
      out += '\n';
      return true;
    }
    return false;
  }

  // One or two `quote` characters that are followed by something other than `quote`, or by the
  // delimiter of three; how many there were, none leaving the position.
  std::size_t ml_quotes(char quote, bool delimiter_follows) {
    for (const std::size_t count : {std::size_t{2}, std::size_t{1}}) {
      if (!looking_at(std::string(count, quote))) {
        continue;
      }
      const std::size_t after = pos_ + count;
      const bool followed = delimiter_follows
                                ? text_.substr(after).starts_with(std::string(3, quote))
                                : (after < text_.size() && text_[after] != quote);
      if (followed) {
        pos_ = after;
        return count;
      }
    }
    return 0;
  }

  std::string ml_basic_string() {
    pos_ += 3;
    newline();
    std::string out;
    while (ml_basic_content(out)) {
    }
    for (;;) {
      const std::size_t quotes = ml_quotes('"', false);
      if (quotes == 0) {
        break;
      }
      std::string piece;
      if (!ml_basic_content(piece)) {
        break;
      }
      out.append(quotes, '"');
      out += piece;
      while (ml_basic_content(out)) {
      }
    }
    if (const std::size_t quotes = ml_quotes('"', true); quotes != 0) {
      out.append(quotes, '"');
    }
    if (!looking_at(R"(""")")) {
      refuse(pos_, "invalid multiline basic string");
    }
    pos_ += 3;
    return out;
  }

  // `mll-content`: a character of a multi-line literal string, or a newline.
  bool ml_literal_content() {
    if (!at_end() && is_literal_char(text_[pos_])) {
      ++pos_;
      return true;
    }
    return newline();
  }

  std::string ml_literal_string() {
    pos_ += 3;
    newline();
    const std::size_t start = pos_;
    while (ml_literal_content()) {
    }
    for (;;) {
      const std::size_t before = pos_;
      if (ml_quotes('\'', false) == 0) {
        break;
      }
      if (!ml_literal_content()) {
        pos_ = before;
        break;
      }
      while (ml_literal_content()) {
      }
    }
    ml_quotes('\'', true);
    std::string out{text_.substr(start, pos_ - start)};
    if (!looking_at("'''")) {
      refuse(pos_, "invalid multiline literal string");
    }
    pos_ += 3;
    // `replace("\r\n", "\n")`, in one pass.
    std::size_t kept = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
      if (out[i] != '\r' || i + 1 == out.size() || out[i + 1] != '\n') {
        out[kept++] = out[i];
      }
    }
    out.resize(kept);
    return out;
  }

  // -- numbers ----------------------------------------------------------------------------------

  // `dec-int`: an optional sign and digits, an underscore only between two digits, a leading zero
  // only alone. False, with the position left, when no digit starts.
  bool dec_int() {
    const std::size_t start = pos_;
    if (peek() == '+' || peek() == '-') {
      ++pos_;
    }
    if (peek() >= '1' && peek() <= '9') {
      ++pos_;
      for (;;) {
        if (is_digit(peek())) {
          ++pos_;
        } else if (peek() == '_') {
          ++pos_;
          if (!is_digit(peek())) {
            refuse(pos_, "expected a digit");
          }
          ++pos_;
        } else {
          break;
        }
      }
    } else if (is_digit(peek())) {
      ++pos_;
    } else {
      pos_ = start;
      return false;
    }
    return true;
  }

  // `zero-prefixable-int`: digits with underscores between digits.
  void zero_prefixable_int() {
    if (!is_digit(peek())) {
      refuse(pos_, "expected a digit");
    }
    ++pos_;
    for (;;) {
      if (is_digit(peek())) {
        ++pos_;
      } else if (peek() == '_') {
        ++pos_;
        if (!is_digit(peek())) {
          refuse(pos_, "expected a digit");
        }
        ++pos_;
      } else {
        return;
      }
    }
  }

  bool exponent() {
    if (peek() != 'e' && peek() != 'E') {
      return false;
    }
    ++pos_;
    if (peek() == '+' || peek() == '-') {
      ++pos_;
    }
    zero_prefixable_int();
    return true;
  }

  bool fraction() {
    if (!eat('.')) {
      return false;
    }
    zero_prefixable_int();
    return true;
  }

  // The text of `[start, pos_)` without its underscores.
  [[nodiscard]] std::string digits_from(std::size_t start) const {
    std::string digits;
    for (const char c : text_.substr(start, pos_ - start)) {
      if (c != '_') {
        digits += c;
      }
    }
    return digits;
  }

  // `float`: nothing, the position left, where the text is not one. A literal that rounds to
  // positive infinity is refused; a negative one is kept as it is.
  std::optional<double> floating_point() {
    const std::size_t start = pos_;
    if (dec_int()) {
      bool is_float = exponent();
      if (!is_float && fraction()) {
        exponent();
        is_float = true;
      }
      if (is_float) {
        // `strtod` rounds correctly and stops at the first byte that is not part of a number;
        // the grammar above has accepted what it reads.
        const double result = strtod_c(digits_from(start).c_str(), nullptr);
        if (result == std::numeric_limits<double>::infinity()) {
          refuse(start, "number too large to fit in target type");
        }
        return result;
      }
      pos_ = start;
    }
    // `special-float`.
    const bool negative = peek() == '-';
    if (peek() == '+' || peek() == '-') {
      ++pos_;
    }
    if (looking_at("inf")) {
      pos_ += 3;
      return negative ? -std::numeric_limits<double>::infinity()
                      : std::numeric_limits<double>::infinity();
    }
    if (looking_at("nan")) {
      pos_ += 3;
      return negative ? -std::numeric_limits<double>::quiet_NaN()
                      : std::numeric_limits<double>::quiet_NaN();
    }
    pos_ = start;
    return std::nullopt;
  }

  // The digits after `0x`, `0o` or `0b`, with underscores between digits, as an `i64`.
  std::int64_t radix_integer(unsigned radix) {
    pos_ += 2;
    const auto is_in_radix = [radix](char c) { return is_hex_digit(c) && hex_value(c) < radix; };
    if (!is_in_radix(peek())) {
      refuse(pos_, "expected a digit");
    }
    std::uint64_t result = 0;
    for (;;) {
      if (peek() == '_') {
        ++pos_;
        if (!is_in_radix(peek())) {
          refuse(pos_, "expected a digit");
        }
      } else if (!is_in_radix(peek())) {
        break;
      }
      const std::uint64_t digit = hex_value(peek());
      if (result >
          (static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) - digit) / radix) {
        refuse(pos_, "number too large to fit in target type");
      }
      result = (result * radix) + digit;
      ++pos_;
    }
    return static_cast<std::int64_t>(result);
  }

  std::int64_t integer() {
    if (looking_at("0x")) {
      return radix_integer(16);
    }
    if (looking_at("0o")) {
      return radix_integer(8);
    }
    if (looking_at("0b")) {
      return radix_integer(2);
    }
    const std::size_t start = pos_;
    if (!dec_int()) {
      refuse(pos_, "expected an integer");
    }
    const std::string digits = digits_from(start);
    const bool negative = digits.front() == '-';
    std::uint64_t magnitude = 0;
    const std::uint64_t limit =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + (negative ? 1U : 0U);
    for (const char c : digits) {
      if (!is_digit(c)) {
        continue;
      }
      const auto digit = static_cast<std::uint64_t>(c - '0');
      if (magnitude > (limit - digit) / 10U) {
        refuse(start, "number too large to fit in target type");
      }
      magnitude = (magnitude * 10U) + digit;
    }
    // Two's complement: the magnitude 2^63 of the lowest value wraps to it.
    return negative ? static_cast<std::int64_t>(0U - magnitude)
                    : static_cast<std::int64_t>(magnitude);
  }

  // -- date-times -------------------------------------------------------------------------------

  // Exactly `count` digits as a number; none, the position left, when fewer follow.
  std::optional<unsigned> digits_exactly(std::size_t count) {
    if (pos_ + count > text_.size() || !std::ranges::all_of(text_.substr(pos_, count), is_digit)) {
      return std::nullopt;
    }
    unsigned result = 0;
    for (std::size_t i = 0; i < count; ++i) {
      result = (result * 10U) + static_cast<unsigned>(text_[pos_ + i] - '0');
    }
    pos_ += count;
    return result;
  }

  // Two digits no bigger than `max`: nothing otherwise, the position left.
  std::optional<unsigned> two_digits_to(unsigned max) {
    const std::size_t start = pos_;
    const std::optional<unsigned> value = digits_exactly(2);
    if (!value || *value > max) {
      pos_ = start;
      return std::nullopt;
    }
    return value;
  }

  // As `two_digits_to`, but once the date or time is under way a refusal is final.
  unsigned committed_two_digits(unsigned min, unsigned max) {
    const std::optional<unsigned> value = digits_exactly(2);
    if (!value || *value < min || *value > max) {
      refuse(pos_, "value is out of range");
    }
    return *value;
  }

  std::optional<Date> full_date() {
    const std::size_t start = pos_;
    const std::optional<unsigned> year = digits_exactly(4);
    if (!year || !eat('-')) {
      pos_ = start;
      return std::nullopt;
    }
    const unsigned month = committed_two_digits(1, 12);
    expect('-', "`-`");
    const std::size_t day_at = pos_;
    const unsigned day = committed_two_digits(1, 31);
    const bool leap = (*year % 4 == 0) && ((*year % 100 != 0) || (*year % 400 == 0));
    unsigned days_in_month = 31;
    if (month == 2) {
      days_in_month = leap ? 29 : 28;
    } else if (month == 4 || month == 6 || month == 9 || month == 11) {
      days_in_month = 30;
    }
    if (day > days_in_month) {
      refuse(day_at, "value is out of range");
    }
    return Date{.year = *year, .month = month, .day = day};
  }

  std::optional<Time> partial_time() {
    const std::size_t start = pos_;
    const std::optional<unsigned> hour = two_digits_to(23);
    if (!hour || !eat(':')) {
      pos_ = start;
      return std::nullopt;
    }
    const unsigned minute = committed_two_digits(0, 59);
    expect(':', "`:`");
    const unsigned second = committed_two_digits(0, 60);
    std::uint32_t nanosecond = 0;
    if (peek() == '.' && pos_ + 1 < text_.size() && is_digit(text_[pos_ + 1])) {
      ++pos_;
      // Digits past the ninth are cut off, not rounded.
      std::uint32_t scale = 100'000'000U;
      while (is_digit(peek())) {
        nanosecond += static_cast<std::uint32_t>(peek() - '0') * scale;
        scale /= 10U;
        ++pos_;
      }
    }
    return Time{.hour = *hour, .minute = minute, .second = second, .nanosecond = nanosecond};
  }

  // `Z`, or a sign and `hh:mm` as `Display` writes it; empty where there is no offset.
  std::string time_offset() {
    if (peek() == 'Z' || peek() == 'z') {
      ++pos_;
      return "Z";
    }
    if (peek() != '+' && peek() != '-') {
      return "";
    }
    const bool negative = peek() == '-';
    ++pos_;
    const unsigned hour = committed_two_digits(0, 23);
    expect(':', "`:`");
    const unsigned minute = committed_two_digits(0, 59);
    // The offset is a number of minutes: zero has no sign to keep.
    const bool minus = negative && (hour != 0 || minute != 0);
    return std::string{minus ? "-" : "+"} + two_digits(hour) + ':' + two_digits(minute);
  }

  // `date-time`: the normalised text, or nothing (the position left) where the text is not one.
  std::optional<std::string> date_time() {
    const std::size_t start = pos_;
    if (const std::optional<Date> date = full_date(); date) {
      std::string text = date_text(*date);
      const std::size_t after_date = pos_;
      if (peek() == 'T' || peek() == 't' || peek() == ' ') {
        ++pos_;
        if (const std::optional<Time> time = partial_time(); time) {
          return text + 'T' + time_text(*time) + time_offset();
        }
        pos_ = after_date;
      }
      return text;
    }
    pos_ = start;
    if (const std::optional<Time> time = partial_time(); time) {
      return time_text(*time);
    }
    return std::nullopt;
  }

  // `alt((date_time, float, integer))`.
  Json number_or_datetime() {
    const std::size_t start = pos_;
    if (const std::optional<std::string> text = date_time(); text) {
      return Json::object({{"$__toml_private_datetime", *text}});
    }
    pos_ = start;
    Json number;
    if (const std::optional<double> result = floating_point(); result) {
      number = *result;
    } else {
      number = integer();
    }
    return number;
  }

  std::string_view text_;
  std::size_t pos_ = 0;
  std::size_t depth_ = 0;
  Document document_;
};

} // namespace

std::expected<SpannedToml, std::string> parse_toml_spanned(std::string_view text) {
  if (!core::is_valid_utf8(text)) {
    return std::unexpected{std::string{"TOML parse error\nstream did not contain valid UTF-8\n"}};
  }
  try {
    return Parser{text}.document();
  } catch (const Failure& failure) {
    return std::unexpected{
        toml_error_text(text, {.start = failure.at, .end = failure.at + 1}, failure.message)};
  }
}

std::expected<core::Json, std::string> parse_toml(std::string_view text) {
  auto spanned = parse_toml_spanned(text);
  if (!spanned) {
    return std::unexpected{std::move(spanned.error())};
  }
  return std::move(spanned->document);
}

std::string toml_error_text(std::string_view text, TomlSpan span, std::string_view message) {
  // `translate_position`: the line of `span.start` and its column in code points, an index past
  // the end counted on from the last byte.
  std::size_t line = 0;
  std::size_t column = span.start;
  if (!text.empty()) {
    const std::size_t index = std::min(span.start, text.size() - 1);
    const std::size_t past = span.start - index;
    const std::size_t newline = text.substr(0, index).rfind('\n');
    const std::size_t line_start = newline == std::string_view::npos ? 0 : newline + 1;
    line = static_cast<std::size_t>(std::ranges::count(text.substr(0, line_start), '\n'));
    const std::string_view through = text.substr(line_start, index - line_start + 1);
    column =
        (core::is_valid_utf8(through) ? core::char_count(through) - 1 : index - line_start) + past;
  }
  // `raw.split('\n').nth(line)`.
  std::size_t content_start = 0;
  for (std::size_t i = 0; i < line; ++i) {
    content_start = text.find('\n', content_start) + 1;
  }
  const std::size_t content_end = std::min(text.find('\n', content_start), text.size());
  const std::string_view content = text.substr(content_start, content_end - content_start);

  const std::string number = std::to_string(line + 1);
  const std::string gutter(number.size() + 1, ' ');
  // The highlight may run one past the line, and is never less than one caret.
  const std::size_t room = content.size() > column ? content.size() - column : 0;
  const std::size_t carets = std::max<std::size_t>(1, std::min(span.end - span.start, room));
  std::string out =
      "TOML parse error at line " + number + ", column " + std::to_string(column + 1) + "\n";
  out += gutter + "|\n" + number + " | " + std::string{content} + "\n";
  out += gutter + "|" + std::string(column + 1, ' ') + std::string(carets, '^') + "\n";
  out += message;
  out += '\n';
  return out;
}

} // namespace eros::llm::detail
