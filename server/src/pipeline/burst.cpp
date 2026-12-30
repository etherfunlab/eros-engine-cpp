// SPDX-License-Identifier: MIT
#include "pipeline/burst.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/post_process.hpp"
#include "pipeline/signals.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/byte_bpe.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/llm/provider.hpp"
#include "eros/llm/stream_scrub.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/error_handling.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace asio = boost::asio;

namespace {

namespace chat = store::repo::chat;
using llm::failure::AttemptFailure;
using llm::failure::GatewayError;
using llm::failure::GatewayKind;
using llm::openrouter::DeltaChunk;
using llm::openrouter::DeltaStream;
using log::kTarget;
using Clock = std::chrono::steady_clock;

// A provider that accepts the connection and never sends headers gives the attempt up.
constexpr std::chrono::seconds STREAM_OPEN_TIMEOUT{20};
// The cap on one model's whole generation.
constexpr std::chrono::seconds STREAM_TOTAL_TIMEOUT{120};

std::uint64_t millis_since(Clock::time_point start) {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
}

// `failure_pointer`: the column that holds a failure's detail.
std::string_view failure_pointer(const AttemptFailure& failure) {
  return std::holds_alternative<llm::failure::UpstreamAttempt>(failure.value) ? "upstream_error"
                                                                              : "gateway_error";
}

// `build_metadata`: what every assistant row of the burst records of its turn.
core::Value build_metadata(const BurstInputs& in) {
  core::Value out = core::Value::object();
  out["prompt_traits"] = in.trait_tags;
  out["memory_scope"] = core::Value(core::Json(in.memory_scope));
  out["affinity_scope"] = core::Value(core::Json(in.affinity_scope));
  if (in.tier) {
    out["tier"] = *in.tier;
  }
  return out;
}

// One model's attempt: what its stream gave.
struct Attempt {
  explicit Attempt(const std::vector<llm::model_config::CompiledRegexRule>& rules,
                   std::string_view bare_model)
      : scrubber(rules, bare_model) {}

  core::Uuid id = new_ulid();
  Clock::time_point started = Clock::now();
  // The raw text; the deltas carry the scrubbed one.
  std::string acc;
  llm::stream_scrub::StreamScrubber scrubber;
  std::optional<llm::openrouter::UsageBlock> usage;
  std::optional<std::string> generation_id;
  std::optional<std::string> served_model;
  bool truncated = false;
  bool empty_completion = false;
  std::optional<std::uint64_t> ttft_ms;
  std::string_view outcome = "served";

  // Sends what the scrubber let through, if anything.
  void emit(const FrameSink& sink, std::string text) {
    if (text.empty()) {
      return;
    }
    if (!ttft_ms) {
      ttft_ms = millis_since(started);
    }
    sink(ProtocolFrame::Delta{.message_id = ulid_string(id), .content = std::move(text)});
  }

  void fail(AttemptFailure failure, std::vector<AttemptFailure>& failures) {
    truncated = true;
    outcome = failure_pointer(failure);
    failures.push_back(std::move(failure));
  }

