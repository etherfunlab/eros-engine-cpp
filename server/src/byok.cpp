// SPDX-License-Identifier: MIT
#include "byok.hpp"

#include "dto.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/byok.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/provider.hpp"
#include "eros/llm/regex.hpp"
#include "url.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::byok {

namespace {

using core::json::JsonReader;

std::vector<std::string> read_strings(JsonReader& r) {
  r.begin_array("a sequence");
  std::vector<std::string> out;
  while (r.next_element()) {
    out.push_back(r.read_string());
  }
  return out;
}

std::map<std::string, std::string> read_string_map(JsonReader& r) {
  r.begin_object("a map");
  std::map<std::string, std::string> out;
  while (auto key = r.next_key()) {
    out.insert_or_assign(std::move(*key), r.read_string());
  }
  return out;
}

ByokProvider read_provider(JsonReader& r) {
  static constexpr std::array<std::string_view, 3> kFields{"chat", "api_key", "headers"};
  static constexpr std::array kDefaults{false, false, true};
  std::optional<std::string> chat;
  std::optional<std::string> api_key;
  std::optional<std::map<std::string, std::string>> headers;
  dto::read_struct(r, "struct ByokProvider", kFields, kDefaults, true, [&](std::size_t i) {
    if (i == 0) {
      chat = r.read_string();
    } else if (i == 1) {
      api_key = r.read_string();
    } else {
      headers = dto::optional(r, read_string_map);
    }
  });
  if (!chat) {
    r.missing_field("chat");
  }
  if (!api_key) {
    r.missing_field("api_key");
  }
  return ByokProvider{
      .chat = std::move(*chat),
      .api_key = std::move(*api_key),
      .headers = std::move(headers),
  };
}

std::map<std::string, ByokProvider> read_providers(JsonReader& r) {
  r.begin_object("a map");
  std::map<std::string, ByokProvider> out;
  while (auto key = r.next_key()) {
    out.insert_or_assign(std::move(*key), read_provider(r));
  }
  return out;
}

// An untagged enum's variants, tried in order on the buffered value.
template <class T, class... Reads>
std::optional<T> first_variant(std::string_view content, Reads... reads) {
  const auto attempt = [content](auto read) -> std::optional<T> {
    JsonReader sub(content, JsonReader::Source::Str, {.raw_value_key = false});
    try {
      return T{.value = read(sub)};
    } catch (const core::json::DecodeFailure&) {
      return std::nullopt;
    }
  };
  std::optional<T> out;
  const auto next = [&](auto read) {
    if (!out) {
      out = attempt(read);
    }
  };
  (next(reads), ...);
  return out;
}

ByokModel read_model(JsonReader& r) {
  const std::string_view content = r.buffer_value();
  auto model = first_variant<ByokModel>(
      content, [](JsonReader& sub) { return sub.read_string(); }, read_strings,
      [](JsonReader& sub) {
        sub.begin_object("a map");
        std::map<std::string, double> out;
        while (auto key = sub.next_key()) {
          out.insert_or_assign(std::move(*key), sub.read_f64());
        }
        return out;
      });
  if (!model) {
    r.fail_unplaced("data did not match any variant of untagged enum ByokModel");
  }
  return std::move(*model);
}

ByokFallback read_fallback(JsonReader& r) {
  const std::string_view content = r.buffer_value();
  auto fallback = first_variant<ByokFallback>(
      content, [](JsonReader& sub) { return sub.read_string(); }, read_strings);
  if (!fallback) {
    r.fail_unplaced("data did not match any variant of untagged enum ByokFallback");
  }
  return std::move(*fallback);
}

ByokRegexRule read_rule(JsonReader& r) {
  static constexpr std::array<std::string_view, 3> kFields{"pattern", "replacement", "models"};
  static constexpr std::array kDefaults{false, true, true};
  std::optional<std::string> pattern;
  std::optional<std::string> replacement;
  std::optional<std::vector<std::string>> models;
  dto::read_struct(r, "struct ByokRegexRule", kFields, kDefaults, true, [&](std::size_t i) {
    if (i == 0) {
      pattern = r.read_string();
    } else if (i == 1) {
      replacement = dto::optional(r, [](JsonReader& v) { return v.read_string(); });
    } else {
      models = dto::optional(r, read_strings);
    }
  });
  if (!pattern) {
    r.missing_field("pattern");
  }
  return ByokRegexRule{
      .pattern = std::move(*pattern),
      .replacement = std::move(replacement),
      .models = std::move(models),
  };
}

std::vector<ByokRegexRule> read_rules(JsonReader& r) {
  r.begin_array("a sequence");
  std::vector<ByokRegexRule> out;
  while (r.next_element()) {
    out.push_back(read_rule(r));
  }
  return out;
}

// `HeaderValue::from_str`: no byte below a space but a tab, and no DEL.
bool valid_header_text(std::string_view value) {
  return std::ranges::all_of(value, [](char ch) {
    const auto c = static_cast<unsigned char>(ch);
    return (c >= 32 && c != 127) || c == '\t';
  });
}

// `valid_provider_name`: `openrouter` is refused, as `x@openrouter` routes to the built-in
// endpoint.
bool valid_provider_name(std::string_view name) {
  return !name.empty() && name.size() <= MAX_PROVIDER_NAME_LEN && name != "openrouter" &&
         std::ranges::all_of(name, [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
         });
}

// `check_url`, as reqwest's `Url` parses: no URL is in a message. reqwest skips the resolver for a
// literal-IP host, so the address guard runs here for those.
std::expected<void, std::string> check_url(const std::string& scope, std::string_view raw,
                                           bool allow_private) {
  if (raw.size() > MAX_URL_LEN) {
    return std::unexpected(std::format("{}.chat: longer than {} bytes", scope, MAX_URL_LEN));
  }
  const auto url = llm::detail::CrateUrl::parse(raw);
  if (!url) {
    return std::unexpected(std::format("{}.chat: not a valid URL", scope));
  }
  const std::string_view protocol = url->components().get_protocol();
  if (protocol != "https:" && !(protocol == "http:" && allow_private)) {
    return std::unexpected(std::format("{}.chat: scheme must be https", scope));
  }
  if (!url->username().empty() || url->password()) {
    return std::unexpected(
        std::format("{}.chat: credentials inside the URL are not accepted", scope));
  }
  if (!url->components().has_hostname()) {
    return std::unexpected(std::format("{}.chat: URL has no host", scope));
  }
  const std::string_view host = url->components().get_hostname();
  const std::string_view literal =
      core::trim_end_matches(core::trim_start_matches(host, [](char32_t c) { return c == '['; }),
                             [](char32_t c) { return c == ']'; });
  boost::system::error_code error;
  const auto ip = boost::asio::ip::make_address(literal, error);
  if (!error && !allow_private && !llm::byok::address_allowed(ip)) {
    return std::unexpected(std::format("{}.chat: destination address not allowed", scope));
  }
  return {};
}

std::expected<void, std::string> endpoint(const std::string& scope, const ByokProvider& p) {
  if (p.api_key.empty() || p.api_key.size() > MAX_KEY_LEN || !valid_header_text(p.api_key)) {
    return std::unexpected(
        std::format("{}.api_key: 1..={} bytes of valid header text required", scope, MAX_KEY_LEN));
  }
  const std::map<std::string, std::string> headers =
      p.headers.value_or(std::map<std::string, std::string>{});
  if (headers.size() > MAX_HEADERS) {
    return std::unexpected(std::format("{}.headers: at most {} entries", scope, MAX_HEADERS));
  }
  for (const auto& [name, value] : headers) {
    if (value.size() > MAX_HEADER_VALUE_LEN) {
      return std::unexpected(std::format("{}.headers: value for `{}` exceeds {} bytes", scope, name,
                                         MAX_HEADER_VALUE_LEN));
    }
  }
  return llm::model_config::check_header_pairs(scope + ".headers", headers);
}

std::expected<void, std::string> check_count(std::string_view field, std::size_t n) {
  if (n == 0 || n > MAX_MODELS) {
    return std::unexpected(std::format("{}: 1..={} entries required", field, MAX_MODELS));
  }
  return {};
}

std::expected<void, std::string> check_slug(std::string_view field, std::string_view slug,
                                            const std::map<std::string, ByokProvider>& providers) {
  if (slug.size() > MAX_SLUG_LEN) {
    return std::unexpected(std::format("{}: every model is at most {} bytes", field, MAX_SLUG_LEN));
  }
  const auto split = llm::provider::split_model_slug(slug);
  if (split && !split->first.empty() && split->second &&
      providers.contains(std::string{*split->second})) {
    return {};
  }
  return std::unexpected(
      std::format("{}: every model must end in @<name> naming one of byok.providers", field));
}

std::expected<void, std::string> compile_rules(std::span<const ByokRegexRule> rules) {
  if (rules.size() > MAX_REGEX_RULES) {
    return std::unexpected(std::format("byok.output_regex: at most {} rules", MAX_REGEX_RULES));
  }
  for (std::size_t i = 0; i < rules.size(); ++i) {
    const ByokRegexRule& r = rules[i];
    const std::string at = std::format("byok.output_regex[{}]", i);
    if (r.pattern.empty() || core::char_count(r.pattern) > MAX_PATTERN_CHARS) {
      return std::unexpected(
          std::format("{}.pattern: 1..={} chars required", at, MAX_PATTERN_CHARS));
    }
    const std::string replacement = r.replacement.value_or(std::string{});
    if (core::char_count(replacement) > MAX_REPLACEMENT_CHARS) {
      return std::unexpected(
          std::format("{}.replacement: at most {} chars", at, MAX_REPLACEMENT_CHARS));
    }
    if (r.models &&
        (r.models->size() > MAX_MODELS || std::ranges::any_of(*r.models, [](const std::string& m) {
           return m.size() > MAX_SLUG_LEN;
         }))) {
      return std::unexpected(std::format("{}.models: at most {} entries of at most {} bytes", at,
                                         MAX_MODELS, MAX_SLUG_LEN));
    }
    if (const auto compiled = llm::byok::compile_pattern(r.pattern); !compiled) {
      return std::unexpected(
          std::format("{}.pattern: {}", at, llm::regex::to_string(compiled.error())));
    }
    if (!llm::byok::replacement_is_non_growing(r.pattern, replacement)) {
      return std::unexpected(std::format(
          "{}.replacement: must contain no `$` and be no longer in bytes than the shortest text "
          "the pattern can match",
          at));
    }
  }
  return {};
}

} // namespace

