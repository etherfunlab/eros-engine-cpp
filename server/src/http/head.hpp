// SPDX-License-Identifier: MIT
#pragma once

// The head of a request as hyper reads it: where it ends, the grammar of its header lines
// (httparse's), and how it frames the body.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::http {

// One past the empty line that ends a head at the start of `text`; none when there is no such line.
// The first `seen` bytes are known not to hold the whole of it. A line may end without its carriage
// return.
std::optional<std::size_t> end_of_head(std::string_view text, std::size_t seen);

// How httparse's `parse_headers` takes `lines`, which end with an empty one, with room for `count`
// headers: none when it reads them, else the status hyper answers the error with.
std::optional<unsigned> headers_refusal(std::string_view lines, std::size_t count);

struct Head {
  // The request line and the headers, each line with its carriage return, but for the headers that
  // frame the body (`Transfer-Encoding`, `Content-Length`): what is left for Beast to parse.
  std::string text;
  // The status hyper refuses the head with, for its headers or for how they frame the body.
  std::optional<unsigned> refusal;
  // The body comes in chunks; else it has `length` bytes.
  bool chunked = false;
  std::uint64_t length = 0;
  // A head with both headers is read as chunked, and hyper ends the connection after it.
  bool ambiguous = false;
};

// Reads a head. Of the start of one only `text` is of use.
Head read_head(std::string_view head);

} // namespace eros::server::http
