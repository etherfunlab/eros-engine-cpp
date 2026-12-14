// SPDX-License-Identifier: MIT
// `openrouter.OpenRouterClient::*`: the client's non-streaming calls over a fake provider. The
// input and answer shapes are described in `tools/llm-golden/src/ops/openrouter_execute.rs`.

#include "eros/llm/openrouter.hpp"

#include "support/embedding_case.hpp"
#include "support/golden_runner.hpp"
#include "support/openrouter_case.hpp"

#include <boost/asio/io_context.hpp>

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <string>
#include <utility>

namespace eros::llm::testing {

namespace {

using core::Value;

Value answer(boost::asio::io_context& io, const openrouter::OpenRouterClient& client,
             const std::string& method, const Value& request) {
  if (method == "execute") {
    return chat_result_golden(run_embedding(io, client.execute(chat_request(request))));
  }
  if (method == "execute_vision") {
    return chat_result_golden(run_embedding(io, client.execute_vision(vision_request(request))));
  }
  throw std::invalid_argument("no method " + method);
}

OpResult single(const Value& input, const std::string& method) {
  // The pools of the client are destroyed before the context that opened their connections.
  boost::asio::io_context io;
  const auto client = client_of(input.at("client"));
  return ok(answer(io, client, method, input.at("request")));
}

OpResult calls(const Value& input) {
  boost::asio::io_context io;
  const auto client = client_of(input.at("client"));
  Value results = Value::array();
  for (const Value& call : input.at("calls")) {
    results.push_back(answer(io, client, call.at("method").get<std::string>(), call.at("request")));
  }
  return ok(std::move(results));
}

OpTable openrouter_execute_ops() {
  OpTable ops;
  ops["openrouter.OpenRouterClient::execute"] = [](const Value& input, CaseContext&) {
    return single(input, "execute");
  };
  ops["openrouter.OpenRouterClient::execute_vision"] = [](const Value& input, CaseContext&) {
    return single(input, "execute_vision");
  };
  ops["openrouter.OpenRouterClient::calls"] = [](const Value& input, CaseContext&) {
    return calls(input);
  };
  return ops;
}

} // namespace

TEST_CASE("golden::openrouter_execute") {
  run_area("openrouter_execute", openrouter_execute_ops());
}

} // namespace eros::llm::testing
