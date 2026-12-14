// SPDX-License-Identifier: MIT
#pragma once

// Model-slug to provider routing primitives. At most one unescaped `@` splits
// `<model id>@<provider name>`; the two-byte sequence `\@` escapes a literal `@` inside a model
// id. No `@` means the built-in OpenRouter.

#include "eros/core/text.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/model_config.hpp"

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::provider {

// One custom OpenAI-compatible endpoint from the `[providers]` block. `base_url` is the complete
// chat-completions URL, posted verbatim; `api_key` comes from the `<NAME>_API_KEY` environment
// variable at boot. `headers` is the entry's config-declared `headers` table, applied per request,
// and `body_rules` its `[[providers.<name>.body]]` rules, applied per request to chat bodies; both
// are empty by default.
struct ProviderEndpoint {
  std::string base_url;
  std::string api_key;
  http::HeaderMap headers;
  std::vector<model_config::BodyRule> body_rules;

  bool operator==(const ProviderEndpoint&) const = default;
};

// Why a model slug failed to parse. Each variant carries the offending slug, so boot errors are
// self-locating.
struct SlugError {
  // More than one unescaped `@`.
  struct MultipleAt {
    std::string slug;
    bool operator==(const MultipleAt&) const = default;
  };
  // Nothing before the separator (`@venice`).
  struct EmptyModelId {
    std::string slug;
    bool operator==(const EmptyModelId&) const = default;
  };
  // Nothing after the separator (`x@`).
  struct EmptyProvider {
    std::string slug;
    bool operator==(const EmptyProvider&) const = default;
  };

  std::variant<MultipleAt, EmptyModelId, EmptyProvider> value;
  bool operator==(const SlugError&) const = default;
};

// The text of the error: it names the slug and teaches the `\@` escape.
std::string to_string(const SlugError& error);

// The unescaped model id and the provider name, `nullopt` for the built-in OpenRouter. The name is
// a view into `slug`, so a temporary string is refused.
using SplitSlug = std::expected<std::pair<std::string, std::optional<std::string_view>>, SlugError>;

// Splits a config model slug. Only the two-byte sequence `\@` is an escape; every other backslash
// is an ordinary model-id byte, so a trailing lone `\` stays in the id.
SplitSlug split_model_slug(std::string_view slug);
SplitSlug split_model_slug(core::StringTemporary auto&&) = delete;

// Escapes literal `@` bytes in a model id, so that the result round-trips through
// `split_model_slug` when a `@provider` suffix is appended. The identity for ids without `@`.
std::string escape_model_id(std::string_view id);

// The suffix-stripped, unescaped model id: what the model-keyed config tables and the wire `model`
// field use. The raw string when the slug is not valid grammar.
std::string bare_model_id(std::string_view slug);

} // namespace eros::llm::provider
