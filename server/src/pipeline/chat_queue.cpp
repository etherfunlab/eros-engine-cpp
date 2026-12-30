// SPDX-License-Identifier: MIT
#include "pipeline/chat_queue.hpp"

#include "app_state.hpp"
#include "config/env.hpp"
#include "error.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/interval.hpp"
#include "pipeline/notify.hpp"
#include "pipeline/semaphore.hpp"
#include "pipeline/stream.hpp"
#include "prompt/holiday.hpp"
#include "rng.hpp"
#include "routes/companion.hpp"
#include "routes/companion_async.hpp"
#include "routes/companion_stream.hpp"
#include "task.hpp"
#include "timeout.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/chat_queue.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/system/system_error.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline::chat_queue {

namespace asio = boost::asio;

namespace {

constexpr std::string_view TARGET = "eros_engine_cpp::pipeline::chat_queue";
// The `system_error` row a session gets for a turn that failed.
constexpr const char* FAILURE_NOTICE = "AI 回复失败，请稍后再试";

// Whether the message has a stored reply, or was met with silence.
asio::awaitable<std::expected<bool, store::Error>> turn_already_served(store::Pool pool,
                                                                       core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await store::query_scalar<bool>(
      "SELECT EXISTS (SELECT 1 FROM engine.chat_messages "
      "WHERE user_message_id = $1 AND role = 'assistant') "
      "OR COALESCE((SELECT ghost_decision FROM engine.chat_messages WHERE id = $1), false)")
      .bind(user_message_id)
      .fetch_one(**connection);
}

// The driving message, its session's instance and channel, and whether that instance is a BYOC one.
using TurnRow = std::tuple<std::string, std::optional<core::Uuid>, std::string, bool>;

asio::awaitable<std::expected<std::optional<TurnRow>, store::Error>>
load_turn(store::Pool pool, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await store::query_as<TurnRow>(
      "SELECT m.content, s.instance_id, s.channel, COALESCE(pi.byoc_key IS NOT NULL, false) "
      "FROM engine.chat_messages m JOIN engine.chat_sessions s ON s.id = m.session_id "
      "LEFT JOIN engine.persona_instances pi ON pi.id = s.instance_id "
      "WHERE m.id = $1")
      .bind(user_message_id)
      .fetch_optional(**connection);
}

// The turn's params, the defaults for a row without any. So has a row whose params cannot be read,
// after a warning: an action or a picture it asked for is then lost.
routes::QueuedTurnParams params_of(const ClaimedTurn& turn) {
  if (!turn.params) {
    return {};
  }
  auto params = core::json::read_content(core::json::value_text(*turn.params),
                                         routes::read_queued_turn_params);
  if (!params) {
    log::warn(TARGET, std::format("chat-queue: unreadable params blob, driving as a plain turn: {} "
                                  "queue_id={}",
                                  params.error(), turn.queue_id.to_string()));
    return {};
  }
  return std::move(*params);
}

TurnOutcome failed(std::string why) { return {.failure = std::move(why)}; }

TurnOutcome unservable(std::string why) { return {.failure = std::move(why), .unservable = true}; }

// `drive_turn`: the claimed turn rebuilt from its rows and run to its end. Its history is the
// newest there is, so a turn older than the last message sees everything after it.
asio::awaitable<TurnOutcome> drive_turn(AppState state, ClaimedTurn turn, Rng* rng) {
  // The turn itself does not ask whether its message is answered already, as it is when the process
  // ended, or the row could not be written, between the reply and `mark_done`.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto answered = co_await turn_already_served(state.pool, turn.user_message_id);
  if (!answered) {
    co_return failed("replay guard failed: " + store::to_string(answered.error()));
  }
  if (*answered) {
    log::info(TARGET, std::format("chat-queue: turn already answered — skipping re-drive "
                                  "queue_id={} user_message_id={}",
                                  turn.queue_id.to_string(), turn.user_message_id.to_string()));
    co_return TurnOutcome{};
  }

  auto row = co_await load_turn(state.pool, turn.user_message_id);
  if (!row) {
    co_return failed("turn load failed: " + store::to_string(row.error()));
  }
  if (!*row) {
    co_return failed("user message or instance_id missing");
  }
  auto& [content, instance_id, channel, byoc] = **row;
  // A group turn has one attempt, its request's, and is no 1:1 turn.
  if (channel == "group") {
    co_return unservable("group_turn_not_redriven");
  }
  // A BYOC turn's card was only ever in the memory of the drive that ended.
  if (byoc) {
    co_return unservable("byoc_unavailable");
  }
  if (!instance_id) {
    co_return failed("user message or instance_id missing");
  }

  routes::QueuedTurnParams params = params_of(turn);
  // As was a BYOK turn's configuration, whose key is stored nowhere.
  if (params.byok && !params.byok->fallback_to_platform) {
    co_return unservable("byok_unavailable");
  }
  auto quote =
      co_await routes::resolve_quote(state.pool, turn.session_id, params.reply_to_message_id);
  if (!quote) {
    co_return failed("quote resolve failed: " + to_string(quote.error()));
  }
  // What the route validated reads the same here; a row it did not write loses what is not valid.
  std::optional<core::UserAction> action;
  if (params.action) {
    if (auto valid = params.action->to_core()) {
      action = std::move(*valid);
    }
  }
  PersistedUserMessage message{
      .user_message_id = turn.user_message_id,
      .session_id = turn.session_id,
      .user_id = turn.user_id,
      .instance_id = *instance_id,
      .content = std::move(content),
      .prompt_traits = routes::validate_prompt_traits(
                           params.prompt_traits.value_or(std::vector<routes::PromptTraitDto>{}))
                           .value_or(std::vector<core::PromptTrait>{}),
      .audit = routes::validate_llm_audit(std::move(params.audit)).value_or(std::nullopt),
      .tier = std::move(params.tier),
      .memory_scope = params.memory_scope.value_or(core::MemoryScope_default()),
      .affinity_scope =
          params.affinity_scope ? params.affinity_scope->resolve() : core::AffinityScope(),
      .quote = std::move(*quote),
      .action = std::move(action),
      .fkk = params.action && params.action->fkk_set(),
      .outfit = std::move(params.outfit),
      .image_url = std::move(params.image_url),
      .image = std::move(params.image),
      .user_locale = holiday::UserLocale::resolve(params.user_timezone, params.user_country,
                                                  params.user_region),
      .user_gender = params.user_gender,
  };
  auto persona = co_await store::repo::persona::load_companion(state.pool, *instance_id);
  if (!persona || !*persona) {
    co_return failed("persona instance not found");
  }
  co_return co_await drive_to_exhaustion(
      state, TurnInputs{.message = std::move(message), .persona = std::move(**persona)},
      [](const ProtocolFrame&) {}, rng);
}

// `process_turn`: one claimed turn, driven within `CHAT_QUEUE_GENERATION_TIMEOUT_SECS` and
// settled. One that throws ends here, its row still `claimed` until it is reaped.
asio::awaitable<void> process_turn(AppState state, ClaimedTurn turn, Semaphore::Permit permit) {
  ThreadRng rng;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto outcome = co_await timeout<TurnOutcome>(state.config->chat_queue.generation_timeout,
                                               drive_turn(state, turn, &rng));
  if (!outcome) {
    outcome = failed("generation timeout");
  }
  co_await settle_turn(state, std::move(turn), std::move(*outcome), SettleMode::Ladder);
  // The pass this wakes may need the permit, so it goes back first.
  permit = Semaphore::Permit();
  state.chat_queue_notify->notify_one();
}

} // namespace

