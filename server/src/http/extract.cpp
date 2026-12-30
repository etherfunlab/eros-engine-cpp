// SPDX-License-Identifier: MIT
#include "http/extract.hpp"

#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"

#include <boost/beast/core/string.hpp>
#include <boost/beast/http/field.hpp>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::http {

namespace {

// mime's `TOKEN_MAP`: RFC 7230's `tchar`.
bool is_token(unsigned char c) {
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
    return true;
  }
  return std::string_view{"!#$%&'*+-.^_`|~"}.contains(static_cast<char>(c));
}

// mime's `is_restricted_quoted_char`.
bool is_restricted_quoted_char(unsigned char c) { return c > 31 && c != 127; }

// What of a media type `json_content_type` reads: the type, the subtype, and the suffix after the
// last `+` of the subtype, as written (mime compares them without regard to ASCII case).
struct MediaType {
  std::string_view type;
  std::string_view subtype;
  std::optional<std::string_view> suffix;
};

// mime 0.3.17's `parse`: none where it refuses the text.
std::optional<MediaType> parse_mime(std::string_view s) {
  if (s == "*/*") {
    return MediaType{.type = "*", .subtype = "*", .suffix = std::nullopt};
  }
  std::size_t i = 0;
  // The top level.
  std::size_t slash = 0;
  for (;; ++i) {
    if (i == s.size()) {
      return std::nullopt;
    }
    const auto c = static_cast<unsigned char>(s[i]);
    if (is_token(c)) {
      continue;
    }
    if (c == '/' && i > 0) {
      slash = i;
      break;
    }
    return std::nullopt;
  }
  // The sublevel.
  std::size_t start = slash + 1;
  std::optional<std::size_t> plus;
  std::size_t end = s.size();
  bool params = false;
  for (++i;; ++i) {
    if (i == s.size()) {
      break;
    }
    const auto c = static_cast<unsigned char>(s[i]);
    if (c == '+' && i > start) {
      plus = i;
    } else if (c == ';' && i > start) {
      end = i;
      params = true;
      break;
    } else if (!is_token(c)) {
      return std::nullopt;
    }
  }
  const MediaType out{
      .type = s.substr(0, slash),
      .subtype = s.substr(slash + 1, (plus ? *plus : end) - slash - 1),
      .suffix = plus ? std::optional{s.substr(*plus + 1, end - *plus - 1)} : std::nullopt,
  };
  if (!params) {
    return out;
  }
  // `params_from_str`: each `name=value`, the value a token or a quoted string.
  start = end + 1;
  ++i;
  while (start < s.size()) {
    // The name; a space where a name would start is skipped.
    bool skipped = false;
    for (;; ++i) {
      if (i == s.size()) {
        return std::nullopt;
      }
      const auto c = static_cast<unsigned char>(s[i]);
      if (c == ' ' && i == start) {
        start = ++i;
        skipped = true;
        break;
      }
      if (is_token(c)) {
        continue;
      }
      if (c == '=' && i > start) {
        start = ++i;
        break;
      }
      return std::nullopt;
    }
    if (skipped) {
      continue;
    }
    // The value.
    bool quoted = false;
    for (;; ++i) {
      if (quoted) {
        if (i == s.size()) {
          return std::nullopt;
        }
        const auto c = static_cast<unsigned char>(s[i]);
        if (c == '"' && i > start) {
          ++i;
          break;
        }
        if (!is_restricted_quoted_char(c)) {
          return std::nullopt;
        }
        continue;
      }
      if (i == s.size()) {
        start = s.size();
        break;
      }
      const auto c = static_cast<unsigned char>(s[i]);
      if (c == '"' && i == start) {
        quoted = true;
        start = i + 1;
      } else if (c == ';' && i > start) {
        start = ++i;
        break;
      } else if (!is_token(c)) {
        return std::nullopt;
      }
    }
    if (quoted) {
      // After a quoted value: spaces, then `;` or the end.
      for (;; ++i) {
        if (i == s.size()) {
          start = s.size();
          break;
        }
        if (s[i] == ';') {
          start = ++i;
          break;
        }
        if (s[i] != ' ') {
          return std::nullopt;
        }
      }
    }
  }
  return out;
}

// `HeaderValue::to_str`: visible ASCII and tabs only.
bool visible_ascii(std::string_view value) {
  return std::ranges::all_of(value, [](char ch) {
    const auto c = static_cast<unsigned char>(ch);
    return c == '\t' || (c >= 32 && c < 127);
  });
}

} // namespace

bool json_content_type(const boost::beast::http::request_header<>& head) {
  const auto found = head.find(boost::beast::http::field::content_type);
  if (found == head.end()) {
    return false;
  }
  const std::string_view value = found->value();
  if (!visible_ascii(value)) {
    return false;
  }
  const auto mime = parse_mime(value);
  if (!mime) {
    return false;
  }
  return boost::beast::iequals(mime->type, std::string_view{"application"}) &&
         (boost::beast::iequals(mime->subtype, std::string_view{"json"}) ||
          (mime->suffix && boost::beast::iequals(*mime->suffix, std::string_view{"json"})));
}

std::expected<core::Uuid, Rejection> path_uuid(const Request& request, std::string_view key) {
  const std::string* raw = request.param(key);
  const std::string_view segment = raw == nullptr ? std::string_view{} : std::string_view{*raw};
  // percent_encoding's `percent_decode`: `%` and two hex digits is a byte, any other `%` itself.
  const auto hex = [](char c) -> std::optional<unsigned> {
    if (c >= '0' && c <= '9') {
      return static_cast<unsigned>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
      return static_cast<unsigned>(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
      return static_cast<unsigned>(c - 'A' + 10);
    }
    return std::nullopt;
  };
  std::string decoded;
  for (std::size_t i = 0; i < segment.size(); ++i) {
    const auto high = i + 2 < segment.size() ? hex(segment[i + 1]) : std::nullopt;
    const auto low = i + 2 < segment.size() ? hex(segment[i + 2]) : std::nullopt;
    if (segment[i] == '%' && high && low) {
      decoded += static_cast<char>((*high << 4U) | *low);
      i += 2;
    } else {
      decoded += segment[i];
    }
  }
  if (!core::is_valid_utf8(decoded)) {
    return std::unexpected(Rejection{
        .status = 400,
        .body = "Invalid URL: Invalid UTF-8 in `" + std::string{key} + "`",
    });
  }
  auto id = core::Uuid::parse_str(decoded);
  if (!id) {
    return std::unexpected(path_uuid_rejection(key, decoded, id.error()));
  }
  return *id;
}

boost::asio::awaitable<std::expected<std::string, Rejection>> json_body(Request request) {
  if (!json_content_type(request.head)) {
    co_return std::unexpected(missing_json_content_type());
  }
  co_return co_await request.read_body();
}

} // namespace eros::server::http
