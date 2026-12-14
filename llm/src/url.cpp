// SPDX-License-Identifier: MIT
#include "url.hpp"

#include "eros/core/text.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::detail {

namespace {

char ascii_lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }

std::string replace_all(std::string text, std::string_view from, std::string_view to) {
  for (auto at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
    text.replace(at, from.size(), to);
  }
  return text;
}

// Whether `label` is an `xn--` label that is not what an IDNA conversion makes of the label it
// decodes to: ada passes such labels through unchecked, the `url` crate refuses them (UTS #46:
// the decoded label must be valid, and convert back to the same `xn--` label).
bool is_invalid_punycode_label(std::string_view label) {
  std::string lower{label};
  std::ranges::transform(lower, lower.begin(), ascii_lower);
  if (!lower.starts_with("xn--")) {
    return false;
  }
  std::u32string decoded;
  if (!ada::idna::punycode_to_utf32(std::string_view{lower}.substr(4), decoded) ||
      decoded.empty()) {
    return true;
  }
  std::string utf8(ada::idna::utf8_length_from_utf32(decoded.data(), decoded.size()), '\0');
  ada::idna::utf32_to_utf8(decoded.data(), decoded.size(), utf8.data());
  return ada::idna::to_ascii(utf8) != lower;
}

} // namespace

namespace {

// `url` with the crate's host check: none when ada refused the text, or the URL has a special
// scheme and its host holds an invalid `xn--` label.
std::optional<ada::url_aggregator> checked(ada::result<ada::url_aggregator> url) {
  if (!url) {
    return std::nullopt;
  }
  if (url->is_special()) {
    std::string_view host = url->get_hostname();
    for (auto dot = host.find('.');; dot = host.find('.')) {
      if (is_invalid_punycode_label(host.substr(0, dot))) {
        return std::nullopt;
      }
      if (dot == std::string_view::npos) {
        break;
      }
      host.remove_prefix(dot + 1);
    }
  }
  return std::move(*url);
}

// `text` with every `^` replaced by `marker`.
std::string marked(std::string_view text, std::string_view marker) {
  std::string out;
  for (const char c : text) {
    if (c == '^') {
      out += marker;
    } else {
      out.push_back(c);
    }
  }
  return out;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

// The `application/x-www-form-urlencoded` decoding of one name or value: `+` is a space, `%XX` a
// byte, anything else as it is; bytes that are not UTF-8 become U+FFFD.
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

} // namespace

std::optional<ada::url_aggregator> parse_url(std::string_view input) {
  return checked(ada::parse<ada::url_aggregator>(input));
}

std::optional<CrateUrl> CrateUrl::parse(std::string_view input) {
  auto url = parse_url(input);
  if (!url) {
    return std::nullopt;
  }
  if (!input.contains('^')) {
    return CrateUrl{std::move(*url), ""};
  }
  // `^` is no host character, so the marked text parses whenever the text does.
  std::string marker = "ErosCaret";
  while (input.contains(marker)) {
    marker += 'X';
  }
  auto again = parse_url(marked(input, marker));
  if (!again) {
    return CrateUrl{std::move(*url), ""};
  }
  return CrateUrl{std::move(*again), std::move(marker)};
}

std::optional<CrateUrl> CrateUrl::join(std::string_view input) const {
  const std::string base_text = as_str();
  const auto base = parse_url(base_text);
  if (!base) {
    return std::nullopt;
  }
  auto url = checked(ada::parse<ada::url_aggregator>(input, &*base));
  if (!url) {
    return std::nullopt;
  }
  if (!input.contains('^') && !base_text.contains('^')) {
    return CrateUrl{std::move(*url), ""};
  }
  std::string marker = "ErosCaret";
  while (input.contains(marker) || base_text.contains(marker)) {
    marker += 'X';
  }
  const auto marked_base = parse_url(marked(base_text, marker));
  if (!marked_base) {
    return CrateUrl{std::move(*url), ""};
  }
  auto again = checked(ada::parse<ada::url_aggregator>(marked(input, marker), &*marked_base));
  if (!again) {
    return CrateUrl{std::move(*url), ""};
  }
  return CrateUrl{std::move(*again), std::move(marker)};
}

std::string CrateUrl::unmarked(std::string_view text, std::string_view with) const {
  return marker_.empty() ? std::string{text} : replace_all(std::string{text}, marker_, with);
}

std::string CrateUrl::username() const { return unmarked(url_.get_username(), "%5E"); }

std::optional<std::string> CrateUrl::password() const {
  if (url_.get_password().empty()) {
    return std::nullopt;
  }
  return unmarked(url_.get_password(), "%5E");
}

// ada leaves `^` as it is in a query and a fragment, as the crate does.
std::string CrateUrl::query() const {
  std::string_view search = url_.get_search();
  search.remove_prefix(search.empty() ? 0 : 1);
  return unmarked(search, "^");
}

std::string CrateUrl::fragment() const {
  std::string_view hash = url_.get_hash();
  hash.remove_prefix(hash.empty() ? 0 : 1);
  return unmarked(hash, "^");
}

// Both encode `^` in a user name or password; only ada encodes it in a path.
std::string CrateUrl::as_str() const {
  const std::string_view href = url_.get_href();
  if (marker_.empty()) {
    return std::string{href};
  }
  const std::size_t path_at = url_.get_components().pathname_start;
  return unmarked(href.substr(0, path_at), "%5E") + unmarked(href.substr(path_at), "^");
}

std::vector<std::pair<std::string, std::string>> CrateUrl::query_pairs() const {
  std::vector<std::pair<std::string, std::string>> pairs;
  const std::string text = query();
  std::string_view rest = text;
  while (!rest.empty()) {
    const std::string_view segment = rest.substr(0, rest.find('&'));
    rest.remove_prefix(std::min(segment.size() + 1, rest.size()));
    if (segment.empty()) {
      continue;
    }
    const auto equals = segment.find('=');
    const std::string_view name = segment.substr(0, equals);
    const std::string_view value =
        equals == std::string_view::npos ? std::string_view{} : segment.substr(equals + 1);
    pairs.emplace_back(form_decode(name), form_decode(value));
  }
  return pairs;
}

} // namespace eros::llm::detail
