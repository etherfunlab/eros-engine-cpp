// SPDX-License-Identifier: MIT
// `byok.*` transport: the audit slug, the address guard, and requests through the client every
// BYOK hop posts through. The shapes are described in `tools/llm-golden/src/ops/byok.rs`.

#include "eros/llm/byok.hpp"

#include "http_proxy.hpp"
#include "support/golden_runner.hpp"
#include "support/reqwest_case.hpp"

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <stdexcept>
#include <string>

namespace eros::llm::testing {

namespace {

using core::Value;

// `build_http(input.allow_private_network)`, built when called.
std::function<http::Client()> client(const Value& input) {
  return
      [allow = input.at("allow_private_network").get<bool>()] { return byok::build_http(allow); };
}

OpTable byok_ops() {
  OpTable ops;
  ops["byok.audit_slug"] = [](const Value& input, CaseContext&) {
    return ok(byok::audit_slug(input.get<std::string>()));
  };
  ops["byok.address_allowed"] = [](const Value& input, CaseContext&) {
    const auto ip = http::detail::parse_ip_addr(input.get<std::string>());
    if (!ip) {
      throw std::runtime_error("not an IP address");
    }
    return ok(byok::address_allowed(*ip));
  };
  ops["byok.build_http"] = [](const Value& input, CaseContext&) {
    return reqwest_outcome(send_case_request(input, client(input)));
  };
  ops["byok.build_http.refusal"] = [](const Value& input, CaseContext&) {
    const auto answer = send_case_request(input, client(input));
    if (answer) {
      throw std::runtime_error("the request must fail");
    }
    const http::HttpError& refusal = answer.error();
    return ok(Value::object({
        {"kind", kind_name(refusal.kind)},
        {"text", http::to_string(refusal)},
        {"guard", refusal.source.value_or("").contains("destination address not allowed")},
    }));
  };
  return ops;
}

} // namespace

TEST_CASE("golden::byok") { run_area("byok", byok_ops()); }

} // namespace eros::llm::testing