  void take(const FrameSink& sink, DeltaChunk chunk) {
    if (chunk.content) {
      acc += *chunk.content;
      emit(sink, scrubber.push(*chunk.content));
    }
    if (chunk.usage) {
      usage = chunk.usage;
    }
    if (chunk.generation_id) {
      generation_id = std::move(chunk.generation_id);
    }
    if (chunk.model) {
      served_model = std::move(chunk.model);
    }
    if (chunk.finish_reason == "length") {
      truncated = true;
      outcome = "length";
    } else if (chunk.finish_reason == "content_filter") {
      truncated = true;
      outcome = "content_filter";
    }
  }
};

AttemptFailure timed_out(std::string task, std::string model, GatewayKind kind,
                         std::string message) {
  return {
      .value =
          GatewayError{
              .task = std::move(task),
              .model = std::move(model),
              .kind = kind,
              .message = std::move(message),
          },
  };
}

// Streams `model`'s generation into `attempt`; every failure goes to `failures`. Its references are
// to the burst's own frame, which awaits it.
asio::awaitable<void> run_attempt(const BurstInputs& in, const FrameSink& sink,
                                  const std::string& task, const std::string& model,
                                  Attempt& attempt, std::vector<AttemptFailure>& failures) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto opened = co_await timeout<std::expected<DeltaStream, llm::LlmError>>(
      STREAM_OPEN_TIMEOUT, in.state.openrouter->execute_stream_as(in.req, model));
  if (!opened) {
    log::warn(kTarget, std::format("stream: open timeout ({}s), advancing chain",
                                   STREAM_OPEN_TIMEOUT.count()));
    attempt.fail(
        timed_out(task, model, GatewayKind::OpenTimeout,
                  std::format("stream open timeout after {}s", STREAM_OPEN_TIMEOUT.count())),
        failures);
    co_return;
  }
  if (!*opened) {
    const llm::LlmError& error = opened->error();
    log::warn(kTarget, std::format("stream: upstream open err: {}", to_string(error)));
    attempt.fail(AttemptFailure::from_llm_error(task, model, error), failures);
    co_return;
  }
  DeltaStream stream = std::move(**opened);
  const Clock::time_point deadline = Clock::now() + STREAM_TOTAL_TIMEOUT;
  while (true) {
    auto polled = co_await timeout<std::optional<std::expected<DeltaChunk, llm::LlmError>>>(
        deadline - Clock::now(), stream.next());
    if (!polled) {
      log::warn(kTarget, std::format("stream: total timeout ({}s), advancing chain",
                                     STREAM_TOTAL_TIMEOUT.count()));
      attempt.fail(
          timed_out(task, model, GatewayKind::TotalTimeout,
                    std::format("stream total timeout after {}s", STREAM_TOTAL_TIMEOUT.count())),
          failures);
      break;
    }
    std::optional<std::expected<DeltaChunk, llm::LlmError>>& item = *polled;
    if (!item) {
      break;
    }
    if (!*item) {
      log::warn(kTarget, std::format("stream: upstream chunk err: {}", to_string(item->error())));
      attempt.fail(AttemptFailure::from_llm_error(task, model, item->error()), failures);
      break;
    }
    attempt.take(sink, std::move(**item));
  }
  if (!attempt.truncated && attempt.acc.empty()) {
    attempt.empty_completion = true;
    attempt.outcome = "empty";
  }
}

void log_attempt(const Attempt& attempt, std::string_view model, std::size_t index) {
  std::string line = std::format("chat stream attempt model={} attempt={}", model, index);
  if (attempt.ttft_ms) {
    line += std::format(" ttft_ms={}", *attempt.ttft_ms);
  }
  line +=
      std::format(" total_ms={} outcome=\"{}\"", millis_since(attempt.started), attempt.outcome);
  log::info("stream_metrics", line);
}

asio::awaitable<void> persist(const BurstInputs& in, chat::AssistantInsert row,
                              std::string_view what) {
  std::vector<chat::AssistantInsert> rows;
  rows.push_back(std::move(row));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto stored = co_await chat::insert_assistant_batch(in.state.pool, in.session_id,
                                                            in.user_message_id, std::move(rows));
  if (!stored) {
    log::warn(kTarget,
              std::format("stream: {} persist failed: {}", what, store::to_string(stored.error())));
  }
}

// `build_stream_failure_pseudo_ghost` and `build_garble_repaired_replacement` from the text on: the
// message that stands for a chain none of whose models served. It continues `last`, the last bubble
// the user saw, and names no model.
asio::awaitable<BurstOutcome> replace_failed(const BurstInputs& in, const FrameSink& sink,
                                             std::string content, std::string_view reason,
                                             std::string_view what, core::Uuid last,
                                             const std::string& task, std::size_t chain_len,
                                             std::vector<AttemptFailure> failures) {
  const core::Uuid id = new_ulid();
  const auto retries = static_cast<std::uint32_t>(chain_len - 1);
  core::Value metadata = build_metadata(in);
  metadata["fallback_reason"] = std::string(reason);
  metadata["retries_chat"] = retries;
  failures.push_back({
      .value =
          GatewayError{
              .task = task,
              .kind = GatewayKind::ChainExhausted,
              .message = std::format("all {} candidates failed", chain_len),
          },
  });
  const SplitFailures split = split_failures(failures);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await persist(in,
                   chat::AssistantInsert{
                       .id = id,
                       .content = content,
                       .assistant_action_type = "reply",
                       .continues_from_message_id = last,
                       .truncated = false,
                       .generation_id = std::nullopt,
                       .filter_audit = std::nullopt,
                       .metadata = std::move(metadata),
                       .llm_attempts = column_of(split.llm_attempts),
                       .gateway_errors = column_of(split.gateway_errors),
                       .speaker_session_id = std::nullopt,
                   },
                   what);
  sink(ProtocolFrame::Meta{.message_id = ulid_string(id), .continues_from = ulid_string(last)});
  sink(ProtocolFrame::Delta{.message_id = ulid_string(id), .content = content});
  sink(ProtocolFrame::Done{.message_id = ulid_string(id)});
  BurstOutcome out;
  out.produced.push_back({
      .message_id = id,
      .full_text = std::move(content),
      .action = in.plan_action,
  });
  out.retries_chat = retries;
  out.failures = std::move(failures);
  co_return out;
}

