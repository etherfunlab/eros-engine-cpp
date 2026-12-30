// SPDX-License-Identifier: MIT
#pragma once

// anyhow 1.0.104's error as upstream's `main` reports it.

#include <string>
#include <vector>

namespace eros::server {

// An `anyhow::Error`: the outermost context, then what it wraps, each of which is the `source()` of
// the one before.
struct AnyhowError {
  std::string context;
  std::vector<std::string> causes;

  bool operator==(const AnyhowError&) const = default;
};

// What Rust's `main` prints for `Err(error)`: `Error: ` and anyhow's `{:?}`, then a new line. The
// causes follow a `Caused by:` line, indented, and numbered from 0 when there is more than one; the
// lines of a cause that has several line up under its first.
std::string render(const AnyhowError& error);

} // namespace eros::server
