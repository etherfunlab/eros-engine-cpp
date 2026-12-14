// SPDX-License-Identifier: MIT
#pragma once

// The OpenRouter chat-completions client: a thin HTTP wrapper around
// `POST https://openrouter.ai/api/v1/chat/completions` that walks a candidate chain of models and
// returns the plain-text reply, with no JSON evaluation. A model slug `<id>@<name>` posts to the
// custom `[providers]` endpoint `<name>` instead.

#include "eros/llm/error.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/provider.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace eros::llm::detail {
struct DeltaStreamState;
struct StreamProbe;
} // namespace eros::llm::detail

namespace eros::llm::openrouter {

// The items of one streamed completion, in order: a chunk per SSE data frame but the `[DONE]`
// sentinel (a frame that decodes with no field set gives a chunk with none), an error per frame
// that fails, and at the head a chunk carrying only the generation id when the response named
// one. Move-only; it owns the response, the SSE parser, the idle bound and, on a BYOK hop, the
// redaction and byte bound. Destroying it closes the connection. Like the response, it belongs to
// the execution context of the coroutine that opened it, which must outlive it.
//
// The body is bounded in time between its bytes: when no byte arrives for the stream idle timeout
// (45 s) the next item is the error `Transport error: openrouter stream idle timeout: no bytes for
// 45s`, and the read goes on; the bound starts again with the next bytes. A BYOK body is bounded
// in bytes too (`max(1 MiB, max_tokens × 1 KiB)`): past it the next item is the error
// `Transport error: byok: response exceeded <limit> bytes`, and the stream ends once one more read
// has come back. After a failed read the stream ends.
class DeltaStream {
public:
  DeltaStream(DeltaStream&& other) noexcept;
  DeltaStream& operator=(DeltaStream&& other) noexcept;
  DeltaStream(const DeltaStream&) = delete;
  DeltaStream& operator=(const DeltaStream&) = delete;
  ~DeltaStream();

  // The next item, nothing once the stream has ended. One call at a time. A body whose first text
  // starts with a byte order mark throws `std::logic_error`, as upstream's SSE parser panics while
  // the stream is polled: the stream is not to be read again. A cancelled call throws
  // `boost::system::system_error` (`operation_aborted`) and leaves the stream as it was, its read
  // still going; a caller that bounds a call with `cancel_after` on a multi-threaded executor runs
  // it on a strand. A call awaited after the stream is destroyed starts no read: where it would,
  // it throws `boost::system::system_error` (`operation_aborted`).
  boost::asio::awaitable<std::optional<std::expected<DeltaChunk, LlmError>>> next();

private:
  friend class OpenRouterClient;
  explicit DeltaStream(std::shared_ptr<detail::DeltaStreamState> state);

  std::shared_ptr<detail::DeltaStreamState> state_;
};

// A copy shares its connection pools, as a cloned `reqwest::Client` does.
class OpenRouterClient {
public:
  // The production constructor: pins OpenRouter's canonical URL.
  explicit OpenRouterClient(std::string api_key);

  // Lets a caller override the OpenRouter endpoint. Meant for tests that put a fake server in
  // front of the client; production code uses the constructor.
  static OpenRouterClient with_base_url(std::string api_key, std::string base_url);

  // Installs `[providers].openrouter.headers` as default headers on the built-in-endpoint client.
  // The client of the custom providers is untouched: their headers ride per request.
  [[nodiscard]] OpenRouterClient with_openrouter_headers(http::HeaderMap headers) &&;

  // Overrides the built-in chat URL from `[providers].openrouter.chat`; none keeps the pinned
  // default.
  [[nodiscard]] OpenRouterClient with_openrouter_chat_url(std::optional<std::string> url) &&;

  // Installs the `[providers]` endpoint map.
  [[nodiscard]] OpenRouterClient
  with_providers(std::unordered_map<std::string, provider::ProviderEndpoint> providers) &&;

  // Installs `[providers].openrouter.body` rules for the built-in endpoint; custom providers carry
  // theirs on `ProviderEndpoint`.
  [[nodiscard]] OpenRouterClient
  with_openrouter_body_rules(std::vector<model_config::BodyRule> rules) &&;

  // A per-turn client for an end user's own endpoints. It has no built-in endpoint: a slug
  // without a suffix naming one of `providers` fails with `LlmError::Config`. `http` is the
  // guarded client of `byok::build_http`.
  static OpenRouterClient
  byok(const http::Client& http,
       std::unordered_map<std::string, provider::ProviderEndpoint> providers);