ByokRequest read_byok_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 6> kFields{
      "providers", "model", "fallback", "retry_depth", "output_regex", "fallback_to_platform",
  };
  static constexpr std::array kDefaults{false, false, true, true, true, true};
  std::optional<std::map<std::string, ByokProvider>> providers;
  std::optional<ByokModel> model;
  std::optional<ByokFallback> fallback;
  std::optional<std::uint32_t> retry_depth;
  std::optional<std::vector<ByokRegexRule>> output_regex;
  std::optional<bool> fallback_to_platform;
  dto::read_struct(reader, "struct ByokRequest", kFields, kDefaults, true, [&](std::size_t i) {
    switch (i) {
    case 0:
      providers = read_providers(reader);
      break;
    case 1:
      model = read_model(reader);
      break;
    case 2:
      fallback = dto::optional(reader, read_fallback);
      break;
    case 3:
      retry_depth = dto::optional(reader, [](JsonReader& r) { return r.read_u32(); });
      break;
    case 4:
      output_regex = dto::optional(reader, read_rules);
      break;
    default:
      fallback_to_platform = reader.read_bool();
      break;
    }
  });
  if (!providers) {
    reader.missing_field("providers");
  }
  if (!model) {
    reader.missing_field("model");
  }
  return ByokRequest{
      .providers = std::move(*providers),
      .model = std::move(*model),
      .fallback = std::move(fallback),
      .retry_depth = retry_depth,
      .output_regex = std::move(output_regex),
      .fallback_to_platform = fallback_to_platform.value_or(false),
  };
}

