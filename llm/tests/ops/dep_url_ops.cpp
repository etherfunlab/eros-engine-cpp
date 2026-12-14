// SPDX-License-Identifier: MIT
// `dep.url.*`: URL parsing as the `url` crate (2.5.8) does it, which llm inherits through
// `reqwest::Url` (`detail::CrateUrl`, over ada). ada reports only that a parse failed; the `url`
// crate names the step that failed, so the error text is worked out here.

#include "eros/core/text.hpp"

#include "support/golden_runner.hpp"
#include "url.hpp"

#include <ada.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::testing {

namespace {

constexpr std::string_view RELATIVE_URL = "relative URL without a base";
constexpr std::string_view EMPTY_HOST = "empty host";
constexpr std::string_view INVALID_PORT = "invalid port number";
constexpr std::string_view INVALID_IPV4 = "invalid IPv4 address";
constexpr std::string_view INVALID_IPV6 = "invalid IPv6 address";
constexpr std::string_view INVALID_DOMAIN = "invalid domain character";
constexpr std::string_view IDNA_ERROR = "invalid international domain name";
// A refusal the steps of `parse_error_text` do not account for is the domain step's: it is the
// `url` crate's last word on a host.
constexpr std::string_view UNEXPLAINED = IDNA_ERROR;

bool is_ascii_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_ascii_digit(char c) { return c >= '0' && c <= '9'; }
bool is_ascii_alnum(char c) { return is_ascii_alpha(c) || is_ascii_digit(c); }
char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }

bool is_special_scheme(std::string_view scheme) {
  return scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss" ||
         scheme == "ftp";
}

// The input as the URL parser sees it: leading and trailing C0 controls and spaces removed, tabs
// and newlines removed everywhere.
std::string cleaned(std::string_view raw) {
  const auto is_trimmed = [](char c) { return static_cast<unsigned char>(c) <= 0x20; };
  while (!raw.empty() && is_trimmed(raw.front())) {
    raw.remove_prefix(1);
  }
  while (!raw.empty() && is_trimmed(raw.back())) {
    raw.remove_suffix(1);
  }
  std::string out;
  for (const char c : raw) {
    if (c != '\t' && c != '\n' && c != '\r') {
      out.push_back(c);
    }
  }
  return out;
}

// Whether `host` is a host the parser accepts under `scheme`.
bool host_parses(std::string_view scheme, std::string_view host) {
  return detail::parse_url(std::string{scheme} + "://" + std::string{host} + "/").has_value();
}

// Whether the last label of `domain` (not counting one empty label after a final dot) is all
// digits or `0x` and hex digits, so that the host is read as an IPv4 address.
bool ends_in_a_number(std::string_view domain) {
  if (domain.ends_with('.')) {
    domain.remove_suffix(1);
  }
  const std::string_view label = domain.substr(domain.rfind('.') + 1);
  if (label.empty()) {
    return false;
  }
  if (std::ranges::all_of(label, is_ascii_digit)) {
    return true;
  }
  const bool hex_prefix =
      label.size() >= 2 && label[0] == '0' && (label[1] == 'x' || label[1] == 'X');
  return hex_prefix && std::ranges::all_of(label.substr(2), [](char c) {
           return is_ascii_digit(c) || (ascii_lower(c) >= 'a' && ascii_lower(c) <= 'f');
         });
}

// What the `url` crate says for a host of a special scheme that ada refused.
std::string_view special_host_error(std::string_view host) {
  if (host.starts_with('[')) {
    return INVALID_IPV6;
  }
  if (host.empty()) {
    return EMPTY_HOST;
  }
  // The domain is made of what the IDNA step takes; any other character fails that step first.
  const bool idna_clean = std::ranges::all_of(host, [](char c) {
    return is_ascii_alnum(c) || c == '-' || c == '.' || c == '_' ||
           static_cast<unsigned char>(c) >= 0x80;
  });
  return idna_clean && ends_in_a_number(host) ? INVALID_IPV4 : IDNA_ERROR;
}

bool valid_port(std::string_view port) {
  if (port.size() > 5 || !std::ranges::all_of(port, is_ascii_digit)) {
    return false;
  }
  return port.empty() || std::stoul(std::string{port}) <= std::numeric_limits<std::uint16_t>::max();
}

