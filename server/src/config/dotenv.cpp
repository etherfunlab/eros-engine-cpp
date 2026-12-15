// SPDX-License-Identifier: MIT
#include "config/dotenv.hpp"

#include "config/env.hpp"
#include "panic.hpp"

#include "eros/core/text.hpp"

#include <sys/stat.h>

#include <cerrno>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace eros::server::config {

namespace {

using Substitutions = std::unordered_map<std::string, std::optional<std::string>>;

// `std::env::var(name).ok()` for the process environment.
std::optional<std::string> process_var(const std::string& name) {
  if (name.contains('\0')) {
    return std::nullopt;
  }
  // Read before any thread starts, as `load_dotenv` requires.
  // NOLINTNEXTLINE(concurrency-mt-unsafe)
  const char* value = std::getenv(name.c_str());
  if (value == nullptr || !core::is_valid_utf8(value)) {
    return std::nullopt;
  }
  return std::string{value};
}

// `QuotedLines`' state after a piece of a line.
enum class State : std::uint8_t {
  Complete,
  Escape,
  StrongOpen,
  StrongOpenEscape,
  WeakOpen,
  WeakOpenEscape,
  Comment,
  WhiteSpace,
};

// The state an opening character starts, from `Complete` or `WhiteSpace`.
State opened(char32_t c) {
  if (c == U'\\') {
    return State::Escape;
  }
  if (c == U'"') {
    return State::WeakOpen;
  }
  if (c == U'\'') {
    return State::StrongOpen;
  }
  return State::Complete;
}

// The state inside a quote after `c`: `close` ends the quote, `\\` escapes the next character.
State quoted(char32_t c, char32_t close, State open, State escape) {
  if (c == U'\\') {
    return escape;
  }
  if (c == close) {
    return State::Complete;
  }
  return open;
}

// `eval_end_state`: the state after `text` from `state`, and the byte offset of the last code point
// read (of the `#` that starts a comment).
std::pair<std::size_t, State> eval_end_state(State state, std::string_view text) {
  std::size_t last = 0;
  for (std::size_t pos = 0; pos < text.size();) {
    last = pos;
    const char32_t c = core::next_char(text, pos);
    switch (state) {
    case State::WhiteSpace:
      if (c == U'#') {
        return {last, State::Comment};
      }
      state = opened(c);
      break;
    case State::Escape:
      state = State::Complete;
      break;
    case State::Complete:
      if (core::is_whitespace(c) && c != U'\n' && c != U'\r') {
        state = State::WhiteSpace;
      } else {
        state = opened(c);
      }
      break;
    case State::WeakOpen:
      state = quoted(c, U'"', State::WeakOpen, State::WeakOpenEscape);
      break;
    case State::WeakOpenEscape:
      state = State::WeakOpen;
      break;
    case State::StrongOpen:
      state = quoted(c, U'\'', State::StrongOpen, State::StrongOpenEscape);
      break;
    case State::StrongOpenEscape:
      state = State::StrongOpen;
      break;
    case State::Comment:
      // `eval_end_state` returns as soon as it reaches a comment.
      break;
    }
  }
  return {last, state};
}

// `apply_substitution`: the process environment first, then what earlier lines set.
void apply_substitution(const Substitutions& data, const std::string& name, std::string& output) {
  if (const auto value = process_var(name)) {
    output += *value;
  } else if (const auto stored = data.find(name); stored != data.end()) {
    output += stored->second.value_or(std::string{});
  }
}

enum class Substitution : std::uint8_t { None, Block, EscapedBlock };

// `parse_value`: the value after `=`, its errors at a code-point index into `input`.
std::expected<std::string, DotenvError> parse_value(std::string_view input,
                                                    const Substitutions& data) {
  const auto fail = [&input](std::size_t index) {
    return std::unexpected(DotenvError{
        .kind = DotenvError::Kind::LineParse,
        .line = std::string{input},
        .index = index,
    });
  };
  bool strong_quote = false;
  bool weak_quote = false;
  bool escaped = false;
  bool expecting_end = false;
  std::string output;
  Substitution mode = Substitution::None;
  std::string name;

  std::size_t index = 0;
  for (std::size_t pos = 0; pos < input.size(); ++index) {
    const char32_t c = core::next_char(input, pos);
    if (expecting_end) {
      if (c == U' ' || c == U'\t') {
        continue;
      }
      if (c == U'#') {
        break;
      }
      return fail(index);
    }
    if (escaped) {
      switch (c) {
      case U'\\':
      case U'\'':
      case U'"':
      case U'$':
      case U' ':
        core::push_char(output, c);
        break;
      case U'n':
        output += '\n';
        break;
      default:
        return fail(index);
      }
      escaped = false;
    } else if (strong_quote) {
      if (c == U'\'') {
        strong_quote = false;
      } else {
        core::push_char(output, c);
      }
    } else if (mode == Substitution::EscapedBlock) {
      if (c == U'}') {
        mode = Substitution::None;
        apply_substitution(data, name, output);
        name.clear();
      } else {
        core::push_char(name, c);
      }
    } else if (mode == Substitution::Block) {
      if (core::is_alphanumeric(c)) {
        core::push_char(name, c);
      } else if (c == U'{' && name.empty()) {
        mode = Substitution::EscapedBlock;
      } else {
        apply_substitution(data, name, output);
        name.clear();
        if (c == U'$') {
          mode = Substitution::Block;
        } else {
          mode = Substitution::None;
          core::push_char(output, c);
        }
      }
    } else if (c == U'$') {
      mode = Substitution::Block;
    } else if (weak_quote) {
      if (c == U'"') {
        weak_quote = false;
      } else if (c == U'\\') {
        escaped = true;
      } else {
        core::push_char(output, c);
      }
    } else if (c == U'\'') {
      strong_quote = true;
    } else if (c == U'"') {
      weak_quote = true;
    } else if (c == U'\\') {
      escaped = true;
    } else if (c == U' ' || c == U'\t') {
      expecting_end = true;
    } else {
      core::push_char(output, c);
    }
  }

  if (mode == Substitution::EscapedBlock || strong_quote || weak_quote) {
    return fail(input.empty() ? 0 : input.size() - 1);
  }
  apply_substitution(data, name, output);
  return output;
}

// `LineParser`: one logical line, its errors at a byte offset into it.
class LineParser {
public:
  LineParser(std::string_view line, Substitutions& data)
      : original_(line), data_(&data), line_(core::trim_end(line)) {}

