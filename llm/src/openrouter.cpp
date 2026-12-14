// SPDX-License-Identifier: MIT
#include "eros/llm/openrouter.hpp"

#include "http_request.hpp"
#include "openrouter_internal.hpp"
#include "serde_json_reader.hpp"
#include "serde_json_writer.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/byte_bpe.hpp"
#include "eros/llm/decode_error.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/provider.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::openrouter {

namespace {

using core::Value;
using detail::JsonReader;
using model_config::BodyRule;

// The describe instruction a vision request without a usable caption sends.
constexpr std::string_view DEFAULT_CAPTION = "请描述这张图片的内容。";

// The client of one endpoint family: connect and pool bounds only, deliberately no global timeout
// or client-level read timeout. Both would also bound non-streaming calls (image generation
// legitimately spends its whole wall-time before the first body byte); stream liveness is the
// idle watchdog's job.
http::Client make_client(http::HeaderMap default_headers = {}) {
  http::ClientOptions options;
  options.connect_timeout = CONNECT_TIMEOUT;
  options.pool_idle_timeout = POOL_IDLE_TIMEOUT;
  options.default_headers = std::move(default_headers);
  return http::Client{std::move(options)};
}

std::optional<std::string_view> view_of(const std::optional<std::string>& text) {
  if (!text) {
    return std::nullopt;
  }
  return std::string_view{*text};
}

LlmError config_error(std::string text) { return LlmError{LlmError::Config{std::move(text)}}; }

LlmError provider_error(std::string_view message) {
  return LlmError{LlmError::Provider{ParsedErrorBody::message_only(message)}};
}

// ── The non-stream wire response ─────────────────────────────────────────────────────────────

struct WireChoice {
  // `message.content`.
  std::optional<std::string> content;
  std::optional<std::string> finish_reason;
};

struct WireResponse {
  std::optional<std::string> id;
  std::optional<std::string> model;
  std::optional<Value> usage;
  std::vector<WireChoice> choices;
};

// `Option<String>`.
std::optional<std::string> read_optional_string(JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return reader.read_string();
}

// `Option<serde_json::Value>`: `null` is none.
std::optional<Value> read_optional_value(JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return reader.read_value();
}

// `WireMessage`: `{"content"?: string | null}`, or the sequence of its one field. Returns the
// content.
std::optional<std::string> read_wire_message(JsonReader& reader) {
  std::optional<std::string> content;
  if (reader.begin_struct("struct WireMessage")) {
    bool seen = false;
    while (const auto key = reader.next_key()) {
      if (*key == "content") {
        if (seen) {
          reader.duplicate_field("content");
        }
        seen = true;
        content = read_optional_string(reader);
      } else {
        reader.skip_value();
      }
    }
    return content;
  }
  if (reader.next_element()) {
    content = read_optional_string(reader);
    reader.end_array();
  }
  return content;
}

// `WireChoice`: `{"message", "finish_reason"?}`, or the sequence of its fields.
WireChoice read_wire_choice(JsonReader& reader) {
  WireChoice choice;
  if (reader.begin_struct("struct WireChoice")) {
    bool message = false;
    bool finish_reason = false;
    while (const auto key = reader.next_key()) {
      if (*key == "message") {
        if (message) {
          reader.duplicate_field("message");
        }
        message = true;
        choice.content = read_wire_message(reader);
      } else if (*key == "finish_reason") {
        if (finish_reason) {
          reader.duplicate_field("finish_reason");
        }
        finish_reason = true;
        choice.finish_reason = read_optional_string(reader);
      } else {
        reader.skip_value();
      }
    }
    if (!message) {
      reader.missing_field("message");
    }
    return choice;
  }
  if (!reader.next_element()) {
    reader.invalid_length(0, "struct WireChoice with 2 elements");
  }
  choice.content = read_wire_message(reader);
  if (reader.next_element()) {
    choice.finish_reason = read_optional_string(reader);
    reader.end_array();
  }
  return choice;
}

// `choices` of `WireResponse`, a `Vec<WireChoice>`.
std::vector<WireChoice> read_choices(JsonReader& reader) {
  std::vector<WireChoice> choices;
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    choices.push_back(read_wire_choice(reader));
  }
  return choices;
}

