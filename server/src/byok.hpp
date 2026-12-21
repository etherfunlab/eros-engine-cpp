// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `byok.rs`, the request side: the `byok` field of a stream send, its admission by the
// deployment's caller secret, and its validation. The per-turn client and the reply chain are
// stage 5's; a turn that carries `byok` runs on the deployment's own chain.

#include "app_state.hpp"
#include "error.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/uuid.hpp"

#include <boost/beast/http/message.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace eros::server::byok {

// The request header carrying the deployment's caller secret.
inline constexpr std::string_view CALLER_SECRET_HEADER = "x-byok-caller-secret";

inline constexpr std::size_t MAX_PROVIDERS = 4;
inline constexpr std::size_t MAX_PROVIDER_NAME_LEN = 32;
inline constexpr std::size_t MAX_URL_LEN = 2048;
inline constexpr std::size_t MAX_KEY_LEN = 1024;
inline constexpr std::size_t MAX_HEADERS = 8;
inline constexpr std::size_t MAX_HEADER_VALUE_LEN = 1024;
inline constexpr std::size_t MAX_MODELS = 8;
inline constexpr std::size_t MAX_SLUG_LEN = 256;
inline constexpr std::size_t MAX_REGEX_RULES = 16;
inline constexpr std::size_t MAX_PATTERN_CHARS = 512;
inline constexpr std::size_t MAX_REPLACEMENT_CHARS = 512;

// `ByokProvider`: one end-user endpoint (`deny_unknown_fields`).
struct ByokProvider {
  std::string chat;
  std::string api_key;
  std::optional<std::map<std::string, std::string>> headers;

  bool operator==(const ByokProvider&) const = default;
};

// `ByokModel` (untagged): one slug, a round-robin list, or slug weights.
struct ByokModel {
  std::variant<std::string, std::vector<std::string>, std::map<std::string, double>> value;

  bool operator==(const ByokModel&) const = default;
};

// `ByokFallback` (untagged): one slug or a list.
struct ByokFallback {
  std::variant<std::string, std::vector<std::string>> value;

  bool operator==(const ByokFallback&) const = default;
};

// `ByokRegexRule` (`deny_unknown_fields`).
struct ByokRegexRule {
  std::string pattern;
  std::optional<std::string> replacement;
  std::optional<std::vector<std::string>> models;

  bool operator==(const ByokRegexRule&) const = default;
};

// `ByokRequest` (`deny_unknown_fields`).
struct ByokRequest {
  std::map<std::string, ByokProvider> providers;
  ByokModel model;
  std::optional<ByokFallback> fallback;
  std::optional<std::uint32_t> retry_depth;
  std::optional<std::vector<ByokRegexRule>> output_regex;
  bool fallback_to_platform = false;

  bool operator==(const ByokRequest&) const = default;
};

ByokRequest read_byok_request(core::json::JsonReader& reader);

// `QueuedByok`: what the queue row keeps of a BYOK turn.
struct QueuedByok {
  bool fallback_to_platform = false;

  bool operator==(const QueuedByok&) const = default;
};

core::Value to_value(const QueuedByok& queued);

// `constant_time_eq`.
bool constant_time_eq(std::string_view a, std::string_view b);

// `admitted_key`: the key in `keys` that `sent` equals, every key compared.
std::optional<std::string_view> admitted_key(std::span<const std::string_view> keys,
                                             std::string_view sent);

// `admit`: `byok` is honoured only from a caller holding a key the deployment admits. The error is
// the 403's message.
std::expected<void, std::string_view> admit(std::span<const std::string_view> keys,
                                            const boost::beast::http::request_header<>& head);

// `pre_error`: a stream pre-error with `user_message` `请求无效`.
AppError pre_error(unsigned status, std::string_view code, std::string message);

// `prepare`'s validation of `req`. The error is the 400's message: it names the offending field and
// never a key, a header value or a URL. `allow_private_network` admits `http` and private
// addresses.
std::expected<void, std::string> prepare(const ByokRequest& req, bool allow_private_network);

// `admit_and_prepare`: admission (403 `byok_forbidden`) then validation (400 `invalid_payload`).
std::expected<void, AppError> admit_and_prepare(const AppState& state,
                                                const boost::beast::http::request_header<>& head,
                                                const ByokRequest& req);

} // namespace eros::server::byok