  // Executes a chat completion, walking the candidate chain (`req.model`, then the entries of
  // `req.fallback_model`) in order; the first success wins. An empty model string is left out of
  // the chain, so a misconfigured `model = ""` or `fallback = [""]` is caught locally as
  // `LlmError::Config` instead of producing a remote 400.
  [[nodiscard]] boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
  execute(ChatRequest req) const;

  // Executes a one-shot vision describe, walking the chain as `execute` does. Returns the model's
  // text reply (expected JSON; parsing is the caller's job).
  [[nodiscard]] boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
  execute_vision(VisionRequest req) const;

  // Opens a streaming chat completion against the single model `req.model`. Walking a fallback
  // chain is the caller's job.
  [[nodiscard]] boost::asio::awaitable<std::expected<DeltaStream, LlmError>>
  execute_stream(ChatRequest req) const;

  // Like `execute_stream`, but `model` is the one sent: `req.model` and `req.fallback_model` are
  // ignored, so that a fallback chain retries the same request against each candidate. An empty
  // `model` is `LlmError::Config`. A response that is not a success is `LlmError::Status`, its
  // body read whole (on a BYOK hop: its first 64 KiB, the credentials of the endpoint replaced
  // by `<redacted>` before and after parsing).
  [[nodiscard]] boost::asio::awaitable<std::expected<DeltaStream, LlmError>>
  execute_stream_as(ChatRequest req, std::string model) const;

private:
  friend struct detail::StreamProbe;

  // A resolved posting target: where one candidate's request goes. No name: the built-in
  // OpenRouter endpoint (the `[providers].openrouter.headers` ride on `http`, the full wire).
  // A name: a `[providers]` entry (the plain client, its own declared headers per request, the
  // strict OpenAI wire subset, an audit model suffixed `@name`). The views point into the client.
  struct Endpoint {
    std::string_view url;
    std::string_view api_key;
    const http::Client* http;
    std::optional<std::string_view> name;
    // None for the built-in endpoint; the entry's headers for a custom one, applied per request
    // since `plain_http_` carries no default headers.
    const http::HeaderMap* headers;
  };

  OpenRouterClient(http::Client http, http::Client plain_http, std::string api_key,
                   std::string base_url);

  static boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
  execute_chain(OpenRouterClient self, ChatRequest req);
  static boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
  vision_chain(OpenRouterClient self, VisionRequest req);
  static boost::asio::awaitable<std::expected<ChatResponse, LlmError>>
  call_once(OpenRouterClient self, std::shared_ptr<const ChatRequest> req, std::string model);
  // `execute_stream_as` with the idle bound `idle`: `STREAM_IDLE_TIMEOUT` but in tests.
  static boost::asio::awaitable<std::expected<DeltaStream, LlmError>>
  open_stream(OpenRouterClient self, ChatRequest req, std::string model,
              std::chrono::nanoseconds idle);

  // Splits a candidate slug and resolves where it posts. The api-key emptiness guard lives here,
  // per endpoint, so that a mixed chain checks the key of the endpoint each candidate actually
  // uses. An unknown provider is `LlmError::Config`, which advances the caller's candidate chain.
  // `openrouter` is a reserved alias for "no suffix": a slug suffixed `@openrouter` is the same
  // as the slug without it (built-in endpoint, attributed client, full OpenRouter wire, no
  // `[providers]` lookup).
  [[nodiscard]] std::expected<std::pair<std::string, Endpoint>, LlmError>
  resolve_endpoint(std::string_view slug) const;

  // The client of the built-in endpoint: the `[providers].openrouter.headers` ride on it.
  http::Client http_;
  // The client of every custom provider, without those default headers.
  http::Client plain_http_;
  std::string api_key_;
  std::string base_url_;
  // The custom `[providers]` endpoints, name to endpoint. Empty by default.
  std::shared_ptr<const std::unordered_map<std::string, provider::ProviderEndpoint>> providers_;
  // `[providers].openrouter.body` rules for the built-in endpoint. Empty by default.
  std::shared_ptr<const std::vector<model_config::BodyRule>> openrouter_body_rules_;
  // A per-turn BYOK client: the echo of a stream is labelled `byok`, the engine mints the
  // generation id, transport errors lose their URL, the endpoint's credentials are scrubbed from
  // provider error text, and the bytes read are bounded. Only a streamed hop serves BYOK.
  bool byok_ = false;
};

} // namespace eros::llm::openrouter