// `WireResponse`: `{"id"?, "model"?, "usage"?, "choices"}`, or the sequence of its fields.
WireResponse read_wire_response(JsonReader& reader) {
  WireResponse response;
  if (reader.begin_struct("struct WireResponse")) {
    bool id = false;
    bool model = false;
    bool usage = false;
    bool choices = false;
    const auto once = [&reader](bool& seen, std::string_view field) {
      if (seen) {
        reader.duplicate_field(field);
      }
      seen = true;
    };
    while (const auto key = reader.next_key()) {
      if (*key == "id") {
        once(id, "id");
        response.id = read_optional_string(reader);
      } else if (*key == "model") {
        once(model, "model");
        response.model = read_optional_string(reader);
      } else if (*key == "usage") {
        once(usage, "usage");
        response.usage = read_optional_value(reader);
      } else if (*key == "choices") {
        once(choices, "choices");
        response.choices = read_choices(reader);
      } else {
        reader.skip_value();
      }
    }
    if (!choices) {
      reader.missing_field("choices");
    }
    return response;
  }
  // A sequence: the three defaulted fields may be missing, but `choices` cannot, so a sequence
  // that ends before it is short by the fourth field however many it held.
  bool complete = false;
  if (reader.next_element()) {
    response.id = read_optional_string(reader);
    if (reader.next_element()) {
      response.model = read_optional_string(reader);
      if (reader.next_element()) {
        response.usage = read_optional_value(reader);
        if (reader.next_element()) {
          response.choices = read_choices(reader);
          reader.end_array();
          complete = true;
        }
      }
    }
  }
  if (!complete) {
    reader.invalid_length(3, "struct WireResponse with 4 elements");
  }
  return response;
}

// What a successful completion says, read from its first choice.
struct Completion {
  std::string raw;
  std::optional<std::string> finish_reason;
};

Completion first_choice(WireResponse& parsed) {
  if (parsed.choices.empty()) {
    return Completion{};
  }
  WireChoice& first = parsed.choices.front();
  return Completion{
      .raw = first.content.value_or(std::string{}),
      .finish_reason = std::move(first.finish_reason),
  };
}

// The `Status` failure of a non-success response: its body scrubbed and bounded, empty when the
// body could not be read.
LlmError status_failure(std::uint16_t status,
                        const std::expected<std::string, http::HttpError>& text,
                        std::optional<std::uint32_t> retry_after) {
  LlmError::Status failure{
      ._0 = status,
      ._1 = parse_error_body(text ? *text : std::string{}),
      ._2 = retry_after,
  };
  return LlmError{std::move(failure)};
}

// The `Garbled` error of a completion whose text is byte-BPE garble.
LlmError::Garbled garbled_of(std::string model, Completion&& choice) {
  return LlmError::Garbled{
      .model = std::move(model),
      .raw = std::move(choice.raw),
      .finish_reason = std::move(choice.finish_reason),
  };
}

// §6: a custom row self-identifies as `<echo>@<provider>` so a failed eros-audit join on
// generation_id explains itself from the model column. OpenRouter rows are byte-identical to
// before. The echo, or the bare id, is escaped so that a literal `@` in it does not produce a
// second unescaped `@`, which `split_model_slug` would reject.
std::optional<std::string> audit_model(const std::optional<std::string_view>& name,
                                       std::optional<std::string> echo,
                                       std::string_view bare_model) {
  if (!name) {
    return echo;
  }
  const std::string escaped =
      provider::escape_model_id(echo ? std::string_view{*echo} : bare_model);
  return escaped + "@" + std::string{*name};
}

// The reply of a chain that ended with a recoverable garble: repaired, cleaned, and carrying the
// upstream finish_reason (`content_filter`, say) so that a downstream validity gate still sees the
// safety signal. The generation id and usage are unavailable here.
ChatResponse salvage(const LlmError::Garbled& garbled,
                     std::vector<failure::AttemptFailure> failures) {
  const std::string repaired = byte_bpe::repair_byte_bpe(garbled.raw);
  ChatResponse response;
  response.reply = clean_response(core::trim(repaired));
  response.served_hop = garbled.model;
  response.model = garbled.model;
  response.finish_reason = garbled.finish_reason;
  response.failures = std::move(failures);
  return response;
}

