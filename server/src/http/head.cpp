// SPDX-License-Identifier: MIT
#include "http/head.hpp"

#include <boost/beast/core/string.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace eros::server::http {

namespace {

// hyper's `DEFAULT_MAX_HEADERS`.
constexpr std::size_t kMaxHeaders = 100;

// `DecodedLength::MAX_LEN`.
constexpr std::uint64_t kMaxLength = UINT64_MAX - 2;

bool is_name_byte(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         std::string_view{"!#$%&'*+-.^_`|~"}.contains(c);
}

bool is_value_byte(char c) {
  const auto byte = static_cast<unsigned char>(c);
  return byte == '\t' || (byte >= 0x20 && byte != 0x7F);
}

// How many bytes at the start of `text` are ones `is_byte` takes.
std::size_t length_of(std::string_view text, bool (*is_byte)(char)) {
  return static_cast<std::size_t>(std::ranges::find_if_not(text, is_byte) - text.begin());
}

std::string_view trimmed(std::string_view text) {
  const std::size_t start = text.find_first_not_of(" \t");
  if (start == std::string_view::npos) {
    return {};
  }
  return text.substr(start, text.find_last_not_of(" \t") - start + 1);
}

// hyper's `is_chunked_`: what follows the last comma is `chunked`, in a value of ASCII.
bool is_chunked(std::string_view value) {
  // Without a comma, `npos + 1` is the start.
  return std::ranges::none_of(value,
                              [](char c) { return static_cast<unsigned char>(c) >= 0x80; }) &&
         boost::beast::iequals(trimmed(value.substr(value.rfind(',') + 1)),
                               std::string_view{"chunked"});
}

// hyper's `content_length_parse`: digits alone, of a number that fits in 64 bits.
std::optional<std::uint64_t> parse_length(std::string_view value) {
  std::uint64_t length = 0;
  const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), length);
  if (error != std::errc{} || end != value.data() + value.size()) {
    return std::nullopt;
  }
  return length;
}

// The line at the start of `text`, without its end; takes both off `text`.
std::string_view take_line(std::string_view& text) {
  const std::size_t end = text.find('\n');
  std::string_view line = text.substr(0, end);
  text.remove_prefix(end + 1);
  if (line.ends_with('\r')) {
    line.remove_suffix(1);
  }
  return line;
}

} // namespace

std::optional<std::size_t> end_of_head(std::string_view text, std::size_t seen) {
  // The line's end that has been seen may be the first of the two.
  for (std::size_t at = text.find('\n', seen - std::min<std::size_t>(seen, 3));
       at != std::string_view::npos; at = text.find('\n', at + 1)) {
    const std::string_view rest = text.substr(at + 1);
    if (rest.starts_with('\n')) {
      return at + 2;
    }
    if (rest.starts_with("\r\n")) {
      return at + 3;
    }
  }
  return std::nullopt;
}

std::optional<unsigned> headers_refusal(std::string_view lines, std::size_t count) {
  for (std::size_t read = 0;; ++read) {
    if (lines.starts_with('\n') || lines.starts_with("\r\n")) {
      return std::nullopt;
    }
    const std::size_t name = length_of(lines, is_name_byte);
    lines.remove_prefix(name);
    if (name == 0 || !lines.starts_with(':')) {
      return 400;
    }
    lines.remove_prefix(1);
    lines.remove_prefix(length_of(lines, is_value_byte));
    if (lines.starts_with('\r')) {
      lines.remove_prefix(1);
    }
    if (!lines.starts_with('\n')) {
      return 400;
    }
    if (read == count) {
      return 431;
    }
    lines.remove_prefix(1);
  }
}

Head read_head(std::string_view head) {
  Head out;
  if (!head.contains('\n')) {
    out.text = head;
    return out;
  }
  const std::string_view request_line = take_line(head);
  out.text.append(request_line).append("\r\n");
  out.refusal = headers_refusal(head, kMaxHeaders);
  const auto refuse = [&out](unsigned status) { out.refusal = out.refusal.value_or(status); };

  bool encoded = false;
  bool measured = false;
  std::optional<std::uint64_t> length;
  while (head.contains('\n')) {
    const std::string_view line = take_line(head);
    const std::string_view name = line.substr(0, line.find(':'));
    const std::string_view value = trimmed(line.substr(std::min(name.size() + 1, line.size())));
    if (boost::beast::iequals(name, std::string_view{"transfer-encoding"})) {
      if (request_line.ends_with("HTTP/1.0")) {
        refuse(400);
      }
      encoded = true;
      // The last one counts.
      out.chunked = is_chunked(value);
    } else if (boost::beast::iequals(name, std::string_view{"content-length"})) {
      measured = true;
      // Beside a transfer encoding a length counts for nothing.
      if (encoded) {
        continue;
      }
      const auto parsed = parse_length(value);
      if (!parsed || length.value_or(*parsed) != *parsed) {
        refuse(400);
      } else if (*parsed > kMaxLength) {
        refuse(431);
      }
      length = parsed;
    } else {
      out.text.append(line).append("\r\n");
    }
  }
  out.text += head;
  if (encoded && !out.chunked) {
    refuse(400);
  }
  out.length = length.value_or(0);
  out.ambiguous = encoded && measured;
  return out;
}

} // namespace eros::server::http
