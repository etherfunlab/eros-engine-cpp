// SPDX-License-Identifier: MIT
#pragma once

// `.env` loading as dotenvy 0.15.7 does it: the file found from a directory upwards, read line by
// line with dotenvy's quoting, escapes, `export` prefix, comments and `$NAME` / `${NAME}`
// substitution, each variable set only where the process does not already have it.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace eros::server::config {

// dotenvy's `Error` as its iterator gives it.
struct DotenvError {
  // `LineParse(line, index)`: a line the parser refuses, with the position it stopped at (a byte
  // offset into the line for the key, a code-point index into the value for the value). `Io`: a
  // line that is not UTF-8, which `BufRead::read_line` refuses.
  enum class Kind : std::uint8_t { LineParse, Io } kind;
  std::string line;
  std::size_t index = 0;

  bool operator==(const DotenvError&) const = default;
};

// One variable: its name and its value.
using DotenvEntry = std::pair<std::string, std::string>;

// dotenvy's `Iter` over the text of a `.env` file whose byte-order mark is already removed. A
// substitution reads the process environment first (`std::env::var`), then the values earlier
// lines gave. After an error the iterator goes on with the next line, as dotenvy's does.
class DotenvIter {
public:
  explicit DotenvIter(std::string_view text) : rest_(text) {}

  // The next variable or error; none at the end of the text.
  std::optional<std::expected<DotenvEntry, DotenvError>> next();

private:
  // `QuotedLines::next`: the next logical line, a quoted value spanning several physical ones.
  std::optional<std::expected<std::string, DotenvError>> next_line();

  std::string_view rest_;
  std::unordered_map<std::string, std::optional<std::string>> substitution_data_;
};

// `let _ = dotenvy::dotenv();`: loads the `.env` found from the current directory upwards, if
// any. Every error is ignored; a file that fails part-way leaves the variables of the lines before
// the failure set. A value holding a NUL byte cannot be set, and throws `std::runtime_error` with
// the text of Rust's `set_var` panic. Call it before any thread starts: it calls `setenv`.
void load_dotenv();

// The same, searching from `directory` instead of the current directory.
void load_dotenv_from(const std::filesystem::path& directory);

} // namespace eros::server::config
