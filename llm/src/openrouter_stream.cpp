// SPDX-License-Identifier: MIT
// The streaming half of the OpenRouter client: `execute_stream`, `execute_stream_as` and the
// `DeltaStream` they open.
//
// Upstream builds the stream as a chain of stream adapters over reqwest's byte stream: the idle
// bound (`tokio_stream::Timeout`), on a BYOK hop the byte bound (`byok::byte_capped`), the SSE
// parser (`eventsource_stream`), the frame decoder (`filter_map`), and in front of them a chunk
// carrying the header's generation id. `DeltaStreamState` holds the state of each, and `step`
// polls them in that order. The read of the body runs as a coroutine of its own, so that an idle
// timeout leaves it in flight as `Timeout` leaves the inner stream's pending read.

#include "eros/llm/openrouter.hpp"

#include "byok_internal.hpp"
#include "http_request.hpp"
#include "openrouter_internal.hpp"
#include "sse.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/byok.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/provider.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::detail {

namespace asio = boost::asio;

// What a `DeltaStream` owns. Every member but the strand is touched on the strand only. The flags
// come last, so that the members pack.
struct DeltaStreamState {
  DeltaStreamState(const asio::any_io_executor& executor, http::Response body)
      : response(std::move(body)), strand(asio::make_strand(executor)), wake(strand) {}

  // Cancels the read in flight when the stream is destroyed.
  asio::cancellation_signal cancel;
  http::Response response;
  // The idle bound (`tokio_stream::Timeout`): the deadline is set when the stream opens and again
  // after each item; once it has fired it is not polled again until the next item.
  std::chrono::nanoseconds idle{};
  std::chrono::steady_clock::time_point deadline;
  // A BYOK hop: its credentials scrubbed from error text, and its body bounded in bytes.
  std::optional<byok::Redactor> redactor;
  std::optional<byok::ByteCapped> capped;
  // The provider label of the model echo: none for the built-in endpoint.
  std::optional<std::string> ep_name;
  // Events parsed and not yet decoded.
  std::deque<std::expected<sse::Event, std::string>> queue;
  asio::strand<asio::any_io_executor> strand;
  // What the read in flight came back with, until it is taken.
  std::optional<std::expected<std::optional<std::string>, http::HttpError>> ready;
  // What a waiting `step` sleeps on: until the idle deadline, or until the read comes back.
  asio::steady_timer wake;
  sse::EventStream events;
  // The chunk carrying the header's generation id, until it is taken.
  std::optional<openrouter::DeltaChunk> head;

  // A read is in flight.
  bool reading = false;
  // The stream was destroyed: a `next()` still pending starts no read.
  bool closed = false;
  // The body ended, or a read failed: the byte stream is fused.
  bool body_done = false;
  bool poll_deadline = true;
  // A BYOK hop: no generation id from the body.
  bool byok = false;
  // The byte stream under the SSE parser has ended.
  bool bytes_done = false;
  // The SSE parser has ended: what `finish` gave is in `queue`.
  bool events_done = false;
};

} // namespace eros::llm::detail