// The retained garble of a chain, kept apart from its failures so that a later non-garble failure
// cannot discard a repairable earlier one. A length-truncated garble is incomplete: repairing it
// would hand partial content to a structured caller as if it were whole.
void keep_garble(const LlmError& e, std::optional<LlmError::Garbled>& last_garbled) {
  const auto* garbled = std::get_if<LlmError::Garbled>(&e.value);
  if (garbled != nullptr && garbled->finish_reason != std::optional<std::string>{"length"}) {
    last_garbled = *garbled;
  }
}

// The candidates of a chain: the primary and then its fallbacks, empty strings left out.
std::vector<std::string> candidates_of(const std::string& model,
                                       const std::vector<std::string>& fallback_model) {
  std::vector<std::string> candidates;
  if (!model.empty()) {
    candidates.push_back(model);
  }
  for (const std::string& fallback : fallback_model) {
    if (!fallback.empty()) {
      candidates.push_back(fallback);
    }
  }
  return candidates;
}

} // namespace

// ── Body rules and the wire ──────────────────────────────────────────────────────────────────

http::HttpError strip_url(http::HttpError e, bool byok) {
  if (byok) {
    return e.without_url();
  }
  return e;
}

bool rule_matches(const BodyRule& rule, const std::optional<std::string_view>& task) {
  if (!rule.tasks) {
    return true;
  }
  if (!task) {
    return false;
  }
  return std::ranges::any_of(*rule.tasks, [&task](const std::string& x) { return x == *task; });
}

void apply_body_rules(Value& body, std::span<const BodyRule> rules,
                      const std::optional<std::string_view>& task) {
  for (const BodyRule& rule : rules) {
    if (!rule_matches(rule, task)) {
      continue;
    }
    for (const auto& [key, value] : rule.params) {
      body[key] = value;
    }
  }
}

Value f32_value(float x) {
  if (!std::isfinite(x)) {
    return nullptr;
  }
  return static_cast<double>(x);
}

Value build_vision_body(const VisionRequest& req, std::string_view model) {
  std::string text{DEFAULT_CAPTION};
  if (req.caption) {
    const std::string_view caption = core::trim(*req.caption);
    if (!caption.empty()) {
      text = std::string{caption};
    }
  }
  Value system = Value::object();
  system["role"] = "system";
  system["content"] = req.system_prompt;
  Value text_block = Value::object();
  text_block["type"] = "text";
  text_block["text"] = std::move(text);
  Value url = Value::object();
  url["url"] = req.image_url;
  Value image_block = Value::object();
  image_block["type"] = "image_url";
  image_block["image_url"] = std::move(url);
  Value content = Value::array();
  content.push_back(std::move(text_block));
  content.push_back(std::move(image_block));
  Value user = Value::object();
  user["role"] = "user";
  user["content"] = std::move(content);
  Value messages = Value::array();
  messages.push_back(std::move(system));
  messages.push_back(std::move(user));

  Value body = Value::object();
  body["model"] = std::string{model};
  body["messages"] = std::move(messages);
  body["temperature"] = f32_value(req.temperature);
  body["max_tokens"] = req.max_tokens;
  body["stream"] = false;
  // Sampling knobs are omitted entirely when unset, as `WireRequest` omits them: an untuned
  // deployment keeps producing a byte-identical body.
  const auto put = [&body](std::string_view key, const std::optional<float>& value) {
    if (value) {
      body[std::string{key}] = f32_value(*value);
    }
  };
  put("top_p", req.sampling.top_p);
  put("frequency_penalty", req.sampling.frequency_penalty);
  put("presence_penalty", req.sampling.presence_penalty);
  put("repetition_penalty", req.sampling.repetition_penalty);
  return body;
}

WireRequest WireRequest::for_endpoint(bool custom_endpoint) && {
  if (custom_endpoint) {
    session_id = std::nullopt;
    metadata = nullptr;
  }
  return *this;
}