asio::awaitable<TurnOutcome> drive_to_exhaustion(AppState state, TurnInputs in, FrameSink tap,
                                                 Rng* rng) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto cancellation = co_await asio::this_coro::cancellation_state;
  bool done = false;
  std::optional<std::string> last_error;
  // A store call cut short by a cancellation comes back as an ordinary error, which most of the
  // turn only logs. The turn must not go on from there, so its next frame ends it.
  FrameSink tally = [&cancellation, &done, &last_error, &tap](ProtocolFrame frame) {
    if (cancellation.cancelled() != asio::cancellation_type::none) {
      throw boost::system::system_error(asio::error::operation_aborted);
    }
    if (std::holds_alternative<ProtocolFrame::Done>(frame.value)) {
      done = true;
    } else if (const auto* error = std::get_if<ProtocolFrame::Error>(&frame.value)) {
      last_error = error->message;
    }
    tap(std::move(frame));
  };
  co_await run_stream_with(std::move(state), std::move(in), std::move(tally), rng);
  co_return done ? TurnOutcome{} : TurnOutcome{.failure = std::move(last_error)};
}

asio::awaitable<void> settle_turn(AppState state, ClaimedTurn turn, TurnOutcome outcome,
                                  SettleMode mode) {
  namespace queue = store::repo::chat_queue;
  std::expected<void, store::Error> settled;
  if (!outcome.failure) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    settled = co_await queue::mark_done(state.pool, turn.queue_id);
  } else if (!outcome.unservable && mode == SettleMode::Ladder &&
             turn.attempts < state.config->chat_queue.max_attempts) {
    settled = co_await queue::release(state.pool, turn.queue_id, std::move(*outcome.failure));
  } else {
    // A turn can fail, by its timeout above all, after its reply was stored.
    bool answered = false;
    if (!outcome.unservable) {
      const auto served = co_await turn_already_served(state.pool, turn.user_message_id);
      answered = served.value_or(false);
    }
    if (answered) {
      settled = co_await queue::mark_done(state.pool, turn.queue_id);
    } else {
      settled = co_await queue::mark_failed_with_notice(
          state.pool, turn.queue_id, std::move(*outcome.failure), FAILURE_NOTICE);
    }
  }
  if (!settled) {
    log::warn(TARGET, std::format("chat-queue: ladder update failed: {} queue_id={}",
                                  store::to_string(settled.error()), turn.queue_id.to_string()));
  }
}

