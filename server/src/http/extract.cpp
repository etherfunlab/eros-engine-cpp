// SPDX-License-Identifier: MIT
#include "http/extract.hpp"

#include "rust_parse.hpp"

#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"

#include <boost/beast/core/string.hpp>
#include <boost/beast/http/field.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::http {

namespace {

constexpr std::string_view EVENT_STREAM = "text/event-stream";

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

// The parameter `key`, percent-decoded.
std::expected<std::string, Rejection> decoded_param(const Request& request, std::string_view key) {
  const std::string* raw = request.param(key);
  std::string decoded =
      percent_decode(raw == nullptr ? std::string_view{} : std::string_view{*raw});
  if (!core::is_valid_utf8(decoded)) {
    return std::unexpected(Rejection{
        .status = 400,
        .body = "Invalid URL: Invalid UTF-8 in `" + std::string{key} + "`",
    });
  }
  return decoded;
}

std::expected<core::Uuid, Rejection> parse_param(std::string_view key, std::string_view text) {
  const auto id = core::Uuid::parse_str(text);
  if (!id) {
    return std::unexpected(path_uuid_rejection(key, text, id.error()));
  }
  return *id;
}

// The parameters `keys` as ids, each checked for UTF-8 before the first is parsed.
template <std::size_t N>
std::expected<std::array<core::Uuid, N>, Rejection>
parse_params(const Request& request, const std::array<std::string_view, N>& keys) {
  std::array<std::string, N> texts;
  for (std::size_t i = 0; i < N; ++i) {
    auto decoded = decoded_param(request, keys.at(i));
    if (!decoded) {
      return std::unexpected(std::move(decoded.error()));
    }
    texts.at(i) = std::move(*decoded);
  }
  std::array<core::Uuid, N> ids;
  for (std::size_t i = 0; i < N; ++i) {
    const auto id = parse_param(keys.at(i), texts.at(i));
    if (!id) {
      return std::unexpected(id.error());
    }
    ids.at(i) = *id;
  }
  return ids;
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

bool wants_stream(const boost::beast::http::request_header<>& head, bool body_flag) {
  if (body_flag) {
    return true;
  }
  // What comes before the next `separator`; `rest` moves past it.
  const auto next = [](std::string_view& rest, char separator) {
    const std::size_t end = std::min(rest.find(separator), rest.size());
    const std::string_view piece = core::trim(rest.substr(0, end));
    rest.remove_prefix(std::min(end + 1, rest.size()));
    return piece;
  };
  const auto refuses = [](std::string_view parameter) {
    const std::size_t equals = parameter.find('=');
    if (equals == std::string_view::npos ||
        !boost::beast::iequals(core::trim(parameter.substr(0, equals)), std::string_view{"q"})) {
      return false;
    }
    const auto q = llm::detail::parse_f64(core::trim(parameter.substr(equals + 1)));
    // Upstream reads an `f32`, in which a tiny number is zero.
    return q && static_cast<float>(*q) == 0.0F;
  };
  const auto accepts = head.equal_range(boost::beast::http::field::accept);
  for (auto field = accepts.first; field != accepts.second; ++field) {
    std::string_view ranges = field->value();
    if (!visible_ascii(ranges)) {
      continue;
    }
    while (!ranges.empty()) {
      const std::string_view range = next(ranges, ',');
      std::string_view parameters = range;
      bool asked = boost::beast::iequals(next(parameters, ';'), EVENT_STREAM);
      while (asked && !parameters.empty()) {
        asked = !refuses(next(parameters, ';'));
      }
      if (asked) {
        return true;
      }
    }
  }
  return false;
}

std::string percent_decode(std::string_view text) {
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
  for (std::size_t i = 0; i < text.size(); ++i) {
    const auto high = i + 2 < text.size() ? hex(text[i + 1]) : std::nullopt;
    const auto low = i + 2 < text.size() ? hex(text[i + 2]) : std::nullopt;
    if (text[i] == '%' && high && low) {
      decoded += static_cast<char>((*high << 4U) | *low);
      i += 2;
    } else {
      decoded += text[i];
    }
  }
  return decoded;
}

std::expected<core::Uuid, Rejection> path_uuid(const Request& request, std::string_view key) {
  const auto decoded = decoded_param(request, key);
  if (!decoded) {
    return std::unexpected(decoded.error());
  }
  return parse_param(key, *decoded);
}

std::expected<std::pair<core::Uuid, core::Uuid>, Rejection>
path_uuids(const Request& request, std::string_view first, std::string_view second) {
  const auto ids = parse_params(request, std::array{first, second});
  if (!ids) {
    return std::unexpected(ids.error());
  }
  return std::pair{(*ids)[0], (*ids)[1]};
}

std::expected<std::array<core::Uuid, 3>, Rejection> path_uuids(const Request& request,
                                                               std::string_view first,
                                                               std::string_view second,
                                                               std::string_view third) {
  return parse_params(request, std::array{first, second, third});
}

boost::asio::awaitable<std::expected<std::string, Rejection>> json_body(Request request) {
  if (!json_content_type(request.head)) {
    co_return std::unexpected(missing_json_content_type());
  }
  co_return co_await request.read_body();
}

} // namespace eros::server::http
