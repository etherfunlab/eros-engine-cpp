// SPDX-License-Identifier: MIT
// `openrouter.OpenRouterClient::execute_stream*`: the client's streaming calls over a fake
// provider, for the areas `openrouter_stream` and `openrouter_stream_slow`. The input and answer
// shapes are described in `tools/llm-golden/src/ops/openrouter_stream.rs`; a `panic` item is the
// `std::logic_error` the stream throws where upstream's panics.

#include "eros/core/json.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"

#include "support/golden_runner.hpp"
#include "support/llm_error_recipe.hpp"
#include "support/openrouter_case.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::testing {

namespace {

using core::Value;

Value optional_text(const std::optional<std::string>& text) {
  return text ? Value(*text) : Value(nullptr);
}

Value error_json(const LlmError& error) {
  return Value::object({{"kind", llm_error_kind(error)}, {"text", to_string(error)}});
}

Value chunk_json(const openrouter::DeltaChunk& chunk) {
  Value usage(nullptr);
  if (chunk.usage) {
    const core::Json written = *chunk.usage;
    usage = Value(written);
  }
  return Value::object({
      {"content", optional_text(chunk.content)},
      {"reasoning", optional_text(chunk.reasoning)},
      {"finish_reason", optional_text(chunk.finish_reason)},
      {"usage", std::move(usage)},
      {"generation_id", optional_text(chunk.generation_id)},
      {"model", optional_text(chunk.model)},
  });
}

// One call: the stream opened, read to its end or to `limit` items, and dropped while the
// context still runs, so that the read it may leave in flight is cancelled.
boost::asio::awaitable<Value> stream_call(openrouter::OpenRouterClient client, bool streaming_as,
                                          openrouter::ChatRequest request, std::string model,
                                          std::optional<std::uint64_t> limit) {
  std::expected<openrouter::DeltaStream, LlmError> opened =
      std::unexpected(LlmError{LlmError::Config{}});
  if (streaming_as) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    opened = co_await client.execute_stream_as(std::move(request), std::move(model));
  } else {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    opened = co_await client.execute_stream(std::move(request));
  }
  if (!opened) {
    co_return Value::object({{"Err", error_json(opened.error())}});
  }
  Value items = Value::array();
  try {
    while (!limit || items.size() < *limit) {
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
      auto item = co_await opened->next();
      if (!item) {
        break;
      }
      if (*item) {
        items.push_back(Value::object({{"Ok", chunk_json(**item)}}));
      } else {
        items.push_back(Value::object({{"Err", error_json(item->error())}}));
      }
    }
  } catch (const std::logic_error& e) {
    items.push_back(Value::object({{"panic", e.what()}}));
  }
  co_return Value::object({{"Ok", std::move(items)}});
}

Value call(boost::asio::io_context& io, const openrouter::OpenRouterClient& client,
           const std::string& method, const Value& input) {
  if (method != "execute_stream" && method != "execute_stream_as") {
    throw std::invalid_argument("no method " + method);
  }
  std::optional<std::uint64_t> limit;
  if (input.contains("items")) {
    limit = input.at("items").get<std::uint64_t>();
  }
  std::string model;
  if (input.contains("model") && input.at("model").is_string()) {
    model = input.at("model").get<std::string>();
  }
  auto answer =
      boost::asio::co_spawn(io,
                            stream_call(client, method == "execute_stream_as",
                                        chat_request(input.at("request")), std::move(model), limit),
                            boost::asio::use_future);
  io.restart();
  io.run();
  return answer.get();
}

// `byok-` and 32 lower-case hex digits.
bool is_minted(std::string_view id) {
  constexpr std::string_view PREFIX = "byok-";
  if (!id.starts_with(PREFIX) || id.size() != PREFIX.size() + 32) {
    return false;
  }
  return std::ranges::all_of(id.substr(PREFIX.size()), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

OpResult single(const Value& input, const std::string& method) {
  // The pools of the client are destroyed before the context that opened their connections.
  boost::asio::io_context io;
  const auto client = client_of(input.at("client"));
  return ok(call(io, client, method, input));
}

OpResult stream_calls(const Value& input) {
  boost::asio::io_context io;
  const auto client = client_of(input.at("client"));
  Value answers = Value::array();
  for (const Value& entry : input.at("calls")) {
    answers.push_back(call(io, client, entry.at("method").get<std::string>(), entry));
  }
  if (!input.contains("mask_minted") || !input.at("mask_minted").get<bool>()) {
    return ok(std::move(answers));
  }
  std::set<std::string> minted;
  for (Value& answer : answers) {
    if (!answer.contains("Ok")) {
      continue;
    }
    for (Value& item : answer.at("Ok")) {
      if (!item.contains("Ok")) {
        continue;
      }
      Value& id = item.at("Ok").at("generation_id");
      if (id.is_string() && is_minted(id.get<std::string>())) {
        minted.insert(id.get<std::string>());
        id = "byok-<minted>";
      }
    }
  }
  return ok(Value::object({{"calls", std::move(answers)}, {"minted", minted.size()}}));
}

OpTable openrouter_stream_ops() {
  OpTable ops;
  ops["openrouter.OpenRouterClient::execute_stream"] = [](const Value& input, CaseContext&) {
    return single(input, "execute_stream");
  };
  ops["openrouter.OpenRouterClient::execute_stream_as"] = [](const Value& input, CaseContext&) {
    return single(input, "execute_stream_as");
  };
  ops["openrouter.OpenRouterClient::stream_calls"] = [](const Value& input, CaseContext&) {
    return stream_calls(input);
  };
  return ops;
}

} // namespace

TEST_CASE("golden::openrouter_stream") { run_area("openrouter_stream", openrouter_stream_ops()); }

// Runs at the real 45 s idle bound: labelled `slow`, which local runs leave out with
// `ctest -LE slow`.
TEST_CASE("golden::openrouter_stream_slow", "[slow]") {
  run_area("openrouter_stream_slow", openrouter_stream_ops());
}

} // namespace eros::llm::testing