  std::expected<std::optional<DotenvEntry>, DotenvError> parse() {
    skip_whitespace();
    if (line_.empty() || line_.starts_with('#')) {
      return std::nullopt;
    }
    auto key = parse_key();
    if (!key) {
      return std::unexpected(key.error());
    }
    skip_whitespace();
    if (*key == "export") {
      if (!expect_equal()) {
        key = parse_key();
        if (!key) {
          return std::unexpected(key.error());
        }
        skip_whitespace();
        if (auto equal = expect_equal(); !equal) {
          return std::unexpected(equal.error());
        }
      }
    } else if (auto equal = expect_equal(); !equal) {
      return std::unexpected(equal.error());
    }
    skip_whitespace();

    if (line_.empty() || line_.starts_with('#')) {
      (*data_)[*key] = std::nullopt;
      return DotenvEntry{std::move(*key), std::string{}};
    }
    auto value = parse_value(line_, *data_);
    if (!value) {
      return std::unexpected(value.error());
    }
    (*data_)[*key] = *value;
    return DotenvEntry{std::move(*key), std::move(*value)};
  }

private:
  [[nodiscard]] DotenvError error() const {
    return {.kind = DotenvError::Kind::LineParse, .line = std::string{original_}, .index = pos_};
  }

  static bool ascii_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

  std::expected<std::string, DotenvError> parse_key() {
    if (line_.empty() || (!ascii_alpha(line_[0]) && line_[0] != '_')) {
      return std::unexpected(error());
    }
    std::size_t end = 0;
    while (end < line_.size() &&
           (ascii_alpha(line_[end]) || (line_[end] >= '0' && line_[end] <= '9') ||
            line_[end] == '_' || line_[end] == '.')) {
      ++end;
    }
    pos_ += end;
    std::string key{line_.substr(0, end)};
    line_.remove_prefix(end);
    return key;
  }

  std::expected<void, DotenvError> expect_equal() {
    if (!line_.starts_with('=')) {
      return std::unexpected(error());
    }
    line_.remove_prefix(1);
    pos_ += 1;
    return {};
  }

  void skip_whitespace() {
    const std::string_view rest = core::trim_start(line_);
    pos_ += line_.size() - rest.size();
    line_ = rest;
  }

