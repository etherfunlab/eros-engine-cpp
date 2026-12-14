// SPDX-License-Identifier: MIT
// End to end: a client of the library against the fake provider, its default answers read back.

#include "eros/llm/embedding.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/voyage.hpp"

#include "support/embedding_case.hpp"
#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/io_context.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <cstddef>
#include <vector>

namespace {

using eros::core::Value;
using eros::llm::embedding::EmbedHttpClient;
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
