// SPDX-License-Identifier: MIT
#include "pipeline/world_call.hpp"

#include "app_state.hpp"
#include "pipeline/signals.hpp"

#include "eros/llm/error.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace eros::server::pipeline::world {

boost::asio::awaitable<std::expected<std::string, std::string>>
complete(AppState state, llm::openrouter::ChatRequest request) {
  const std::string task = request.task.value_or("");
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto response = co_await state.openrouter->execute(std::move(request));
  if (!response) {
    co_return std::unexpected(
        std::format("{} LLM call failed: {}", task, to_string(response.error())));
  }
  GenerationRecord generation{
      .task = task,
      .session_id = std::nullopt,
      .generation_id = response->generation_id,
      .model = response->model,
      .served_model = response->model,
      .usage = response->usage,
  };
  co_await record_generation(state.pool, std::move(generation));
  co_return std::move(response->reply);
}

} // namespace eros::server::pipeline::world