// The stored fallback phrase; none when there is none or it cannot be read.
asio::awaitable<std::optional<std::string>> fallback_phrase(const BurstInputs& in) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto phrase =
      co_await store::repo::error_handling::pick_chat_stream_fallback_phrase(in.state.pool);
  if (!phrase) {
    log::warn(kTarget,
              std::format("stream: fallback phrase lookup failed: {}; emitting Error frame",
                          store::to_string(phrase.error())));
    co_return std::nullopt;
  }
  if (!*phrase) {
    log::debug(kTarget, "stream: no fallback phrase configured; emitting Error frame");
  }
  co_return std::move(*phrase);
}

// The served text of an attempt: `output_regex` applied to the whole of it, with its audit.
struct Served {
  std::string content;
  std::optional<chat::FilterAudit> audit;
  // The rules left nothing of a reply that had text.
  bool regex_ghost = false;
};

Served serve(const AppState& state, std::string_view bare_model, const std::string& raw,
             bool promises_image) {
  auto strip = llm::model_config::apply_output_regex(*state.output_regex, bare_model, raw);
  Served out;
  if (!strip.matched_rules.empty()) {
    core::Value triggers = core::Value::object();
    triggers["regex"] = strip.matched_rules;
    out.audit = chat::FilterAudit{
        .pre_filter_content = raw,
        .filter_model = "<regex>",
        .filter_triggers = std::move(triggers),
        .f_client_msg_id = "f_" + ulid_string(new_ulid()),
        .f_generation_id = std::nullopt,
    };
    out.regex_ghost = strip.cleaned.empty() && !promises_image;
  }
  out.content = std::move(strip.cleaned);
  return out;
}

} // namespace

std::vector<std::string> reply_chain(const llm::openrouter::ChatRequest& req) {
  std::vector<std::string> chain{req.model};
  chain.insert(chain.end(), req.fallback_model.begin(), req.fallback_model.end());
  std::erase(chain, "");
  return chain;
}

std::optional<core::Value> filter_usage_keys(std::optional<core::Value> usage,
                                             const std::set<std::string, std::less<>>& hidden) {
  if (usage && usage->is_object()) {
    for (const std::string& key : hidden) {
      usage->erase(key);
    }
  }
  return usage;
}

ProtocolFrame chain_failed(std::span<const AttemptFailure> failures) {
  ProtocolFrame::Error out{
      .code = StreamErrorCode::UpstreamUnavailable,
      .retryable = true,
      .message = "all fallback models truncated",
      .user_message = "AI 服务暂时不可用，稍后再试",
  };
  if (failures.empty()) {
    return out;
  }
  const AttemptFailure& last = failures.back();
  out.retryable = llm::failure::is_retryable_status(llm::failure::response_status_for(last));
  if (const auto* upstream = std::get_if<llm::failure::UpstreamAttempt>(&last.value)) {
    if (upstream->http_status == 429) {
      out.code = StreamErrorCode::RateLimited;
    }
    out.upstream_status = upstream->http_status;
    out.provider_code = upstream->provider_code;
    return out;
  }
  switch (std::get<GatewayError>(last.value).kind) {
  case GatewayKind::OpenTimeout:
  case GatewayKind::TotalTimeout:
  case GatewayKind::IdleTimeout:
    out.code = StreamErrorCode::Timeout;
    break;
  case GatewayKind::Config:
    out.code = StreamErrorCode::Internal;
    break;
  case GatewayKind::Transport:
  case GatewayKind::Decode:
  case GatewayKind::ChainExhausted:
    break;
  }
  return out;
}

