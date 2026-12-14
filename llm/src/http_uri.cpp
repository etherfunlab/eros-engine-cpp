// SPDX-License-Identifier: MIT
#include "http_uri.hpp"

#include "eros/core/text.hpp"
#include "rust_parse.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::http::detail {

namespace {

// `MAX_LEN`: the longest URI text.
constexpr std::size_t MAX_LEN = std::numeric_limits<std::uint16_t>::max() - 1U;
// `MAX_SCHEME_LEN`.
constexpr std::size_t MAX_SCHEME_LEN = 64;
// `MAX_COLONS` of an authority: an IPv6 address and its port.
constexpr unsigned MAX_COLONS = 8;

bool is_alphanumeric(unsigned char b) {
  return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9');
}

// `SCHEME_CHARS`: the bytes a scheme is read over; `:` ends it.
bool is_scheme_char(unsigned char b) {
  return is_alphanumeric(b) || b == '+' || b == '-' || b == '.' || b == ':' || b == '~';
}

// `URI_CHARS`: the bytes an authority may hold as they are (`/`, `?` and `#` end it).
bool is_uri_char(unsigned char b) {
  return is_alphanumeric(b) ||
         std::string_view{"!#$&'()*+,-./:;=?@[]_~"}.contains(static_cast<char>(b));
}

// `validate_authority_bytes`: where the authority at the start of `s` ends, or none.
std::optional<std::size_t> authority_end(std::string_view s) {
  if (s.empty()) {
    return std::nullopt;
  }
  unsigned colons = 0;
  bool start_bracket = false;
  bool end_bracket = false;
  bool has_percent = false;
  std::size_t end = s.size();
  std::size_t at_sign = s.size();
  for (std::size_t i = 0; i < s.size(); ++i) {
    const auto b = static_cast<unsigned char>(s[i]);
    if (b == '/' || b == '?' || b == '#') {
      end = i;
      break;
    }
    if (!is_uri_char(b)) {
      if (b != '%') {
        return std::nullopt;
      }
      has_percent = true;
    } else if (b == ':') {
      if (colons >= MAX_COLONS) {
        return std::nullopt;
      }
      ++colons;
    } else if (b == '[') {
      if (has_percent || start_bracket) {
        return std::nullopt;
      }
      start_bracket = true;
    } else if (b == ']') {
      if (!start_bracket || end_bracket) {
        return std::nullopt;
      }
      end_bracket = true;
      colons = 0;
      has_percent = false;
    } else if (b == '@') {
      at_sign = i;
      colons = 0;
      has_percent = false;
    }
  }
  if (start_bracket != end_bracket || colons > 1 || (end > 0 && at_sign == end - 1) ||
      has_percent) {
    return std::nullopt;
  }
  return end;
}

// `PATH_MAP`'s valid class: bytes a path may hold as they are.
bool is_path_byte(unsigned char b) {
  return b == 0x21 || b == '"' || (b >= 0x24 && b <= 0x3B) || b == 0x3D ||
         (b >= 0x40 && b <= 0x5F) || (b >= 0x61 && b <= 0x7E);
}

// `QUERY_MAP`'s valid class.
bool is_query_byte(unsigned char b) {
  return b == 0x21 || (b >= 0x24 && b <= 0x3B) || b == 0x3D || (b >= 0x3F && b <= 0x7E);
}

// `PathAndQuery::from_shared`: the text up to its fragment, or none when http refuses it.
std::optional<std::string> path_and_query(std::string_view s) {
  if (s.empty() || s.size() > MAX_LEN) {
    return std::nullopt;
  }
  if (s == "*") {
    return std::string{s};
  }
  if (s[0] != '/' && s[0] != '?' && s[0] != '#') {
    return std::nullopt;
  }
  std::size_t i = 0;
  bool query = false;
  bool high = false;
  std::size_t fragment = s.size();
  for (; i < s.size(); ++i) {
    const auto b = static_cast<unsigned char>(s[i]);
    if (b == '?') {
      query = true;
      ++i;
      break;
    }
    if (b == '#') {
      fragment = i;
      break;
    }
    if (b >= 0x80) {
      high = true;
    } else if (!is_path_byte(b)) {
      return std::nullopt;
    }
  }
  if (query) {
    for (; i < s.size(); ++i) {
      const auto b = static_cast<unsigned char>(s[i]);
      if (b == '#') {
        fragment = i;
        break;
      }
      if (b >= 0x80) {
        high = true;
      } else if (!is_query_byte(b)) {
        return std::nullopt;
      }
    }
  }
  const std::string_view data = s.substr(0, fragment);
  if (high && !core::is_valid_utf8(data)) {
    return std::nullopt;
  }
  return std::string{data};
}

// `Scheme2::parse`: the scheme at the start of `s` and the length of it with its `://`; a length
// of zero when `s` does not start with one. None when the scheme is too long.
std::optional<std::pair<std::string, std::size_t>> scheme_of(std::string_view s) {
  // `prefix` is lower case.
  const auto starts_with_ignoring_case = [s](std::string_view prefix) {
    return s.size() >= prefix.size() &&
           std::ranges::equal(s.substr(0, prefix.size()), prefix, [](char c, char p) {
             return (c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) == p;
           });
  };
  if (starts_with_ignoring_case("http://")) {
    return std::pair{std::string{"http"}, std::size_t{7}};
  }
  if (starts_with_ignoring_case("https://")) {
    return std::pair{std::string{"https"}, std::size_t{8}};
  }
  if (s.size() > 3) {
    for (std::size_t i = 0; i < s.size(); ++i) {
      const auto b = static_cast<unsigned char>(s[i]);
      if (!is_scheme_char(b)) {
        break;
      }
      if (b == ':') {
        if (s.size() < i + 3 || s.substr(i + 1, 2) != "//") {
          break;
        }
        if (i > MAX_SCHEME_LEN) {
          return std::nullopt;
        }
        return std::pair{std::string{s.substr(0, i)}, i + 3};
      }
    }
  }
  return std::pair{std::string{}, std::size_t{0}};
}

} // namespace