core::Value to_value(const QueuedByok& queued) {
  return core::Value{{"fallback_to_platform", queued.fallback_to_platform}};
}

bool constant_time_eq(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  unsigned char acc = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    acc |= static_cast<unsigned char>(static_cast<unsigned char>(a[i]) ^
                                      static_cast<unsigned char>(b[i]));
  }
  return acc == 0;
}

std::optional<std::string_view> admitted_key(std::span<const std::string_view> keys,
                                             std::string_view sent) {
  std::optional<std::string_view> found;
  for (const std::string_view key : keys) {
    if (constant_time_eq(sent, key)) {
      found = key;
    }
  }
  return found;
}

std::expected<void, std::string_view> admit(std::span<const std::string_view> keys,
                                            const boost::beast::http::request_header<>& head) {
  if (keys.empty()) {
    return std::unexpected(std::string_view{"byok is not enabled on this deployment"});
  }
  const auto found = head.find(CALLER_SECRET_HEADER);
  std::string_view sent;
  if (found != head.end()) {
    sent = found->value();
  }
  if (!admitted_key(keys, sent)) {
    return std::unexpected(std::string_view{"byok caller secret missing or wrong"});
  }
  return {};
}

AppError pre_error(unsigned status, std::string_view code, std::string message) {
  return AppError::stream_pre(StreamPreError{
      .status = status,
      .code = code,
      .message = std::move(message),
      .user_message = "请求无效",
      .original_user_message_id = std::nullopt,
  });
}

