// SPDX-License-Identifier: MIT
#include "eros/llm/byok.hpp"

#include "byok_internal.hpp"
#include "eros/core/json.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/openrouter_types.hpp"

#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/use_future.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace byok = eros::llm::byok;
namespace http = eros::llm::http;
using asio::ip::tcp;
using eros::core::Value;
using eros::llm::testing::EnvGuard;
using eros::llm::testing::FakeProvider;

template <class T> T run(asio::awaitable<T> task) {
  asio::io_context io;
  auto result = asio::co_spawn(io, std::move(task), asio::use_future);
  io.run();
  return result.get();
}

// A resolver that answers every name with `addresses` and counts the lookups.
class FixedResolver final : public http::Resolver {
public:
  explicit FixedResolver(std::vector<std::string> addresses) : addresses_(std::move(addresses)) {}

  asio::awaitable<std::expected<std::vector<tcp::endpoint>, std::string>>
  resolve(std::string /*host*/, std::uint16_t port) override {
    ++lookups;
    std::vector<tcp::endpoint> found;
    found.reserve(addresses_.size());
    for (const auto& address : addresses_) {
      found.emplace_back(asio::ip::make_address(address), port);
    }
    co_return found;
  }

  int lookups = 0;

private:
  std::vector<std::string> addresses_;
};

std::vector<std::string> addresses(const std::vector<tcp::endpoint>& endpoints) {
  std::vector<std::string> text;
  text.reserve(endpoints.size());
  for (const auto& endpoint : endpoints) {
    text.push_back(endpoint.address().to_string());
  }
  return text;
}

asio::awaitable<std::expected<std::uint16_t, http::HttpError>> status_of(http::Client client,
                                                                         std::string url) {
  auto response = co_await client.send(
      http::Request{.method = "POST", .url = std::move(url), .headers = {}, .body = "{}"});
  if (!response) {
    co_return std::unexpected(response.error());
  }
  co_return response->status();
}

// The body of a GET of `url` through `read_capped` at `ERROR_BODY_MAX`.
asio::awaitable<std::string> error_body(std::string url) {
  http::Client client;
  auto response = co_await client.send(
      http::Request{.method = "GET", .url = std::move(url), .headers = {}, .body = ""});
  co_return co_await byok::read_capped(std::move(response).value(), byok::ERROR_BODY_MAX);
}

// `build_http(false)`, its guard asking `inner` instead of the system resolver.
http::Client guarded_client(std::shared_ptr<http::Resolver> inner) {
  http::ClientOptions options;
  options.connect_timeout = std::chrono::seconds(5);
  options.pool_idle_timeout = std::chrono::seconds(300);
  options.redirects = http::Redirects::None;
  options.proxies_from_env = false;
  options.https_only = true;
  options.resolver = std::make_shared<byok::detail::GuardedResolver>(std::move(inner));
  return http::Client{std::move(options)};
}

} // namespace

TEST_CASE("byok::the guard drops private answers and fails an all-private lookup") {
  auto mixed =
      std::make_shared<FixedResolver>(std::vector<std::string>{"10.0.0.1", "::1", "93.184.216.34"});
  byok::detail::GuardedResolver guard{mixed};
  const auto kept = run(guard.resolve("example.com", 443));
  REQUIRE(kept.has_value());
  REQUIRE(addresses(*kept) == std::vector<std::string>{"93.184.216.34"});

  auto private_only = std::make_shared<FixedResolver>(std::vector<std::string>{"10.0.0.1", "::1"});
  byok::detail::GuardedResolver refusing{private_only};
  const auto refused = run(refusing.resolve("example.com", 443));
  REQUIRE(refused.error() == "byok: destination address not allowed");

  // Through the client: the refusal is the error's source, and nothing is connected to.
  const auto sent = run(status_of(guarded_client(private_only), "https://example.com:9/v1/x"));
  REQUIRE(sent.error().kind == http::HttpError::Kind::Request);
  REQUIRE(sent.error().connect);
  REQUIRE(sent.error().source == "byok: destination address not allowed");
  REQUIRE(http::to_string(sent.error()) ==
          "error sending request for url (https://example.com:9/v1/x)");
}