std::optional<std::string_view> Uri::host() const {
  if (authority.empty()) {
    return std::nullopt;
  }
  const std::string_view auth = authority;
  std::string_view host_port = auth.substr(auth.rfind('@') + 1);
  if (host_port.starts_with('[')) {
    return host_port.substr(0, host_port.find(']') + 1);
  }
  return host_port.substr(0, host_port.find(':'));
}

std::optional<std::uint16_t> Uri::port() const {
  const std::size_t colon = authority.rfind(':');
  if (colon == std::string::npos) {
    return std::nullopt;
  }
  const auto value = llm::detail::parse_usize(std::string_view{authority}.substr(colon + 1));
  if (!value || *value > std::numeric_limits<std::uint16_t>::max()) {
    return std::nullopt;
  }
  return static_cast<std::uint16_t>(*value);
}

std::string_view Uri::path() const {
  if (path_and_query.empty() && scheme.empty()) {
    return {};
  }
  const std::string_view path = std::string_view{path_and_query}.substr(
      0, path_and_query == "*" ? std::string::npos : path_and_query.find('?'));
  return path.empty() ? std::string_view{"/"} : path;
}

std::optional<std::string_view> Uri::query() const {
  const std::size_t mark = path_and_query == "*" ? std::string::npos : path_and_query.find('?');
  if (mark == std::string::npos) {
    return std::nullopt;
  }
  return std::string_view{path_and_query}.substr(mark + 1);
}

bool authority_accepted(std::string_view text) {
  const auto end = authority_end(text);
  return end && *end == text.size();
}

std::optional<Uri> parse_uri(std::string_view text) {
  if (text.empty() || text.size() > MAX_LEN) {
    return std::nullopt;
  }
  if (text.size() == 1 && (text[0] == '/' || text[0] == '*')) {
    return Uri{.scheme = {}, .authority = {}, .path_and_query = std::string{text}};
  }
  if (text.size() == 1) {
    if (!authority_accepted(text)) {
      return std::nullopt;
    }
    return Uri{.scheme = {}, .authority = std::string{text}, .path_and_query = {}};
  }
  if (text[0] == '/') {
    auto path = path_and_query(text);
    if (!path) {
      return std::nullopt;
    }
    return Uri{.scheme = {}, .authority = {}, .path_and_query = std::move(*path)};
  }

  auto scheme = scheme_of(text);
  if (!scheme) {
    return std::nullopt;
  }
  const std::string_view rest = text.substr(scheme->second);
  const auto end = authority_end(rest);
  if (!end) {
    return std::nullopt;
  }
  if (scheme->first.empty()) {
    if (*end != rest.size()) {
      return std::nullopt;
    }
    return Uri{.scheme = {}, .authority = std::string{rest}, .path_and_query = {}};
  }
  if (*end == 0) {
    return std::nullopt;
  }
  Uri uri{
      .scheme = std::move(scheme->first),
      .authority = std::string{rest.substr(0, *end)},
      .path_and_query = "/",
  };
  if (*end < rest.size()) {
    auto path = path_and_query(rest.substr(*end));
    if (!path) {
      return std::nullopt;
    }
    uri.path_and_query = std::move(*path);
  }
  return uri;
}

std::string to_string(const Uri& uri) {
  std::string text;
  if (!uri.scheme.empty()) {
    text += uri.scheme;
    text += "://";
  }
  text += uri.authority;
  text += uri.path();
  if (const auto query = uri.query()) {
    text += '?';
    text += *query;
  }
  return text;
}

} // namespace eros::llm::http::detail
