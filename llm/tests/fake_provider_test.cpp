// SPDX-License-Identifier: MIT
#include "support/fake_provider.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <boost/system/system_error.hpp>

#include <string>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;
using eros::core::Value;
using eros::llm::testing::dead_base_url;
using eros::llm::testing::FakeProvider;
using eros::llm::testing::post_json;

namespace {

Value no_rules() { return Value::parse(R"({"rules":[]})"); }

const char* const CHAT = "/v1/chat/completions";

Value chat_request(const std::string& text) {
  return Value::parse(R"({"model":"m","messages":[{"role":"user","content":")" + text + R"("}]})");
}

} // namespace

TEST_CASE("fake_provider::answers a chat request and logs it") {
  const FakeProvider provider{no_rules()};
  REQUIRE_THAT(provider.base_url(), StartsWith("http://127.0.0.1:"));

  const auto reply = post_json(provider.base_url() + CHAT, chat_request("hi"));
  REQUIRE(reply.status == 200);
  const Value body = Value::parse(reply.body);
  REQUIRE(body.at("choices").at(0).at("message").at("content") == "echo: hi");

  const std::vector<Value> requests = provider.requests();
  REQUIRE(requests.size() == 1);
  REQUIRE(requests[0].at("method") == "POST");
  REQUIRE(requests[0].at("path") == CHAT);
  REQUIRE(requests[0].at("body") == chat_request("hi"));
  REQUIRE(requests[0].at("headers").at("content-type") == "application/json");
  REQUIRE(requests[0].contains("conn"));
}

TEST_CASE("fake_provider::answers by its script") {
  const FakeProvider provider{Value::parse(R"({"rules":[{"match":{"path":"/v1/chat/completions"},
      "respond":{"status":418,"body":{"scripted":true}}}]})")};
  const auto first = post_json(provider.base_url() + CHAT, chat_request("a"));
  REQUIRE(first.status == 418);
  REQUIRE(first.body == R"({"scripted":true})");
  // The rule had one use; the next request gets the default answer.
  REQUIRE(post_json(provider.base_url() + CHAT, chat_request("b")).status == 200);
  REQUIRE(provider.requests().size() == 2);
}

TEST_CASE("fake_provider::each provider has its own port") {
  const FakeProvider first{no_rules()};
  const FakeProvider second{no_rules()};
  REQUIRE(first.port() != second.port());
  REQUIRE(first.base_url() == "http://127.0.0.1:" + std::to_string(first.port()));
}

TEST_CASE("fake_provider::the destructor stops the process") {
  std::string url;
  {
    const FakeProvider provider{no_rules()};
    url = provider.base_url() + CHAT;
    REQUIRE(post_json(url, chat_request("x")).status == 200);
  }
  REQUIRE_THROWS_AS(post_json(url, chat_request("x")), boost::system::system_error);
}

TEST_CASE("fake_provider::a dead base url refuses connections") {
  const std::string dead = dead_base_url();
  REQUIRE_THAT(dead, StartsWith("http://127.0.0.1:"));
  REQUIRE_THROWS_AS(post_json(dead + CHAT, chat_request("x")), boost::system::system_error);
}

TEST_CASE("fake_provider::serves HTTPS with the test certificate") {
  const FakeProvider provider{no_rules(), true};
  REQUIRE_THAT(provider.base_url(), StartsWith("https://127.0.0.1:"));
  const auto reply = post_json(provider.base_url() + CHAT, chat_request("secure"));
  REQUIRE(reply.status == 200);
  REQUIRE_THAT(reply.body, ContainsSubstring("echo: secure"));
}

TEST_CASE("fake_provider::an unusable interpreter is an error, not a hang") {
  // A script without `rules` makes the provider exit before it prints a port.
  REQUIRE_THROWS_AS(FakeProvider{Value::parse(R"({"no_rules":[]})")}, std::runtime_error);
}