TEST_CASE("byok::an IP-literal URL bypasses the resolver") {
  auto resolver = std::make_shared<FixedResolver>(std::vector<std::string>{"127.0.0.1"});
  const auto client = guarded_client(resolver);
  const auto by_v4 = run(status_of(client, "https://127.0.0.1:1/v1/x"));
  const auto by_v6 = run(status_of(client, "https://[::1]:1/v1/x"));
  REQUIRE(resolver->lookups == 0);
  for (const auto& sent : {by_v4, by_v6}) {
    REQUIRE(sent.error().kind == http::HttpError::Kind::Request);
    REQUIRE(sent.error().connect);
    REQUIRE(!sent.error().source);
  }
}

TEST_CASE("byok::redactor_replaces_every_credential_longest_first") {
  http::HeaderMap headers;
  headers.insert("x-org", "hdr-SECRET");
  headers.insert("x-tiny", "abc");
  const std::string url = "https://api.example.com/v1/chat?key=Q%2BSECRET&flag";
  const byok::Redactor redactor{"sk-KEY-1", &headers, url};
  REQUIRE(redactor.apply(url + " sk-KEY-1 hdr-SECRET Q%2BSECRET Q+SECRET flag abc") ==
          "<redacted> <redacted> <redacted> <redacted> <redacted> <redacted> abc");
}

TEST_CASE("byok::redactor_replaces_a_short_key") {
  const byok::Redactor redactor{"k1", nullptr, "https://api.example.com/v1/chat"};
  REQUIRE(redactor.apply("Incorrect API key: k1") == "Incorrect API key: <redacted>");
}

TEST_CASE("byok::the redactor covers every field of a parsed error body") {
  const byok::Redactor redactor{"sk-KEY-1", nullptr, "https://api.example.com/v1/chat"};
  const auto body = redactor.apply_body(eros::llm::openrouter::ParsedErrorBody{
      .code = "sk-KEY-1",
      .error_type = std::nullopt,
      .provider_code = "at sk-KEY-1",
      .message = "key sk-KEY-1 refused",
  });
  REQUIRE(body.code == "<redacted>");
  REQUIRE(!body.error_type);
  REQUIRE(body.provider_code == "at <redacted>");
  REQUIRE(body.message == "key <redacted> refused");
}

TEST_CASE("byok::read_capped_stops_at_its_cap") {
  const EnvGuard clean({});
  Value rule = Value::object();
  rule["match"] = Value::object();
  rule["respond"]["status"] = 500;
  rule["respond"]["body_text"] = std::string(std::size_t{200} * 1024, 'e');
  const FakeProvider fake{Value::object({{"rules", Value::array({std::move(rule)})}})};
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto text = run(error_body(fake.base_url() + "/"));
  REQUIRE(text.size() == byok::ERROR_BODY_MAX);
}

TEST_CASE("byok::the streamed-body bound is a KiB per token, at least 1 MiB") {
  REQUIRE(byok::stream_byte_limit(0) == 1U << 20U);
  REQUIRE(byok::stream_byte_limit(1024) == 1U << 20U);
  REQUIRE(byok::stream_byte_limit(4096) == std::uint64_t{4} << 20U);
}

TEST_CASE("byok::byte_capped_ends_with_one_error_past_its_limit") {
  byok::ByteCapped capped{250};
  std::vector<std::expected<std::string, std::string>> out;
  for (int i = 0; i < 10; ++i) {
    auto item = capped.step(std::string(100, '\0'));
    if (!item) {
      break;
    }
    out.push_back(*std::move(item));
  }
  // Two chunks fit, the third trips the bound, and the fourth ends the stream.
  REQUIRE(out.size() == 3);
  REQUIRE(out[0].has_value());
  REQUIRE(out[1].has_value());
  REQUIRE(out[2].error() == "byok: response exceeded 250 bytes");
}