namespace eros::llm::openrouter {

namespace {

namespace asio = boost::asio;
using core::Value;
using core::json::JsonReader;
using detail::DeltaStreamState;
namespace sse = detail::sse;
using model_config::BodyRule;

using StreamItem = std::optional<std::expected<DeltaChunk, LlmError>>;
// An item of the byte stream under the SSE parser: bytes, or the text of a failed read.
using BytesItem = std::optional<std::expected<std::string, std::string>>;

// Max chars of a frame kept in a `StreamParse` error.
constexpr std::size_t STREAM_PARSE_MAX = 256;

// ── The stream wire frame ────────────────────────────────────────────────────────────────────

struct WireStreamDelta {
  std::optional<std::string> content;
  // Kept as raw JSON so that a provider sending another shape here cannot fail the frame; only a
  // string counts as reasoning.
  std::optional<Value> reasoning;
  // The same text under the DeepSeek-style key some direct endpoints use.
  std::optional<Value> reasoning_content;
};

struct WireStreamChoice {
  WireStreamDelta delta;
  std::optional<std::string> finish_reason;
};

// The top-level `error` object OpenRouter embeds in an HTTP 200 SSE data frame when a provider
// fails mid-stream. `code` is upstream-defined (number or string), kept opaque.
struct WireStreamError {
  std::optional<Value> code;
  std::string message;
};

struct WireStreamFrame {
  std::optional<std::string> id;
  std::optional<std::string> model;
  std::optional<UsageBlock> usage;
  std::vector<WireStreamChoice> choices;
  std::optional<WireStreamError> error;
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

// Marks `field` seen, failing on a second sight.
void once(JsonReader& reader, bool& seen, std::string_view field) {
  if (seen) {
    reader.duplicate_field(field);
  }
  seen = true;
}

// `Option<f64>`.
std::optional<double> read_optional_f64(JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return reader.read_f64();
}

// `UsageBlock`: every field defaulted, as a map or the sequence of its fields.
UsageBlock read_usage(JsonReader& reader) {
  UsageBlock usage;
  if (reader.begin_struct("struct UsageBlock")) {
    bool prompt = false;
    bool completion = false;
    bool total = false;
    bool cost = false;
    while (const auto key = reader.next_key()) {
      if (*key == "prompt_tokens") {
        once(reader, prompt, "prompt_tokens");
        usage.prompt_tokens = reader.read_u64();
      } else if (*key == "completion_tokens") {
        once(reader, completion, "completion_tokens");
        usage.completion_tokens = reader.read_u64();
      } else if (*key == "total_tokens") {
        once(reader, total, "total_tokens");
        usage.total_tokens = reader.read_u64();
      } else if (*key == "cost") {
        once(reader, cost, "cost");
        usage.cost = read_optional_f64(reader);
      } else {
        reader.skip_value();
      }
    }
    return usage;
  }
  if (reader.next_element()) {
    usage.prompt_tokens = reader.read_u64();
    if (reader.next_element()) {
      usage.completion_tokens = reader.read_u64();
      if (reader.next_element()) {
        usage.total_tokens = reader.read_u64();
        if (reader.next_element()) {
          usage.cost = read_optional_f64(reader);
          reader.end_array();
        }
      }
    }
  }
  return usage;
}

// `Option<UsageBlock>`.
std::optional<UsageBlock> read_optional_usage(JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return read_usage(reader);
}

WireStreamDelta read_delta(JsonReader& reader) {
  WireStreamDelta delta;
  if (reader.begin_struct("struct WireStreamDelta")) {
    bool content = false;
    bool reasoning = false;
    bool reasoning_content = false;
    while (const auto key = reader.next_key()) {
      if (*key == "content") {
        once(reader, content, "content");
        delta.content = read_optional_string(reader);
      } else if (*key == "reasoning") {
        once(reader, reasoning, "reasoning");
        delta.reasoning = read_optional_value(reader);
      } else if (*key == "reasoning_content") {
        once(reader, reasoning_content, "reasoning_content");
        delta.reasoning_content = read_optional_value(reader);
      } else {
        reader.skip_value();
      }
    }
    return delta;
  }
  if (reader.next_element()) {
    delta.content = read_optional_string(reader);
    if (reader.next_element()) {
      delta.reasoning = read_optional_value(reader);
      if (reader.next_element()) {
        delta.reasoning_content = read_optional_value(reader);
        reader.end_array();
      }
    }
  }
  return delta;
}

WireStreamChoice read_choice(JsonReader& reader) {
  WireStreamChoice choice;
  if (reader.begin_struct("struct WireStreamChoice")) {
    bool delta = false;
    bool finish_reason = false;
    while (const auto key = reader.next_key()) {
      if (*key == "delta") {
        once(reader, delta, "delta");
        choice.delta = read_delta(reader);
      } else if (*key == "finish_reason") {
        once(reader, finish_reason, "finish_reason");
        choice.finish_reason = read_optional_string(reader);
      } else {
        reader.skip_value();
      }
    }
    return choice;
  }
  if (reader.next_element()) {
    choice.delta = read_delta(reader);
    if (reader.next_element()) {
      choice.finish_reason = read_optional_string(reader);
      reader.end_array();
    }
  }
  return choice;
}

WireStreamError read_stream_error(JsonReader& reader) {
  WireStreamError error;
  if (reader.begin_struct("struct WireStreamError")) {
    bool code = false;
    bool message = false;
    while (const auto key = reader.next_key()) {
      if (*key == "code") {
        once(reader, code, "code");
        error.code = read_optional_value(reader);
      } else if (*key == "message") {
        once(reader, message, "message");
        error.message = reader.read_string();
      } else {
        reader.skip_value();
      }
    }
    return error;
  }
  if (reader.next_element()) {
    error.code = read_optional_value(reader);
    if (reader.next_element()) {
      error.message = reader.read_string();
      reader.end_array();
    }
  }
  return error;
}

std::vector<WireStreamChoice> read_choices(JsonReader& reader) {
  std::vector<WireStreamChoice> choices;
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    choices.push_back(read_choice(reader));
  }
  return choices;
}

WireStreamFrame read_frame(JsonReader& reader) {
  WireStreamFrame frame;
  if (reader.begin_struct("struct WireStreamFrame")) {
    bool id = false;
    bool model = false;
    bool usage = false;
    bool choices = false;
    bool error = false;
    while (const auto key = reader.next_key()) {
      if (*key == "id") {
        once(reader, id, "id");
        frame.id = read_optional_string(reader);
      } else if (*key == "model") {
        once(reader, model, "model");
        frame.model = read_optional_string(reader);
      } else if (*key == "usage") {
        once(reader, usage, "usage");
        frame.usage = read_optional_usage(reader);
      } else if (*key == "choices") {
        once(reader, choices, "choices");
        frame.choices = read_choices(reader);
      } else if (*key == "error") {
        once(reader, error, "error");
        if (reader.read_null()) {
          frame.error = std::nullopt;
        } else {
          frame.error = read_stream_error(reader);
        }
      } else {
        reader.skip_value();
      }
    }
    return frame;
  }
  if (reader.next_element()) {
    frame.id = read_optional_string(reader);
    if (reader.next_element()) {
      frame.model = read_optional_string(reader);
      if (reader.next_element()) {
        frame.usage = read_optional_usage(reader);
        if (reader.next_element()) {
          frame.choices = read_choices(reader);
          if (reader.next_element()) {
            if (!reader.read_null()) {
              frame.error = read_stream_error(reader);
            }
            reader.end_array();
          }
        }
      }
    }
  }
  return frame;
}

// The reasoning text of one delta: a non-empty string `reasoning` wins, else a non-empty string
// `reasoning_content`. Any other shape is not reasoning.
std::optional<std::string> delta_reasoning(const WireStreamDelta& delta) {
  const auto text = [](const std::optional<Value>& value) -> std::optional<std::string> {
    if (!value || !value->is_string()) {
      return std::nullopt;
    }
    std::string s = value->get<std::string>();
    if (s.empty()) {
      return std::nullopt;
    }
    return s;
  };
  if (auto reasoning = text(delta.reasoning)) {
    return reasoning;
  }
  return text(delta.reasoning_content);
}

// `s.chars().take(n).collect()`.
std::string take_chars(std::string_view s, std::size_t n) {
  std::size_t pos = 0;
  for (std::size_t i = 0; i < n && pos < s.size(); ++i) {
    core::next_char(s, pos);
  }
  return std::string{s.substr(0, pos)};
}

// `HeaderValue::to_str`: visible ASCII and tab only.
bool visible_ascii(std::string_view value) {
  return std::ranges::all_of(value, [](char c) {
    const auto byte = static_cast<unsigned char>(c);
    return (byte >= 32 && byte < 127) || byte == '\t';
  });
}

// `format!("byok-{:032x}", rand::random::<u128>())`.
std::string minted_generation_id() {
  static constexpr std::string_view HEX = "0123456789abcdef";
  std::random_device device;
  std::string id = "byok-";
  for (int word = 0; word < 4; ++word) {
    const std::uint32_t bits = device();
    for (int shift = 28; shift >= 0; shift -= 4) {
      id += HEX[(bits >> static_cast<unsigned>(shift)) & 0xFU];
    }
  }
  return id;
}

// One SSE event through the frame decoder: nothing for `[DONE]`, else a chunk or an error.
StreamItem decode_event(const DeltaStreamState& state,
                        const std::expected<sse::Event, std::string>& event) {
  if (!event) {
    return std::unexpected(LlmError{LlmError::Stream{event.error()}});
  }
  const std::string& data = event->data;
  if (data == "[DONE]") {
    return std::nullopt;
  }
  auto parsed = core::json::from_str<WireStreamFrame>(data, read_frame);
  if (!parsed) {
    // A BYOK hop scrubs the frame before the cut, so that no prefix of a credential survives it.
    const std::string text = state.redactor ? state.redactor->apply(data) : data;
    return std::unexpected(LlmError{LlmError::StreamParse{take_chars(text, STREAM_PARSE_MAX)}});
  }
  WireStreamFrame& frame = *parsed;
  // A mid-stream provider failure arrives as a normal-looking 200 SSE frame with a top-level
  // `error` (or `finish_reason: "error"`). It must fail the attempt, so that the caller's
  // fallback chain runs, not parse as an empty chunk that lets a partial reply persist as a clean
  // success.
  if (frame.error) {
    const Value* code = frame.error->code ? &*frame.error->code : nullptr;
    // A BYOK hop scrubs the raw message before the preview cuts it, then every field.
    ParsedErrorBody body = state.redactor ? state.redactor->apply_body(mid_stream_error_body(
                                                code, state.redactor->apply(frame.error->message)))
                                          : mid_stream_error_body(code, frame.error->message);
    return std::unexpected(LlmError{LlmError::Provider{std::move(body)}});
  }
  WireStreamChoice choice;
  if (!frame.choices.empty()) {
    choice = std::move(frame.choices.front());
  }
  if (choice.finish_reason == std::optional<std::string>{"error"}) {
    LlmError::Provider failure{
        ParsedErrorBody::message_only("openrouter stream terminated with finish_reason=error"),
    };
    return std::unexpected(LlmError{std::move(failure)});
  }
  DeltaChunk chunk;
  chunk.reasoning = delta_reasoning(choice.delta);
  if (choice.delta.content && !choice.delta.content->empty()) {
    chunk.content = std::move(choice.delta.content);
  }
  chunk.finish_reason = std::move(choice.finish_reason);
  chunk.usage = frame.usage;
  // A BYOK hop keeps the id minted when it opened.
  if (!state.byok) {
    chunk.generation_id = std::move(frame.id);
  }
  // A custom endpoint's echo self-identifies as `<echo>@<provider>`, escaped so that a literal
  // `@` in it cannot fake a second provider suffix; an OpenRouter echo stays as it came.
  if (frame.model) {
    chunk.model = state.ep_name ? provider::escape_model_id(*frame.model) + "@" + *state.ep_name
                                : std::move(*frame.model);
  }
  return chunk;
}

// The read of the next bytes of the body, a coroutine of its own on the strand. What it comes
// back with waits in `ready`, and wakes a waiting `step`.
asio::awaitable<void> read_one(std::shared_ptr<DeltaStreamState> state) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto read = co_await state->response.chunk();
  state->ready = std::move(read);
  state->reading = false;
  state->wake.cancel();
}

// The next item of the idle-bounded byte stream: bytes, the text of a failed read (after which
// the body ends) or of the idle timeout, nothing at the end of the body.
asio::awaitable<BytesItem> idle_item(std::shared_ptr<DeltaStreamState> state) {
  if (state->body_done) {
    co_return std::nullopt;
  }
  while (true) {
    if (state->ready) {
      auto read = std::move(*state->ready);
      state->ready.reset();
      if (!read) {
        state->body_done = true;
        state->deadline = std::chrono::steady_clock::now() + state->idle;
        state->poll_deadline = true;
        co_return std::unexpected(http::to_string(strip_url(std::move(read.error()), state->byok)));
      }
      if (!read->has_value()) {
        state->body_done = true;
        co_return std::nullopt;
      }
      state->deadline = std::chrono::steady_clock::now() + state->idle;
      state->poll_deadline = true;
      co_return std::move(**read);
    }
    if (!state->reading) {
      if (state->closed) {
        throw boost::system::system_error(asio::error::operation_aborted);
      }
      state->reading = true;
      asio::co_spawn(state->strand, read_one(state),
                     asio::bind_cancellation_slot(state->cancel.slot(), asio::detached));
      continue;
    }
    if (state->poll_deadline && std::chrono::steady_clock::now() >= state->deadline) {
      state->poll_deadline = false;
      const auto secs = std::chrono::duration_cast<std::chrono::seconds>(state->idle).count();
      co_return std::unexpected(std::string{STREAM_IDLE_TIMEOUT_MSG} + ": no bytes for " +
                                std::to_string(secs) + "s");
    }
    state->wake.expires_at(state->poll_deadline ? state->deadline
                                                : std::chrono::steady_clock::time_point::max());
    boost::system::error_code ec;
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `read_one`.
    co_await state->wake.async_wait(asio::redirect_error(asio::use_awaitable, ec));
    if (ec == asio::error::operation_aborted && !state->ready) {
      // Not the read coming back: the caller cancelled `next`. The read goes on.
      throw boost::system::system_error(ec);
    }
  }
}

// The next item of the byte stream the SSE parser reads: on a BYOK hop through the byte bound.
asio::awaitable<BytesItem> bytes_item(std::shared_ptr<DeltaStreamState> state) {
  if (state->bytes_done) {
    co_return std::nullopt;
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `read_one`.
  BytesItem item = co_await idle_item(state);
  if (item && state->capped) {
    item = state->capped->step(std::move(*item));
  }
  if (!item) {
    state->bytes_done = true;
  }
  co_return item;
}

// The next item of the stream, on the strand.
asio::awaitable<StreamItem> step(std::shared_ptr<DeltaStreamState> state) {
  if (state->head) {
    StreamItem head{std::move(*state->head)};
    state->head.reset();
    co_return head;
  }
  while (true) {
    while (!state->queue.empty()) {
      auto event = std::move(state->queue.front());
      state->queue.pop_front();
      if (StreamItem item = decode_event(*state, event)) {
        co_return item;
      }
    }
    if (state->events_done) {
      co_return std::nullopt;
    }
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `read_one`.
    BytesItem bytes = co_await bytes_item(state);
    if (!bytes) {
      std::ranges::move(state->events.finish(), std::back_inserter(state->queue));
      state->events_done = true;
    } else if (!*bytes) {
      co_return std::unexpected(LlmError{LlmError::Stream{"Transport error: " + bytes->error()}});
    } else {
      std::ranges::move(state->events.push(**bytes), std::back_inserter(state->queue));
    }
  }
}

asio::awaitable<StreamItem> next_of(std::shared_ptr<DeltaStreamState> state) {
  const auto strand = state->strand;
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as in `read_one`.
  co_return co_await asio::co_spawn(strand, step(std::move(state)), asio::use_awaitable);
}

LlmError config_error(std::string text) { return LlmError{LlmError::Config{std::move(text)}}; }

std::optional<std::string_view> view_of(const std::optional<std::string>& text) {
  if (!text) {
    return std::nullopt;
  }
  return std::string_view{*text};
}

} // namespace

DeltaStream::DeltaStream(std::shared_ptr<detail::DeltaStreamState> state)
    : state_(std::move(state)) {}

DeltaStream::DeltaStream(DeltaStream&& other) noexcept = default;
DeltaStream& DeltaStream::operator=(DeltaStream&& other) noexcept {
  if (this != &other) {
    // The stream held so far is closed as its destructor closes it.
    const DeltaStream old{std::move(*this)};
    state_ = std::move(other.state_);
  }
  return *this;
}

// Posting to the strand of a live executor throws only on allocation failure, which terminates.
// NOLINTNEXTLINE(bugprone-exception-escape)
DeltaStream::~DeltaStream() {
  if (state_) {
    // The read in flight, if any, holds the state until it comes back: cancelling it closes the
    // connection.
    asio::post(state_->strand, [state = state_] {
      state->closed = true;
      state->cancel.emit(asio::cancellation_type::terminal);
    });
  }
}

boost::asio::awaitable<std::optional<std::expected<DeltaChunk, LlmError>>> DeltaStream::next() {
  return next_of(state_);
}

boost::asio::awaitable<std::expected<DeltaStream, LlmError>>
OpenRouterClient::execute_stream(ChatRequest req) const {
  std::string model = req.model;
  return open_stream(*this, std::move(req), std::move(model), STREAM_IDLE_TIMEOUT);
}

boost::asio::awaitable<std::expected<DeltaStream, LlmError>>
OpenRouterClient::execute_stream_as(ChatRequest req, std::string model) const {
  return open_stream(*this, std::move(req), std::move(model), STREAM_IDLE_TIMEOUT);
}

boost::asio::awaitable<std::expected<DeltaStream, LlmError>>
OpenRouterClient::open_stream(OpenRouterClient self, ChatRequest req, std::string model,
                              std::chrono::nanoseconds idle) {
  if (model.empty()) {
    co_return std::unexpected(
        config_error("openrouter: execute_stream requires a non-empty model"));
  }
  const auto resolved = self.resolve_endpoint(model);
  if (!resolved) {
    co_return std::unexpected(resolved.error());
  }
  const std::string& bare_model = resolved->first;
  const Endpoint& ep = resolved->second;
  // A BYOK hop's echo is labelled `byok`, never the end user's own provider name.
  std::optional<std::string> ep_name;
  if (self.byok_) {
    ep_name = std::string{byok::AUDIT_LABEL};
  } else if (ep.name) {
    ep_name = std::string{*ep.name};
  }
  std::optional<byok::Redactor> redactor;
  if (self.byok_) {
    redactor.emplace(ep.api_key, ep.headers, ep.url);
  }
  const WireRequest wire =
      WireRequest{
          .model = bare_model,
          .messages = &req.messages,
          .temperature = req.temperature,
          .sampling = req.sampling,
          .max_tokens = req.max_tokens,
          .stream = true,
          .user = view_of(req.user),
          .session_id = view_of(req.session_id),
          .metadata = req.metadata ? &*req.metadata : nullptr,
          .response_format = req.response_format ? &*req.response_format : nullptr,
      }
          .for_endpoint(ep.name.has_value());

  std::span<const BodyRule> rules = *self.openrouter_body_rules_;
  if (ep.name) {
    const auto entry = self.providers_->find(std::string{*ep.name});
    rules = entry != self.providers_->end() ? std::span<const BodyRule>{entry->second.body_rules}
                                            : std::span<const BodyRule>{};
  }
  const std::optional<std::string_view> task = view_of(req.task);
  std::string body;
  if (std::ranges::any_of(rules,
                          [&task](const BodyRule& rule) { return rule_matches(rule, task); })) {
    Value merged = wire.to_value();
    apply_body_rules(merged, rules, task);
    body = core::json::value_text(merged);
  } else {
    body = wire.json_text();
  }
  http::HeaderMap headers;
  if (ep.headers != nullptr) {
    headers = *ep.headers;
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model coroutines.
  auto sent = co_await detail::post_json_bearer_then_headers(
      *ep.http, std::string{ep.url}, std::move(headers), std::string{ep.api_key}, std::move(body),
      std::string{"text/event-stream"});
  if (!sent) {
    co_return std::unexpected(
        LlmError{LlmError::Http{strip_url(std::move(sent.error()), self.byok_)}});
  }
  http::Response response = *std::move(sent);
  const std::uint16_t status = response.status();
  if (status < 200 || status >= 300) {
    const auto retry_after = retry_after_secs(response.headers());
    ParsedErrorBody parsed;
    if (redactor) {
      // An end user's endpoint is untrusted: read a bounded prefix and scrub it before and after
      // parsing.
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
      const std::string text =
          co_await byok::read_capped(std::move(response), byok::ERROR_BODY_MAX);
      parsed = redactor->apply_body(parse_error_body(redactor->apply(text)));
    } else {
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
      auto text = co_await response.text();
      parsed = parse_error_body(text ? *text : std::string{});
    }
    LlmError::Status failure{
        ._0 = status,
        ._1 = std::move(parsed),
        ._2 = retry_after,
    };
    co_return std::unexpected(LlmError{std::move(failure)});
  }

  // The generation id from the `X-Generation-Id` header, taken the moment the head arrives, so
  // that a stream that dies before its first id-bearing frame still yields an audit handle. A
  // BYOK hop's id is minted instead, once per call, and its frames carry none: a provider-chosen
  // id could collide with another session's row.
  std::optional<std::string> header_gen_id;
  if (self.byok_) {
    header_gen_id = minted_generation_id();
  } else if (const std::string* value = response.headers().get("x-generation-id");
             value != nullptr && visible_ascii(*value)) {
    header_gen_id = *value;
  }

  const auto executor = co_await asio::this_coro::executor;
  auto state = std::make_shared<DeltaStreamState>(executor, std::move(response));
  state->idle = idle;
  state->deadline = std::chrono::steady_clock::now() + idle;
  state->byok = self.byok_;
  state->redactor = std::move(redactor);
  if (self.byok_) {
    state->capped.emplace(byok::stream_byte_limit(req.max_tokens));
  }
  state->ep_name = std::move(ep_name);
  if (header_gen_id) {
    DeltaChunk head;
    head.generation_id = std::move(header_gen_id);
    state->head = std::move(head);
  }
  co_return DeltaStream{std::move(state)};
}

} // namespace eros::llm::openrouter