// The `url` crate's error text for a text ada refused, by the step of the parser that fails:
// no scheme, then the host, then the port.
std::string parse_error_text(std::string_view raw) {
  const std::string input = cleaned(raw);
  std::size_t scheme_end = 0;
  while (scheme_end < input.size() &&
         (is_ascii_alnum(input[scheme_end]) || input[scheme_end] == '+' ||
          input[scheme_end] == '-' || input[scheme_end] == '.')) {
    ++scheme_end;
  }
  if (scheme_end == 0 || !is_ascii_alpha(input[0]) || scheme_end >= input.size() ||
      input[scheme_end] != ':') {
    return std::string{RELATIVE_URL};
  }
  std::string scheme = input.substr(0, scheme_end);
  std::ranges::transform(scheme, scheme.begin(), ascii_lower);
  const bool special = is_special_scheme(scheme);

  std::string_view rest = std::string_view{input}.substr(scheme_end + 1);
  const std::string_view terminators = special ? "/\\?#" : "/?#";
  if (special) {
    rest.remove_prefix(std::min(rest.find_first_not_of("/\\"), rest.size()));
  } else if (rest.starts_with("//")) {
    rest.remove_prefix(2);
  } else {
    return std::string{UNEXPLAINED};
  }
  std::string_view authority =
      rest.substr(0, std::min(rest.find_first_of(terminators), rest.size()));
  authority.remove_prefix(
      authority.rfind('@') == std::string_view::npos ? 0 : authority.rfind('@') + 1);

  std::string_view host = authority;
  std::string_view port;
  if (authority.starts_with('[')) {
    const auto close = authority.find(']');
    if (close == std::string_view::npos) {
      return std::string{INVALID_IPV6};
    }
    host = authority.substr(0, close + 1);
    port = authority.substr(close + 1);
  } else if (const auto colon = authority.find(':'); colon != std::string_view::npos) {
    host = authority.substr(0, colon);
    port = authority.substr(colon);
  }
  if (!host_parses(special ? "http" : scheme, host)) {
    if (special) {
      return std::string{special_host_error(host)};
    }
    return std::string{host.starts_with('[') ? INVALID_IPV6 : INVALID_DOMAIN};
  }
  if (!port.empty() && !valid_port(port.substr(1))) {
    return std::string{INVALID_PORT};
  }
  return std::string{UNEXPLAINED};
}

int hex_value(char c) {
  if (is_ascii_digit(c)) {
    return c - '0';
  }
  const char lower = ascii_lower(c);
  return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

// The `application/x-www-form-urlencoded` decoding of one name or value: `+` is a space, `%XX`
// a byte, anything else as it is; bytes that are not UTF-8 become U+FFFD.
std::string form_decode(std::string_view text) {
  std::string bytes;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '+') {
      bytes.push_back(' ');
    } else if (text[i] == '%' && i + 2 < text.size() && hex_value(text[i + 1]) >= 0 &&
               hex_value(text[i + 2]) >= 0) {
      bytes.push_back(static_cast<char>((hex_value(text[i + 1]) * 16) + hex_value(text[i + 2])));
      i += 2;
    } else {
      bytes.push_back(text[i]);
    }
  }
  return core::from_utf8_lossy(bytes);
}

// `Url::query_pairs`: the `&`-separated segments of the query, empty ones skipped, each split at
// its first `=` and decoded.
core::Value query_pairs(std::string_view query) {
  core::Value pairs = core::Value::array();
  while (!query.empty()) {
    const std::string_view segment = query.substr(0, query.find('&'));
    query.remove_prefix(std::min(segment.size() + 1, query.size()));
    if (segment.empty()) {
      continue;
    }
    const auto equals = segment.find('=');
    const std::string_view name = segment.substr(0, equals);
    const std::string_view value =
        equals == std::string_view::npos ? "" : segment.substr(equals + 1);
    pairs.push_back(core::Value::array({form_decode(name), form_decode(value)}));
  }
  return pairs;
}

// `show` of the URL `input` parses to, or the parse error.
template <class Show> OpResult parsed(const core::Value& input, const Show& show) {
  const auto& text = input.get_ref<const std::string&>();
  const auto url = detail::CrateUrl::parse(text);
  if (!url) {
    return error("ParseError", parse_error_text(text));
  }
  return ok(show(*url));
}

OpTable dep_url_ops() {
  OpTable ops;
  ops["dep.url.parse"] = [](const core::Value& input, CaseContext&) {
    return parsed(input, [](const detail::CrateUrl& url) { return core::Value(url.as_str()); });
  };
  ops["dep.url.query_pairs"] = [](const core::Value& input, CaseContext&) {
    return parsed(input, [](const detail::CrateUrl& url) {
      std::string_view query = url.components().get_search();
      query.remove_prefix(query.empty() ? 0 : 1);
      return query_pairs(query);
    });
  };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_url") { run_area("dep_url", dep_url_ops()); }

} // namespace eros::llm::testing
