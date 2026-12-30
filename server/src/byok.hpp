// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `byok.rs`: the `byok` field of a stream send, its admission by the deployment's caller
// secret, its validation, the client of its turn, and the reply chain with its hops.
//
// Every request to an address a user supplied leaves through `ByokRuntime::http`. A key, a header
// value and a URL are in no message, log line, stored row or frame.

#include "app_state.hpp"
#include "error.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/output_regex.hpp"

#include <boost/beast/http/message.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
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
inline constexpr std::uint32_t DEFAULT_RETRY_DEPTH = 2;

// `ByokRuntime`: what BYOK turns share for the life of the process.
class ByokRuntime {
public:
  explicit ByokRuntime(bool allow_private_network);

  // Whether `http` and private addresses are admitted (`BYOK_ALLOW_PRIVATE_NETWORK`).
  [[nodiscard]] bool allow_private_network() const { return allow_private_network_; }

  // The guarded client (`llm::byok::build_http`). It shares no connection with the platform's.
  [[nodiscard]] const llm::http::Client& http() const { return http_; }

  // This user's round-robin cursor, at nought on first use.
  std::shared_ptr<std::atomic<std::size_t>> cursor(core::Uuid user_id);

private:
  bool allow_private_network_;
  llm::http::Client http_;
  std::mutex mutex_;
  std::map<core::Uuid, std::shared_ptr<std::atomic<std::size_t>>> cursors_;
};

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

QueuedByok read_queued_byok(core::json::JsonReader& reader);
core::Value to_value(const QueuedByok& queued);

// `ByokTurn`: one turn's configuration, validated and ready to drive. It lives only in the turn's
// memory; `prepare` makes it.
struct ByokTurn {
  llm::openrouter::OpenRouterClient client;
  llm::model_config::ModelSpec model;
  std::vector<std::string> fallback;
  std::uint32_t retry_depth = DEFAULT_RETRY_DEPTH;
  std::vector<llm::model_config::CompiledRegexRule> rules;
  bool fallback_to_platform = false;

  // The selected primary, then the fallbacks without it, cut to `retry_depth`. It moves the user's
  // round-robin cursor on: once per reply.
  [[nodiscard]] std::vector<std::string> select_slugs() const;
};

// `ChatHop`: one model of a reply chain.
struct ChatHop {
  // What the client routes on.
  std::string slug;
  // What stored rows, logs and failures name: the slug, `<id>@byok` on a BYOK hop.
  std::string audit;
  // The turn's configuration on a BYOK hop; null on a platform hop.
  std::shared_ptr<const ByokTurn> byok;

  // The client and the output rules of the hop: the turn's own, or `state`'s.
  [[nodiscard]] const llm::openrouter::OpenRouterClient& client(const AppState& state) const;
  [[nodiscard]] const std::vector<llm::model_config::CompiledRegexRule>&
  rules(const AppState& state) const;
};

// `reply_chain`: the platform chain of `req`, its model and then the fallbacks, the empty ones left
// out. With `byok` its chain, which the platform's follows only when `fallback_to_platform`. It
// selects the BYOK primary: once per reply.
std::vector<ChatHop> reply_chain(const llm::openrouter::ChatRequest& req,
                                 const std::shared_ptr<const ByokTurn>& byok);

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

// `prepare`: validates `req` and builds the turn. The error is the 400's message: it names the
// offending field and never a key, a header value or a URL.
std::expected<std::shared_ptr<const ByokTurn>, std::string>
prepare(const ByokRequest& req, ByokRuntime& runtime, core::Uuid user_id);

// `admit_and_prepare`: admission (403 `byok_forbidden`) then validation (400 `invalid_payload`).
std::expected<std::shared_ptr<const ByokTurn>, AppError>
admit_and_prepare(const AppState& state, const boost::beast::http::request_header<>& head,
                  const ByokRequest& req, core::Uuid user_id);

} // namespace eros::server::byok
