// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `AppState`, built once at boot by `run_server` as upstream's `build_state` builds it.
// Copies share everything. Logging is process-wide (`log.hpp`), as tracing's subscriber is.

#include "auth/jwt.hpp"
#include "config/env.hpp"

#include "eros/core/uuid.hpp"
#include "eros/llm/embedding.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/store/pool.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace eros::server {

namespace byok {
class ByokRuntime;
} // namespace byok

namespace pipeline {
class Notify;
} // namespace pipeline

class StreamSlots;

// `StreamSlotGuard`: one held stream slot, given back when the guard is destroyed. It keeps the
// slots alive, so it may outlive the request that took it.
class StreamSlotGuard {
public:
  StreamSlotGuard(std::shared_ptr<StreamSlots> slots, core::Uuid user_id)
      : slots_(std::move(slots)), user_id_(user_id) {}
  StreamSlotGuard(const StreamSlotGuard&) = delete;
  StreamSlotGuard& operator=(const StreamSlotGuard&) = delete;
  StreamSlotGuard(StreamSlotGuard&& other) noexcept = default;
  StreamSlotGuard& operator=(StreamSlotGuard&& other) noexcept;
  ~StreamSlotGuard();

private:
  void release();

  std::shared_ptr<StreamSlots> slots_;
  core::Uuid user_id_;
};

// `StreamSlots`: the per-user count of streams in flight, behind one mutex.
class StreamSlots : public std::enable_shared_from_this<StreamSlots> {
public:
  // `try_acquire`: a guard while `user_id` holds fewer than `cap` slots, else none.
  std::optional<StreamSlotGuard> try_acquire(core::Uuid user_id, std::uint32_t cap);

private:
  friend class StreamSlotGuard;
  void release(core::Uuid user_id);

  std::mutex mutex_;
  std::map<core::Uuid, std::uint32_t> counts_;
};

struct AppState {
  std::shared_ptr<const config::Env> config;
  store::Pool pool;
  // Upstream's `auth`: the bearer-token verifier `require_auth` uses.
  std::shared_ptr<const auth::Verifier> auth;
  // Upstream's `openrouter`: the platform chat client.
  std::shared_ptr<const llm::openrouter::OpenRouterClient> openrouter;
  std::shared_ptr<const llm::embedding::EmbeddingRouter> embed;
  std::shared_ptr<const llm::model_config::ModelConfig> model_config;
  // `[tasks.chat_companion].output_regex`, compiled at boot.
  std::shared_ptr<const std::vector<llm::model_config::CompiledRegexRule>> output_regex;
  std::shared_ptr<StreamSlots> stream_slots;
  // Upstream's `byok`: the client of the users' own providers, and their round-robin cursors.
  std::shared_ptr<byok::ByokRuntime> byok;
  // Wakes the chat-queue worker: a turn was queued, or one is over that kept its session waiting.
  std::shared_ptr<pipeline::Notify> chat_queue_notify;
  // Whether `[tasks.world_director]` and `[tasks.world_stories_director]` resolve.
  bool world_configured = false;
  bool stories_configured = false;
};

} // namespace eros::server
