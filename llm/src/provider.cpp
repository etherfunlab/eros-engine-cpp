// SPDX-License-Identifier: MIT
#include "eros/llm/provider.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::provider {

namespace {

// `str::replace`: every non-overlapping occurrence of `from`, left to right.
std::string replace_all(std::string_view text, std::string_view from, std::string_view to) {
  std::string out;
  std::size_t pos = 0;
  for (auto at = text.find(from); at != std::string_view::npos; at = text.find(from, pos)) {
    out.append(text.substr(pos, at - pos));
    out.append(to);
    pos = at + from.size();
  }
  out.append(text.substr(pos));
  return out;
}

std::string unescape(std::string_view text) { return replace_all(text, "\\@", "@"); }

} // namespace

std::string to_string(const SlugError& error) {
  struct Display {
    std::string operator()(const SlugError::MultipleAt& e) const {
      return "model slug `" + e.slug +
             "` contains more than one unescaped `@` — a literal `@` "
             "inside a model id must be escaped as `\\@` (in a TOML double-quoted "
             "string, write `\"\\\\@\"`)";
    }
    std::string operator()(const SlugError::EmptyModelId& e) const {
      return "model slug `" + e.slug +
             "` has an empty model id before `@` — if the model id "
             "itself is meant to start with a literal `@` (e.g. an OpenRouter preset "
             "like `@preset/roleplay`), escape it as `\\@` (in a TOML double-quoted "
             "string, write `\"\\\\@\"`)";
    }
    std::string operator()(const SlugError::EmptyProvider& e) const {
      return "model slug `" + e.slug +
             "` has an empty provider name after `@` — if the trailing "
             "`@` is meant to be a literal character in the model id, escape it as `\\@` "
             "(in a TOML double-quoted string, write `\"\\\\@\"`)";
    }
  };
  return std::visit(Display{}, error.value);
}

SplitSlug split_model_slug(std::string_view slug) {
  // `@` and `\` are ASCII, so byte scanning is UTF-8-safe and the split index below is always a
  // char boundary.
  std::vector<std::size_t> ats;
  for (std::size_t i = 0; i < slug.size(); ++i) {
    if (slug[i] == '@' && (i == 0 || slug[i - 1] != '\\')) {
      ats.push_back(i);
    }
  }
  if (ats.empty()) {
    return SplitSlug{std::in_place, unescape(slug), std::nullopt};
  }
  if (ats.size() > 1) {
    return std::unexpected(SlugError{SlugError::MultipleAt{std::string{slug}}});
  }
  const std::string_view id_raw = slug.substr(0, ats.front());
  const std::string_view name = slug.substr(ats.front() + 1);
  if (id_raw.empty()) {
    return std::unexpected(SlugError{SlugError::EmptyModelId{std::string{slug}}});
  }
  if (name.empty()) {
    return std::unexpected(SlugError{SlugError::EmptyProvider{std::string{slug}}});
  }
  return SplitSlug{std::in_place, unescape(id_raw), name};
}

std::string escape_model_id(std::string_view id) { return replace_all(id, "@", "\\@"); }

std::string bare_model_id(std::string_view slug) {
  auto split = split_model_slug(slug);
  return split ? std::move(split->first) : std::string{slug};
}

} // namespace eros::llm::provider