  std::string_view original_;
  Substitutions* data_;
  std::string_view line_;
  std::size_t pos_ = 0;
};

// `dotenvy::find`: `.env` in `directory` or the nearest of its parents, a directory named `.env`
// passed over. An error other than "not found" stops the search.
std::optional<std::filesystem::path> find(std::filesystem::path directory) {
  directory = directory.lexically_normal();
  if (directory.has_relative_path() && !directory.has_filename()) {
    directory = directory.parent_path();
  }
  while (true) {
    std::filesystem::path candidate = directory / ".env";
    struct stat info{};
    if (::stat(candidate.c_str(), &info) == 0) {
      if (S_ISREG(info.st_mode)) {
        return candidate;
      }
    } else if (errno != ENOENT) {
      return std::nullopt;
    }
    if (!directory.has_relative_path()) {
      return std::nullopt;
    }
    directory = directory.parent_path();
  }
}

} // namespace

std::optional<std::expected<std::string, DotenvError>> DotenvIter::next_line() {
  std::string buf;
  State state = State::Complete;
  while (true) {
    if (rest_.empty()) {
      if (state == State::Complete) {
        return std::nullopt;
      }
      const std::size_t length = buf.size();
      return std::unexpected(DotenvError{
          .kind = DotenvError::Kind::LineParse,
          .line = std::move(buf),
          .index = length,
      });
    }
    // `BufRead::read_line`: up to and including the next new line, refused whole when not UTF-8.
    const std::size_t newline = rest_.find('\n');
    const std::size_t length = newline == std::string_view::npos ? rest_.size() : newline + 1;
    const std::string_view piece = rest_.substr(0, length);
    rest_.remove_prefix(length);
    if (!core::is_valid_utf8(piece)) {
      return std::unexpected(DotenvError{
          .kind = DotenvError::Kind::Io,
          .line = {},
          .index = 0,
      });
    }
    const std::size_t start = buf.size();
    buf += piece;
    if (core::trim_start(buf).starts_with('#')) {
      return std::string{};
    }
    const auto [last, end_state] = eval_end_state(state, std::string_view{buf}.substr(start));
    state = end_state;
    if (state == State::Complete) {
      if (buf.ends_with('\n')) {
        buf.pop_back();
        if (buf.ends_with('\r')) {
          buf.pop_back();
        }
      }
      return buf;
    }
    if (state == State::Comment) {
      buf.resize(start + last);
      return buf;
    }
  }
}

std::optional<std::expected<DotenvEntry, DotenvError>> DotenvIter::next() {
  while (true) {
    auto line = next_line();
    if (!line) {
      return std::nullopt;
    }
    if (!*line) {
      return std::unexpected(std::move(line->error()));
    }
    auto parsed = LineParser(**line, substitution_data_).parse();
    if (!parsed) {
      return std::unexpected(std::move(parsed.error()));
    }
    if (*parsed) {
      return std::move(**parsed);
    }
  }
}

void load_dotenv_from(const std::filesystem::path& directory) {
  const auto path = find(directory);
  if (!path) {
    return;
  }
  std::ifstream file(*path, std::ios::binary);
  if (!file) {
    return;
  }
  const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  if (file.bad()) {
    return;
  }
  std::string_view rest = text;
  if (rest.starts_with("\xEF\xBB\xBF")) {
    rest.remove_prefix(3);
  }
  DotenvIter iter(rest);
  while (auto item = iter.next()) {
    if (!*item) {
      return;
    }
    const auto& [key, value] = **item;
    if (process_var(key)) {
      continue;
    }
    if (value.contains('\0')) {
      // `std::env::set_var`'s panic, at its place in the toolchain upstream's image is built with.
      throw RustPanic(
          std::format("failed to set environment variable `{}` to `{}`: file name contained an "
                      "unexpected NUL byte",
                      os_str_debug(key), os_str_debug(value)),
          "/rustc/48a229ceaefd4985c50990b14116b6d856af0985/library/std/src/env.rs:362:9");
    }
    // NOLINTNEXTLINE(concurrency-mt-unsafe): no thread has started yet.
    ::setenv(key.c_str(), value.c_str(), 1);
  }
}

void load_dotenv() {
  std::error_code error;
  const std::filesystem::path directory = std::filesystem::current_path(error);
  if (!error) {
    load_dotenv_from(directory);
  }
}

} // namespace eros::server::config