asio::awaitable<std::expected<std::size_t, store::Error>> drain_once(AppState state,
                                                                     Semaphore permits) {
  namespace queue = store::repo::chat_queue;
  const config::ChatQueueConfig& cfg = state.config->chat_queue;
  // Before the claims, since a stale one keeps its session from being claimed at all. A turn may
  // rightly hold its claim for as long as it may generate, so a claim is stale only
  // `CHAT_QUEUE_CLAIM_STALE_SECS` past that.
  const std::chrono::duration<double> generation = cfg.generation_timeout;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto reaped = co_await queue::reap_stale(state.pool, generation + cfg.claim_stale,
                                                 cfg.max_attempts, FAILURE_NOTICE);
  if (!reaped) {
    co_return std::unexpected(reaped.error());
  }
  for (const queue::ReapedTurn& turn : *reaped) {
    log::warn(TARGET, std::format("chat-queue: stale exhausted claim reaped to failed queue_id={} "
                                  "session_id={}",
                                  turn.queue_id.to_string(), turn.session_id.to_string()));
  }
  const auto executor = co_await asio::this_coro::executor;
  std::size_t claimed = 0;
  while (auto permit = permits.try_acquire()) {
    auto turn = co_await queue::claim_next(state.pool);
    if (!turn) {
      co_return std::unexpected(std::move(turn.error()));
    }
    if (!*turn) {
      break;
    }
    spawn(executor, process_turn(state, std::move(**turn), std::move(*permit)));
    ++claimed;
  }
  co_return claimed;
}

asio::awaitable<void> worker(AppState state) {
  // NOLINTNEXTLINE(google-build-using-namespace)
  using namespace asio::experimental::awaitable_operators;
  const config::ChatQueueConfig& cfg = state.config->chat_queue;
  log::info(TARGET,
            std::format("chat-queue worker starting cfg=ChatQueueConfig {{ disabled: {}, tick: "
                        "{}s, concurrency: {}, claim_stale: {}s, max_attempts: {}, pending_cap: "
                        "{}, generation_timeout: {}s }}",
                        cfg.disabled, cfg.tick.count(), cfg.concurrency, cfg.claim_stale.count(),
                        cfg.max_attempts, cfg.pending_cap, cfg.generation_timeout.count()));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  const Semaphore permits(executor, cfg.concurrency);
  Interval interval(executor, cfg.tick);
  while (true) {
    co_await (interval.tick() || state.chat_queue_notify->notified());
    const auto drained = co_await drain_once(state, permits);
    if (!drained) {
      log::warn(TARGET, "chat-queue drain failed: " + store::to_string(drained.error()));
    }
  }
}

} // namespace eros::server::pipeline::chat_queue
