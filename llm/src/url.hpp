// SPDX-License-Identifier: MIT
#pragma once

// `url::Url` (url 2.5.8), the URL type reqwest parses into, over ada. ada follows the WHATWG URL
// standard; it differs from the `url` crate in two places that this type adjusts: ada accepts an
// `xn--` label that does not decode to a valid IDNA label converting back to itself (the crate
// refuses it), and ada percent-encodes `^` in a path (the crate leaves it).

#include <ada.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::detail {

// `ada::parse`, refusing the hosts of special schemes that hold an invalid `xn--` label. Every `^`
// of a path comes back percent-encoded; `CrateUrl` keeps it.
std::optional<ada::url_aggregator> parse_url(std::string_view input);

class CrateUrl {
public:
  // `Url::parse(input)`: nothing when the crate refuses the text.
  static std::optional<CrateUrl> parse(std::string_view input);

  // `Url::join(input)`: `input` parsed with this URL as its base; nothing when the crate refuses
  // it.
  [[nodiscard]] std::optional<CrateUrl> join(std::string_view input) const;

  // The URL as ada holds it, with every `^` of the input in its place replaced by a marker that no
  // percent-encoding touches; a scheme, host or port never holds one. Setters may be called on it.
  // Read the user information, query and fragment through the accessors below, and the path
  // through `as_str`.
  [[nodiscard]] ada::url_aggregator& components() { return url_; }
  [[nodiscard]] const ada::url_aggregator& components() const { return url_; }

  // `Url::username` / `Url::password`: the percent-encoded user name, and the password or nothing
  // when it is empty.
  [[nodiscard]] std::string username() const;
  [[nodiscard]] std::optional<std::string> password() const;

  // `Url::query` / `Url::fragment`: the text after `?` / `#`, empty when there is none.
  [[nodiscard]] std::string query() const;
  [[nodiscard]] std::string fragment() const;

  // `Url::query_pairs`: the `&`-separated segments of the query, empty ones skipped, each split at
  // its first `=` into a name and a value, each form-decoded (`+` a space, `%XX` a byte) as lossy
  // UTF-8.
  [[nodiscard]] std::vector<std::pair<std::string, std::string>> query_pairs() const;

  // `Url::as_str`: the serialisation.
  [[nodiscard]] std::string as_str() const;

private:
  CrateUrl(ada::url_aggregator url, std::string marker)
      : url_(std::move(url)), marker_(std::move(marker)) {}

  // `text` with the marker put back as `with`.
  [[nodiscard]] std::string unmarked(std::string_view text, std::string_view with) const;

  ada::url_aggregator url_;
  // Empty when the input holds no `^`.
  std::string marker_;
};

} // namespace eros::llm::detail
