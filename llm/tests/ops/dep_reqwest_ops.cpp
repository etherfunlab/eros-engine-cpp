// SPDX-License-Identifier: MIT
// `dep.reqwest.send`: one request through the HTTP client, built as upstream builds its reqwest
// clients (connect timeout 5 s, pool idle timeout 300 s, reqwest's defaults otherwise: proxies from
// the environment, at most ten redirects), and the reply read with `text()`. The shapes are
// described in `tools/llm-golden/src/ops/dep_reqwest.rs`. The areas `dep_reqwest` (the transport)
// and `dep_reqwest_policy` (proxies and redirects) run it.

#include "eros/llm/http_client.hpp"

#include "support/golden_runner.hpp"
#include "support/reqwest_case.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>

namespace eros::llm::testing {

namespace {

using core::Value;

OpTable dep_reqwest_ops() {
  OpTable ops;
  ops["dep.reqwest.send"] = [](const Value& input, CaseContext&) {
    rewrite_env(input);
    return reqwest_outcome(send_case_request(input, [] {
      http::ClientOptions options;
      options.connect_timeout = std::chrono::seconds(5);
      options.pool_idle_timeout = std::chrono::seconds(300);
      return http::Client{options};
    }));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_reqwest") { run_area("dep_reqwest", dep_reqwest_ops()); }

TEST_CASE("golden::dep_reqwest_policy") { run_area("dep_reqwest_policy", dep_reqwest_ops()); }

} // namespace eros::llm::testing
