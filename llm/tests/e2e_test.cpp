// SPDX-License-Identifier: MIT
// End to end: a client of the library against the fake provider, its default answers read back.

#include "eros/llm/embedding.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/voyage.hpp"

#include "support/embedding_case.hpp"
#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using eros::core::Value;
using eros::llm::LlmError;
using eros::llm::embedding::EmbedHttpClient;
using eros::llm::openrouter::ChatMessage;
using eros::llm::openrouter::ChatRequest;
using eros::llm::openrouter::DeltaChunk;
using eros::llm::openrouter::OpenRouterClient;
using eros::llm::testing::EnvGuard;
using eros::llm::testing::FakeProvider;
using eros::llm::testing::run_embedding;
using eros::llm::voyage::EMBEDDING_DIM;
using eros::llm::voyage::VoyageClient;

double length_of(const std::vector<float>& vector) {
  double squares = 0.0;
  for (const float x : vector) {
    squares += static_cast<double>(x) * static_cast<double>(x);
  }
  return std::sqrt(squares);
}

// Every chunk of a streamed chat, read to its end; the first error ends the read.
boost::asio::awaitable<std::expected<std::vector<DeltaChunk>, LlmError>>
streamed(OpenRouterClient client, ChatRequest request) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto stream = co_await client.execute_stream(std::move(request));
  if (!stream) {
    co_return std::unexpected(std::move(stream.error()));
  }
  std::vector<DeltaChunk> chunks;
  while (true) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
    auto item = co_await stream->next();
    if (!item) {
      co_return chunks;
    }
    if (!*item) {
      co_return std::unexpected(std::move(item->error()));
    }
    chunks.push_back(std::move(**item));
  }
}

} // namespace

TEST_CASE("e2e::an embedding request against the fake provider") {
  const EnvGuard clean({});
  const FakeProvider fake(Value::parse(R"({"rules": []})"));
  const std::string url = fake.base_url() + "/v1/embeddings";
  boost::asio::io_context io;

  // The Voyage shape: a query, answered by the default embeddings.
  const VoyageClient voyage = VoyageClient::with_base_url("test-key", url);
  const auto query = run_embedding(io, voyage.embed_query("hello"));
  REQUIRE(query.has_value());
  CHECK(query->size() == EMBEDDING_DIM);
  CHECK_THAT(length_of(*query), Catch::Matchers::WithinAbs(1.0, 1e-5));

  // The OpenAI-compatible shape, over the same fake.
  eros::llm::http::HeaderMap headers;
  headers.append("x-team", "companion");
  const EmbedHttpClient compatible{url, "test-key", headers, "openai/text-embedding-3-small"};
  const auto batch = run_embedding(io, compatible.embed_batch({"hello", "world"}));
  REQUIRE(batch.has_value());
  REQUIRE(batch->size() == 2);
  for (const std::vector<float>& vector : *batch) {
    CHECK(vector.size() == EMBEDDING_DIM);
    CHECK_THAT(length_of(vector), Catch::Matchers::WithinAbs(1.0, 1e-5));
  }
  CHECK((*batch)[0] != (*batch)[1]);
  // The same text embeds to the same vector on both shapes' wires.
  CHECK((*batch)[0] == *query);

  // The fake recorded both requests.
  const auto requests = fake.requests();
  REQUIRE(requests.size() == 2);
  CHECK(requests[0].at("method") == "POST");
  CHECK(requests[0].at("path") == "/v1/embeddings");
  CHECK(requests[0].at("headers").at("authorization") == "Bearer test-key");
  CHECK(requests[0].at("headers").at("content-type") == "application/json");
  CHECK(requests[0].at("body").at("input") == Value::array({"hello"}));
  CHECK(requests[0].at("body").at("input_type") == "query");
  CHECK(requests[0].at("body").at("output_dimension") == EMBEDDING_DIM);
  CHECK(requests[1].at("headers").at("x-team") == "companion");
  CHECK(requests[1].at("body").at("input") == Value::array({"hello", "world"}));
  CHECK(requests[1].at("body").at("dimensions") == EMBEDDING_DIM);
}

TEST_CASE("e2e::a streamed chat against the fake provider") {
  const EnvGuard clean({});
  const FakeProvider fake(Value::parse(R"({"rules": []})"));
  boost::asio::io_context io;
  const auto client =
      OpenRouterClient::with_base_url("test-key", fake.base_url() + "/api/v1/chat/completions");
  ChatRequest request;
  request.model = "x-ai/grok-4-fast";
  request.messages.push_back(ChatMessage{.role = "user", .content = "tell me a long story please"});
  request.max_tokens = 64;
  const auto chunks = run_embedding(io, streamed(client, std::move(request)));
  REQUIRE(chunks.has_value());
  REQUIRE(chunks->size() >= 3);

  // The default stream: the header's generation id first, the reply in pieces, and a closing
  // frame with the finish reason and the usage.
  const auto& head = chunks->front();
  REQUIRE(head.generation_id.has_value());
  CHECK(head.generation_id.value_or("").starts_with("fake-gen-"));
  CHECK_FALSE(head.content.has_value());
  std::string reply;
  std::optional<eros::llm::openrouter::UsageBlock> usage;
  std::optional<std::string> finish_reason;
  for (const DeltaChunk& chunk : *chunks) {
    reply += chunk.content.value_or("");
    if (chunk.usage) {
      usage = chunk.usage;
    }
    if (chunk.finish_reason) {
      finish_reason = chunk.finish_reason;
    }
    // Every body frame carries the id the header announced.
    if (chunk.generation_id) {
      CHECK(chunk.generation_id == head.generation_id);
    }
  }
  CHECK(reply == "echo: tell me a long story please");
  CHECK(finish_reason == std::optional<std::string>{"stop"});
  REQUIRE(usage.has_value());
  const auto counts = usage.value_or(eros::llm::openrouter::UsageBlock{});
  CHECK(counts.completion_tokens == reply.size());
  CHECK(counts.total_tokens == counts.prompt_tokens + counts.completion_tokens);
  CHECK(chunks->at(1).model == std::optional<std::string>{"x-ai/grok-4-fast"});

  // The fake recorded the streamed request.
  const auto requests = fake.requests();
  REQUIRE(requests.size() == 1);
  CHECK(requests[0].at("path") == "/api/v1/chat/completions");
  CHECK(requests[0].at("headers").at("accept") == "text/event-stream");
  CHECK(requests[0].at("headers").at("authorization") == "Bearer test-key");
  CHECK(requests[0].at("body").at("stream") == true);
  CHECK(requests[0].at("body").at("model") == "x-ai/grok-4-fast");
}