asio::awaitable<std::optional<BurstOutcome>> drive_chat_burst_for(BurstInputs in, FrameSink sink) {
  const std::vector<std::string> chain = reply_chain(in.req);
  if (chain.empty()) {
    sink(internal_error("no models configured"));
    co_return std::nullopt;
  }
  const std::string task = in.req.task.value_or("chat_companion");
  const bool promises_image = core::promises_image(in.plan_action);

  std::optional<core::Uuid> continues_from;
  // The repaired text of the last attempt that came back whole but garbled: what the burst falls
  // back on when no later model serves.
  std::optional<std::string> last_complete_garble;
  std::vector<AttemptFailure> failures;
  for (std::size_t index = 0; index < chain.size(); ++index) {
    const std::string& model = chain[index];
    const bool last = index + 1 == chain.size();
    const std::string bare_model = llm::provider::bare_model_id(model);
    Attempt attempt(*in.state.output_regex, bare_model);
    const std::string message_id = ulid_string(attempt.id);
    std::optional<std::string> shown_model;
    if (in.display_override) {
      shown_model = in.display_override->display(bare_model);
    }
    std::optional<std::string> continued;
    if (continues_from) {
      continued = ulid_string(*continues_from);
    }
    sink(ProtocolFrame::Meta{
        .message_id = message_id,
        .action_type = FrameActionType::Reply,
        .model = std::move(shown_model),
        .continues_from = std::move(continued),
    });
    attempt.started = Clock::now();
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await run_attempt(in, sink, task, model, attempt, failures);
    attempt.emit(sink, attempt.scrubber.finish());

    if (llm::byte_bpe::looks_byte_garbled(attempt.acc)) {
      log::error(kTarget,
                 std::format("stream: byte-BPE garbled completion (issue #84) model={}", model));
      attempt.acc = llm::byte_bpe::repair_byte_bpe(attempt.acc);
      // A text cut short is not worth keeping, repaired or not.
      if (!attempt.truncated) {
        last_complete_garble = attempt.acc;
      }
      attempt.truncated = true;
      attempt.outcome = "garbled";
    }
    log_attempt(attempt, model, index);

    // An empty reply with models left is given up on; on the last one it is a silence.
    const bool empty_ghost = attempt.empty_completion && last && !promises_image;
    if (attempt.empty_completion && !last) {
      attempt.truncated = true;
    }
    const bool truncated = attempt.truncated;
    Served served;
    if (truncated) {
      served.content = attempt.acc;
    } else {
      served = serve(in.state, bare_model, attempt.acc, promises_image);
    }
    const bool filtered = served.audit.has_value();

    std::optional<core::Value> usage;
    if (attempt.usage) {
      usage = core::Value(core::Json(*attempt.usage));
    }
    // The generation's own row first: the assistant row references it.
    const std::optional<std::string> generation_id =
        co_await record_generation(in.state.pool, GenerationRecord{
                                                      .task = task,
                                                      .session_id = in.session_id,
                                                      .generation_id = attempt.generation_id,
                                                      .model = model,
                                                      .served_model = attempt.served_model,
                                                      .usage = usage,
                                                  });
    // Only the row that ends the turn carries what failed on the way.
    const SplitFailures split = truncated ? SplitFailures{} : split_failures(failures);
    core::Value metadata = build_metadata(in);
    if (empty_ghost || served.regex_ghost) {
      metadata["fallback_reason"] = empty_ghost ? "empty_completion" : "regex_strip";
    }
    co_await persist(in,
                     chat::AssistantInsert{
                         .id = attempt.id,
                         .content = served.content,
                         .assistant_action_type = "reply",
                         .continues_from_message_id = continues_from,
                         .truncated = truncated,
                         .generation_id = generation_id,
                         .filter_audit = std::move(served.audit),
                         .metadata = std::move(metadata),
                         .llm_attempts = column_of(split.llm_attempts),
                         .gateway_errors = column_of(split.gateway_errors),
                         .speaker_session_id = std::nullopt,
                     },
                     "assistant");
    sink(ProtocolFrame::Done{
        .message_id = message_id,
        .truncated = truncated,
        .usage = filter_usage_keys(std::move(usage), in.state.config->openrouter_usage_hidden_keys),
        .generation_id = generation_id,
        .ghost_fallback = empty_ghost || served.regex_ghost,
    });

    if (!truncated) {
      BurstOutcome out;
      out.produced.push_back({
          .message_id = attempt.id,
          .full_text = std::move(served.content),
          .action = in.plan_action,
      });
      out.filtered = filtered;
      out.retries_chat = static_cast<std::uint32_t>(index);
      out.ghost_fallback = empty_ghost || served.regex_ghost;
      out.failures = std::move(failures);
      co_return out;
    }
    continues_from = attempt.id;
  }

  // A chain that served nothing has tried a model.
  // NOLINTBEGIN(bugprone-unchecked-optional-access)
  if (last_complete_garble) {
    co_return co_await replace_failed(in, sink, std::move(*last_complete_garble), "garble_repaired",
                                      "garble-repaired replacement", *continues_from, task,
                                      chain.size(), std::move(failures));
  }
  std::optional<std::string> phrase = co_await fallback_phrase(in);
  if (phrase) {
    co_return co_await replace_failed(in, sink, std::move(*phrase), "stream_failure",
                                      "pseudo-ghost", *continues_from, task, chain.size(),
                                      std::move(failures));
  }
  // NOLINTEND(bugprone-unchecked-optional-access)
  sink(chain_failed(failures));
  co_return std::nullopt;
}

} // namespace eros::server::pipeline
