// SPDX-License-Identifier: MIT
#pragma once

// `http::Uri` (http 1.5.0): a URI text as `Uri::from_shared` splits and checks it. reqwest turns
// every URL into one before sending (`try_uri`), tower-http's redirect layer turns every resolved
// `Location` into one, and hyper-util reads a proxy variable as one.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::llm::http::detail {

struct Uri {
  // Without `://`; empty when the text has none.
  std::string scheme;
  // Empty when the text has none.
  std::string authority;
  // The path and the query, without the fragment; empty when the text has neither.
  std::string path_and_query;

  // `Uri::host`: the host of the authority, an IPv6 address with its brackets; none without an
  // authority.
  [[nodiscard]] std::optional<std::string_view> host() const;
  // `Uri::port_u16`: the number after the authority's last `:`, none when it is not a `u16`.
  [[nodiscard]] std::optional<std::uint16_t> port() const;
  // `Uri::path`: `/` for an empty path of a URI with a scheme or a path, empty otherwise.
  [[nodiscard]] std::string_view path() const;
  // `Uri::query`.
  [[nodiscard]] std::optional<std::string_view> query() const;
};

// `Uri::from_shared` (what `Uri::try_from(String)` and `str::parse` call): none when http refuses
// the text.
std::optional<Uri> parse_uri(std::string_view text);

// `Authority::try_from(&str)`: whether `text` is an authority and nothing else.
bool authority_accepted(std::string_view text);

// `Uri`'s Display: `scheme://` when it has a scheme, the authority, the path, `?query`.
std::string to_string(const Uri& uri);

} // namespace eros::llm::http::detail