std::string WireRequest::json_text() const {
  std::string out = "{\"model\":" + detail::json_string(model) + ",\"messages\":[";
  bool first = true;
  for (const ChatMessage& message : *messages) {
    if (!first) {
      out += ',';
    }
    first = false;
    out += "{\"role\":" + detail::json_string(message.role) +
           ",\"content\":" + detail::json_string(message.content) + "}";
  }
  out += "],\"temperature\":" + detail::f32_text(temperature);
  const auto knob = [&out](std::string_view key, const std::optional<float>& value) {
    if (value) {
      out += ",\"";
      out += key;
      out += "\":" + detail::f32_text(*value);
    }
  };
  knob("top_p", sampling.top_p);
  knob("frequency_penalty", sampling.frequency_penalty);
  knob("presence_penalty", sampling.presence_penalty);
  knob("repetition_penalty", sampling.repetition_penalty);
  out += ",\"max_tokens\":" + std::to_string(max_tokens);
  if (stream) {
    out += ",\"stream\":true";
  }
  if (user) {
    out += ",\"user\":" + detail::json_string(*user);
  }
  if (session_id) {
    out += ",\"session_id\":" + detail::json_string(*session_id);
  }
  if (metadata != nullptr) {
    out += ",\"metadata\":{";
    bool first_entry = true;
    for (const auto& [key, value] : *metadata) {
      if (!first_entry) {
        out += ',';
      }
      first_entry = false;
      out += detail::json_string(key) + ":" + detail::value_text(value);
    }
    out += '}';
  }
  if (response_format != nullptr) {
    out += ",\"response_format\":" + detail::value_text(*response_format);
  }
  out += '}';
  return out;
}

Value WireRequest::to_value() const {
  Value body = Value::object();
  body["model"] = std::string{model};
  Value list = Value::array();
  for (const ChatMessage& message : *messages) {
    Value entry = Value::object();
    entry["role"] = message.role;
    entry["content"] = message.content;
    list.push_back(std::move(entry));
  }
  body["messages"] = std::move(list);
  body["temperature"] = f32_value(temperature);
  const auto put = [&body](std::string_view key, const std::optional<float>& value) {
    if (value) {
      body[std::string{key}] = f32_value(*value);
    }
  };
  put("top_p", sampling.top_p);
  put("frequency_penalty", sampling.frequency_penalty);
  put("presence_penalty", sampling.presence_penalty);
  put("repetition_penalty", sampling.repetition_penalty);
  body["max_tokens"] = max_tokens;
  if (stream) {
    body["stream"] = true;
  }
  if (user) {
    body["user"] = std::string{*user};
  }
  if (session_id) {
    body["session_id"] = std::string{*session_id};
  }
  if (metadata != nullptr) {
    Value object = Value::object();
    for (const auto& [key, value] : *metadata) {
      object[key] = value;
    }
    body["metadata"] = std::move(object);
  }
  if (response_format != nullptr) {
    body["response_format"] = *response_format;
  }
  return body;
}

// ── The client ───────────────────────────────────────────────────────────────────────────────

OpenRouterClient::OpenRouterClient(http::Client http, http::Client plain_http, std::string api_key,
                                   std::string base_url)
    : http_(std::move(http)), plain_http_(std::move(plain_http)), api_key_(std::move(api_key)),
      base_url_(std::move(base_url)),
      providers_(
          std::make_shared<const std::unordered_map<std::string, provider::ProviderEndpoint>>()),
      openrouter_body_rules_(std::make_shared<const std::vector<BodyRule>>()) {}

OpenRouterClient::OpenRouterClient(std::string api_key)
    : OpenRouterClient(with_base_url(std::move(api_key), std::string{BASE_URL})) {}

OpenRouterClient OpenRouterClient::with_base_url(std::string api_key, std::string base_url) {
  // `http` and `plain_http` start identical; `with_openrouter_headers` rebuilds `http` with default
  // headers when the config declares any.
  return OpenRouterClient{make_client(), make_client(), std::move(api_key), std::move(base_url)};
}

OpenRouterClient OpenRouterClient::with_openrouter_headers(http::HeaderMap headers) && {
  if (!headers.empty()) {
    http_ = make_client(std::move(headers));
  }
  return std::move(*this);
}