std::expected<void, std::string> prepare(const ByokRequest& req, bool allow_private_network) {
  if (req.providers.empty() || req.providers.size() > MAX_PROVIDERS) {
    return std::unexpected(std::format("byok.providers: 1..={} entries required", MAX_PROVIDERS));
  }
  for (const auto& [name, p] : req.providers) {
    if (!valid_provider_name(name)) {
      return std::unexpected(std::format("byok.providers: names must match [a-z0-9_]{{1,{}}} and "
                                         "must not be `openrouter`",
                                         MAX_PROVIDER_NAME_LEN));
    }
    const std::string scope = "byok.providers." + name;
    if (const auto checked = check_url(scope, p.chat, allow_private_network); !checked) {
      return checked;
    }
    if (const auto checked = endpoint(scope, p); !checked) {
      return checked;
    }
  }

  std::vector<std::string_view> primary;
  if (const auto* fixed = std::get_if<std::string>(&req.model.value)) {
    primary.emplace_back(*fixed);
  } else if (const auto* list = std::get_if<std::vector<std::string>>(&req.model.value)) {
    primary.assign(list->begin(), list->end());
  } else {
    for (const auto& [slug, weight] : std::get<std::map<std::string, double>>(req.model.value)) {
      primary.emplace_back(slug);
    }
  }
  if (const auto checked = check_count("byok.model", primary.size()); !checked) {
    return checked;
  }
  for (const std::string_view slug : primary) {
    if (const auto checked = check_slug("byok.model", slug, req.providers); !checked) {
      return checked;
    }
  }
  if (const auto* weights = std::get_if<std::map<std::string, double>>(&req.model.value)) {
    double sum = 0.0;
    bool bad = false;
    for (const auto& [slug, w] : *weights) {
      bad = bad || !std::isfinite(w) || w <= 0.0;
      sum += w;
    }
    if (bad || !std::isfinite(sum)) {
      return std::unexpected(std::string{
          "byok.model: weights must be finite, greater than 0, and sum to a finite total"});
    }
  }

  std::vector<std::string> fallback;
  if (req.fallback) {
    if (const auto* one = std::get_if<std::string>(&req.fallback->value)) {
      fallback.push_back(*one);
    } else {
      fallback = std::get<std::vector<std::string>>(req.fallback->value);
    }
  }
  if (fallback.size() > MAX_MODELS) {
    return std::unexpected(std::format("byok.fallback: at most {} entries", MAX_MODELS));
  }
  for (const std::string& slug : fallback) {
    if (const auto checked = check_slug("byok.fallback", slug, req.providers); !checked) {
      return checked;
    }
  }
  return compile_rules(req.output_regex.value_or(std::vector<ByokRegexRule>{}));
}

std::expected<void, AppError> admit_and_prepare(const AppState& state,
                                                const boost::beast::http::request_header<>& head,
                                                const ByokRequest& req) {
  if (const auto admitted = admit(state.config->keys(config::Gate::Byok), head); !admitted) {
    return std::unexpected(pre_error(403, "byok_forbidden", std::string{admitted.error()}));
  }
  if (const auto prepared = prepare(req, state.config->byok_allow_private_network); !prepared) {
    return std::unexpected(pre_error(400, "invalid_payload", prepared.error()));
  }
  return {};
}

} // namespace eros::server::byok
