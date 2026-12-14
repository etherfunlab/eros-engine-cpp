// SPDX-License-Identifier: MIT
#pragma once

// What the `voyage` and `embedding` golden ops share: running a client's coroutine to its end, and
// answering a vector, a batch or an `LlmError` as `tools/llm-golden/src/ops/voyage.rs` does.

#include "eros/core/json.hpp"
#include "eros/llm/error.hpp"

#include "support/golden_runner.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <chrono>
#include <expected>
#include <future>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace eros::llm::testing {

// `task` run to its end on `io`. The clients the task uses are built after `io` and destroyed
// before it: a connection pool must not outlive the context that opened its connections.
// `io` may have run before: a context whose work ran out is stopped, and `run()` on it returns at
// once until `restart()`. A task still unfinished when `run()` returns throws instead of waiting
// forever.
template <class T>
std::expected<T, LlmError> run_embedding(boost::asio::io_context& io,
                                         boost::asio::awaitable<std::expected<T, LlmError>> task) {
  auto answer = boost::asio::co_spawn(io, std::move(task), boost::asio::use_future);
  io.restart();
  io.run();
  if (answer.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
    throw std::logic_error("run_embedding: io_context::run() returned before the task finished");
  }
  return answer.get();
}

// `{"len", "head": [the first three, exact doubles], "last", "sum"}`; `sum` adds the elements as
// doubles, in order, from +0.0.
core::Value vector_golden(std::span<const float> vector);

// The list of `vector_golden`s.
core::Value vectors_golden(const std::vector<std::vector<float>>& vectors);

// The `texts` of a case input.
std::vector<std::string> texts_of(const core::Value& input);

// The outcome of an embedding call: its vector, or the error with its variant name and text.
OpResult embedding_outcome(const std::expected<std::vector<float>, LlmError>& answer);
OpResult embedding_outcome(const std::expected<std::vector<std::vector<float>>, LlmError>& answer);

} // namespace eros::llm::testing