OpenRouterClient OpenRouterClient::with_openrouter_chat_url(std::optional<std::string> url) && {
  if (url) {
    base_url_ = std::move(*url);
  }
  return std::move(*this);
}

OpenRouterClient OpenRouterClient::with_providers(
    std::unordered_map<std::string, provider::ProviderEndpoint> providers) && {
  providers_ = std::make_shared<const std::unordered_map<std::string, provider::ProviderEndpoint>>(
      std::move(providers));
  return std::move(*this);
}

OpenRouterClient
OpenRouterClient::with_openrouter_body_rules(std::vector<model_config::BodyRule> rules) && {
  openrouter_body_rules_ = std::make_shared<const std::vector<BodyRule>>(std::move(rules));
  return std::move(*this);
}

OpenRouterClient
OpenRouterClient::byok(const http::Client& http,
                       std::unordered_map<std::string, provider::ProviderEndpoint> providers) {
  OpenRouterClient client{http, http, std::string{}, std::string{}};
  client.providers_ =
      std::make_shared<const std::unordered_map<std::string, provider::ProviderEndpoint>>(
          std::move(providers));
  client.byok_ = true;
  return client;
}

std::expected<std::pair<std::string, OpenRouterClient::Endpoint>, LlmError>
OpenRouterClient::resolve_endpoint(std::string_view slug) const {
  const auto split = provider::split_model_slug(slug);
  if (!split) {
    return std::unexpected(config_error("openrouter: " + provider::to_string(split.error())));
  }
  const auto& [bare, name] = *split;
  if (!name || *name == "openrouter") {
    if (api_key_.empty()) {
      return std::unexpected(config_error("openrouter: api key not set"));
    }
    return std::pair{bare, Endpoint{
                               .url = base_url_,
                               .api_key = api_key_,
                               .http = &http_,
                               .name = std::nullopt,
                               .headers = nullptr,
                           }};
  }
  const auto found = providers_->find(std::string{*name});
  if (found == providers_->end()) {
    return std::unexpected(config_error("openrouter: model slug `" + std::string{slug} +
                                        "` names undeclared provider `" + std::string{*name} +
                                        "`"));
  }
  const auto& [entry_name, endpoint] = *found;
  if (endpoint.api_key.empty()) {
    return std::unexpected(
        config_error("openrouter: provider `" + std::string{*name} + "`: api key not set"));
  }
  return std::pair{bare, Endpoint{
                             .url = endpoint.base_url,
                             .api_key = endpoint.api_key,
                             .http = &plain_http_,
                             .name = std::string_view{entry_name},
                             .headers = &endpoint.headers,
                         }};
}

boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
OpenRouterClient::execute(ChatRequest req) const {
  return execute_chain(*this, std::move(req));
}

boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
OpenRouterClient::execute_vision(VisionRequest req) const {
  return vision_chain(*this, std::move(req));
}

boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
OpenRouterClient::execute_chain(OpenRouterClient self, ChatRequest req_in) {
  const auto req = std::make_shared<const ChatRequest>(std::move(req_in));
  const std::vector<std::string> candidates = candidates_of(req->model, req->fallback_model);
  if (candidates.empty()) {
    co_return std::unexpected(
        config_error("openrouter: no models configured (primary empty, no fallbacks)"));
  }

  std::vector<failure::AttemptFailure> failures;
  const std::string task = req->task.value_or(std::string{});
  // The latest recoverable byte-BPE garble seen while walking the chain, kept apart from
  // `failures` so that a later non-garble failure (transport, status, decode) cannot discard a
  // repairable earlier garble.
  std::optional<LlmError::Garbled> last_garbled;
  for (const std::string& model : candidates) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
    auto attempt = co_await call_once(self, req, model);
    if (attempt) {
      attempt->failures = std::move(failures);
      co_return std::move(*attempt);
    }
    const LlmError& e = attempt.error();
    keep_garble(e, last_garbled);
    // A garble is a content verdict (the call succeeded and was billed): it belongs to the
    // caller's coarse marker and to neither column.
    if (failure::AttemptFailure::should_record(e)) {
      failures.push_back(failure::AttemptFailure::from_llm_error(task, model, e));
    }
  }

  // The chain is exhausted with no clean success. If any candidate returned a recoverable garble,
  // repair it and return clean, if imperfect, text rather than a hard failure or raw glyphs, even
  // when a later candidate failed differently.
  if (last_garbled) {
    co_return salvage(*last_garbled, std::move(failures));
  }
  co_return std::unexpected(LlmError{LlmError::Chain{std::move(failures)}});
}

boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
OpenRouterClient::vision_chain(OpenRouterClient self, VisionRequest req) {
  const std::vector<std::string> candidates = candidates_of(req.model, req.fallback_model);
  if (candidates.empty()) {
    co_return std::unexpected(config_error("openrouter: vision has no models configured"));
  }
  std::vector<failure::AttemptFailure> failures;
  const std::string task = req.task.value_or(std::string{VISION_TASK});
  const std::optional<std::string_view> task_view = std::string_view{task};
  std::optional<LlmError::Garbled> last_garbled;
  for (const std::string& model : candidates) {
    const auto resolved = self.resolve_endpoint(model);
    if (!resolved) {
      failures.push_back(failure::AttemptFailure::from_llm_error(task, model, resolved.error()));
      continue;
    }
    const std::string& bare_model = resolved->first;
    const Endpoint& ep = resolved->second;
    Value body = build_vision_body(req, bare_model);
    // Body rules reach the vision pre-stage too. `messages`, a block array here and not the chat
    // shape, cannot be clobbered: it is refused at boot along with `model` and `stream`.
    std::span<const BodyRule> rules = *self.openrouter_body_rules_;
    if (ep.name) {
      const auto entry = self.providers_->find(std::string{*ep.name});
      rules = entry != self.providers_->end() ? std::span<const BodyRule>{entry->second.body_rules}
                                              : std::span<const BodyRule>{};
    }
    apply_body_rules(body, rules, task_view);
    http::HeaderMap headers;
    if (ep.headers != nullptr) {
      headers = *ep.headers;
    }
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
    auto sent = co_await detail::post_json_bearer_then_headers(
        *ep.http, std::string{ep.url}, std::move(headers), std::string{ep.api_key},
        detail::value_text(body));
    if (!sent) {
      const LlmError e{LlmError::Http{std::move(sent.error())}};
      failures.push_back(failure::AttemptFailure::from_llm_error(task, model, e));
      continue;
    }
    http::Response response = *std::move(sent);
    const std::uint16_t status = response.status();
    if (status < 200 || status >= 300) {
      const auto retry_after = retry_after_secs(response.headers());
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
      auto text = co_await response.text();
      const LlmError e = status_failure(status, text, retry_after);
      failures.push_back(failure::AttemptFailure::from_llm_error(task, model, e));
      continue;
    }
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    auto text = co_await response.text();
    if (!text) {
      const LlmError e{LlmError::Http{std::move(text.error())}};
      failures.push_back(failure::AttemptFailure::from_llm_error(task, model, e));
      continue;
    }
    auto parsed = detail::from_str<WireResponse>(*text, read_wire_response);
    if (!parsed) {
      const LlmError e = decode_or_api_error(*text, std::move(parsed.error()));
      failures.push_back(failure::AttemptFailure::from_llm_error(task, model, e));
      continue;
    }
    Completion choice = first_choice(*parsed);
    if (byte_bpe::looks_byte_garbled(choice.raw)) {
      // Nothing is pushed: a garble is a content verdict, the call succeeded and was billed, and
      // neither column owns it. Only a complete garble is retained for the last-resort salvage; a
      // length-truncated one is incomplete, so repairing it would hand partial JSON to the caller
      // as if it were whole.
      if (choice.finish_reason != std::optional<std::string>{"length"}) {
        last_garbled = garbled_of(model, std::move(choice));
      }
      continue;
    }
    ChatResponse out;
    out.reply = clean_response(core::trim(choice.raw));
    out.generation_id = std::move(parsed->id);
    out.model = audit_model(ep.name, std::move(parsed->model), bare_model);
    out.served_hop = model;
    out.usage = std::move(parsed->usage);
    out.finish_reason = std::move(choice.finish_reason);
    out.failures = std::move(failures);
    co_return out;
  }
  // Exhausted with no clean describe. If any candidate returned a recoverable garble, repair it so
  // that the caller can still parse a describe JSON (a garble of only Ġ and Ċ round-trips to valid
  // JSON) instead of dropping to the text-only path, even when a later candidate failed
  // differently.
  if (last_garbled) {
    co_return salvage(*last_garbled, std::move(failures));
  }
  co_return std::unexpected(LlmError{LlmError::Chain{std::move(failures)}});
}

boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
OpenRouterClient::call_once(OpenRouterClient self, std::shared_ptr<const ChatRequest> req,
                            std::string model) {
  const auto resolved = self.resolve_endpoint(model);
  if (!resolved) {
    co_return std::unexpected(resolved.error());
  }
  const std::string& bare_model = resolved->first;
  const Endpoint& ep = resolved->second;
  const WireRequest wire =
      WireRequest{
          .model = bare_model,
          .messages = &req->messages,
          .temperature = req->temperature,
          .sampling = req->sampling,
          .max_tokens = req->max_tokens,
          .stream = false,
          .user = view_of(req->user),
          .session_id = view_of(req->session_id),
          .metadata = req->metadata ? &*req->metadata : nullptr,
          .response_format = req->response_format ? &*req->response_format : nullptr,
      }
          .for_endpoint(ep.name.has_value());

  std::span<const BodyRule> rules = *self.openrouter_body_rules_;
  if (ep.name) {
    const auto entry = self.providers_->find(std::string{*ep.name});
    rules = entry != self.providers_->end() ? std::span<const BodyRule>{entry->second.body_rules}
                                            : std::span<const BodyRule>{};
  }
  const std::optional<std::string_view> task = view_of(req->task);
  std::string body;
  if (std::ranges::any_of(rules,
                          [&task](const BodyRule& rule) { return rule_matches(rule, task); })) {
    Value merged = wire.to_value();
    apply_body_rules(merged, rules, task);
    body = detail::value_text(merged);
  } else {
    body = wire.json_text();
  }
  http::HeaderMap headers;
  if (ep.headers != nullptr) {
    headers = *ep.headers;
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto sent = co_await detail::post_json_bearer_then_headers(
      *ep.http, std::string{ep.url}, std::move(headers), std::string{ep.api_key}, std::move(body));
  if (!sent) {
    co_return std::unexpected(LlmError{LlmError::Http{std::move(sent.error())}});
  }
  http::Response response = *std::move(sent);
  const std::uint16_t status = response.status();
  if (status < 200 || status >= 300) {
    const auto retry_after = retry_after_secs(response.headers());
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    auto text = co_await response.text();
    co_return std::unexpected(status_failure(status, text, retry_after));
  }

  // Read as text so that a 200 body that is really an error envelope (`{"error":...}` with no
  // `choices`) surfaces the provider's message instead of a bare "missing field choices".
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto text = co_await response.text();
  if (!text) {
    co_return std::unexpected(LlmError{LlmError::Http{std::move(text.error())}});
  }
  auto parsed = detail::from_str<WireResponse>(*text, read_wire_response);
  if (!parsed) {
    co_return std::unexpected(decode_or_api_error(*text, std::move(parsed.error())));
  }
  Completion choice = first_choice(*parsed);
  // A non-stream completion that finished with finish_reason "error" is a mid-generation provider
  // death. Fail the attempt so that the chain advances rather than returning a partial reply that
  // a caller's validity gate would accept as complete.
  if (choice.finish_reason == std::optional<std::string>{"error"}) {
    co_return std::unexpected(
        provider_error("openrouter: non-stream completion finished with finish_reason=error"));
  }
  if (byte_bpe::looks_byte_garbled(choice.raw)) {
    co_return std::unexpected(LlmError{garbled_of(model, std::move(choice))});
  }
  ChatResponse out;
  out.reply = clean_response(core::trim(choice.raw));
  out.generation_id = std::move(parsed->id);
  out.model = audit_model(ep.name, std::move(parsed->model), bare_model);
  out.served_hop = model;
  out.usage = std::move(parsed->usage);
  out.finish_reason = std::move(choice.finish_reason);
  co_return out;
}

} // namespace eros::llm::openrouter
