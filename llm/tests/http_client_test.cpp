// SPDX-License-Identifier: MIT
#include "eros/llm/http_client.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"

#include "http_client_internal.hpp"
#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/ssl/stream_base.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <future>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace http = eros::llm::http;
using asio::ip::tcp;
using eros::core::Value;
using eros::llm::testing::EnvGuard;
using eros::llm::testing::FakeProvider;
using namespace std::chrono_literals;

std::filesystem::path test_ca() {
  return std::filesystem::path{EROS_REPO_ROOT} / "tools" / "fake-provider" / "testdata" / "ca.pem";
}

template <class T> T run(asio::io_context& io, asio::awaitable<T> task) {
  auto result = asio::co_spawn(io, std::move(task), asio::use_future);
  io.restart();
  io.run();
  return result.get();
}

http::Request post(std::string url, std::string body = "{}") {
  return http::Request{
      .method = "POST",
      .url = std::move(url),
      .headers = {},
      .body = std::move(body),
  };
}

// The status and text of one exchange, or the error of its send or its text.
struct Exchange {
  std::uint16_t status = 0;
  std::string text;
};

asio::awaitable<std::expected<Exchange, http::HttpError>> exchange(http::Client client,
                                                                   http::Request request) {
  auto response = co_await client.send(std::move(request));
  if (!response) {
    co_return std::unexpected(response.error());
  }
  const auto status = response->status();
  auto text = co_await response->text();
  if (!text) {
    co_return std::unexpected(text.error());
  }
  co_return Exchange{.status = status, .text = std::move(*text)};
}

template <class T> const T& value_of(const std::expected<T, http::HttpError>& result) {
  if (!result) {
    throw std::logic_error("expected a value, got: " + http::to_string(result.error()));
  }
  return *result;
}

const http::HttpError& error_of(const std::expected<Exchange, http::HttpError>& result) {
  if (result) {
    throw std::logic_error("expected an error, got status " + std::to_string(result->status));
  }
  return result.error();
}

// The fake provider's `conn` of each request, oldest first.
std::vector<std::string> connections(const FakeProvider& fake) {
  std::vector<std::string> conns;
  for (const Value& entry : fake.requests()) {
    conns.push_back(entry.at("conn").get<std::string>());
  }
  return conns;
}

Value respond_text(const std::string& path, const std::string& text, int times) {
  return Value::object({
      {"match", Value::object({{"path", path}})},
      {"times", times},
      {"respond", Value::object({{"body_text", text}})},
  });
}

asio::awaitable<std::vector<std::expected<Exchange, http::HttpError>>>
exchanges(http::Client client, std::vector<http::Request> requests) {
  std::vector<std::expected<Exchange, http::HttpError>> results;
  results.reserve(requests.size());
  for (auto& request : requests) {
    results.push_back(co_await exchange(client, std::move(request)));
  }
  co_return results;
}

// A resolver that answers every name with 127.0.0.1 and counts the names it was asked for.
class LoopbackResolver final : public http::Resolver {
public:
  asio::awaitable<std::expected<std::vector<tcp::endpoint>, std::string>>
  resolve(std::string host, std::uint16_t port) override {
    names.push_back(host + ":" + std::to_string(port));
    if (host == "nowhere.test") {
      co_return std::unexpected("no such host");
    }
    co_return std::vector<tcp::endpoint>{tcp::endpoint{asio::ip::make_address("127.0.0.1"), 0}};
  }

  std::vector<std::string> names;
};

asio::awaitable<std::expected<std::vector<tcp::endpoint>, std::string>>
slow_lookup(asio::any_io_executor executor) {
  asio::steady_timer timer{executor, 10s};
  co_await timer.async_wait(asio::use_awaitable);
  co_return std::vector<tcp::endpoint>{tcp::endpoint{asio::ip::make_address("127.0.0.1"), 9}};
}

// A resolver that takes ten seconds to answer.
class SlowResolver final : public http::Resolver {
public:
  explicit SlowResolver(asio::any_io_executor executor) : executor_(std::move(executor)) {}

  asio::awaitable<std::expected<std::vector<tcp::endpoint>, std::string>>
  resolve(std::string /*host*/, std::uint16_t /*port*/) override {
    return slow_lookup(executor_);
  }

private:
  asio::any_io_executor executor_;
};

} // namespace

namespace {

// A lookup that answers 127.0.0.1 after 300 ms, and records that it has.
http::detail::Lookup slow_answer(std::atomic<bool>& answered) {
  std::this_thread::sleep_for(300ms);
  answered = true;
  return std::vector<tcp::endpoint>{tcp::endpoint{asio::ip::address_v4::loopback(), 0}};
}

// Waits for `lookup_on_thread` 20 ms at most, as a connect timeout does; answers whether it
// gave up.
asio::awaitable<bool> give_up_on(std::function<http::detail::Lookup()> lookup) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto [thrown, found] =
      co_await asio::co_spawn(executor, http::detail::lookup_on_thread(executor, std::move(lookup)),
                              asio::cancel_after(20ms, asio::as_tuple(asio::use_awaitable)));
  co_return thrown != nullptr || !found.has_value();
}

} // namespace

TEST_CASE("http::a lookup on its own thread keeps the context running until it answers") {
  std::atomic<bool> answered = false;
  {
    // Awaited to its end on a single-threaded run.
    asio::io_context io;
    const auto found = run(io, http::detail::lookup_on_thread(io.get_executor(), [&answered] {
                             return slow_answer(answered);
                           }));
    REQUIRE(answered);
    REQUIRE(found.has_value());
    REQUIRE(found.value_or(http::detail::Lookup::value_type{}).size() == 1);
  }
  answered = false;
  // Given up on: `run()` still returns only once the lookup has answered, so the context outlives
  // the thread's use of it.
  asio::io_context io;
  const bool gave_up = run(io, give_up_on([&answered] { return slow_answer(answered); }));
  const bool answered_when_run_returned = answered;
  while (!answered) {
    std::this_thread::sleep_for(10ms);
  }
  std::this_thread::sleep_for(50ms);
  REQUIRE(gave_up);
  REQUIRE(answered_when_run_returned);
}

TEST_CASE("http::a lookup thread holds nothing of a context that may stop") {
  // Set by the lookup thread as it exits, after everything it held is destroyed.
  struct ThreadExit {
    ThreadExit() = default;
    ThreadExit(const ThreadExit&) = delete;
    ThreadExit& operator=(const ThreadExit&) = delete;
    ThreadExit(ThreadExit&&) = delete;
    ThreadExit& operator=(ThreadExit&&) = delete;
    ~ThreadExit() {
      if (exited) {
        *exited = true;
      }
    }
    std::shared_ptr<std::atomic<bool>> exited;
  };
  // A lookup whose copy on the lookup thread takes 300 ms to destroy, after the thread has let the
  // context go; the context, and its strand service, are destroyed meanwhile.
  struct Linger {
    explicit Linger(std::shared_ptr<std::atomic<bool>> exited) : exited(std::move(exited)) {}
    Linger(const Linger&) = default;
    Linger& operator=(const Linger&) = default;
    Linger(Linger&&) = default;
    Linger& operator=(Linger&&) = default;
    ~Linger() {
      if (std::this_thread::get_id() != test_thread) {
        std::this_thread::sleep_for(300ms);
      }
    }
    [[nodiscard]] http::detail::Lookup operator()() const {
      static thread_local ThreadExit on_exit;
      on_exit.exited = exited;
      return std::vector<tcp::endpoint>{};
    }
    std::thread::id test_thread = std::this_thread::get_id();
    std::shared_ptr<std::atomic<bool>> exited;
  };
  const auto exited = std::make_shared<std::atomic<bool>>(false);
  {
    asio::io_context io;
    const auto found =
        run(io, http::detail::lookup_on_thread(asio::make_strand(io), Linger{exited}));
    REQUIRE(found.has_value());
  }
  while (!*exited) {
    std::this_thread::sleep_for(10ms);
  }
}

TEST_CASE("http::keep-alive reuses one connection") {
  const EnvGuard clean({});
  const FakeProvider fake{
      Value::object({{"rules", Value::array({respond_text("/v1/x", "ok", 3)})}})};
  asio::io_context io;
  const http::Client client;
  const auto results = run(io, exchanges(client, {
                                                     post(fake.base_url() + "/v1/x"),
                                                     post(fake.base_url() + "/v1/x"),
                                                     post(fake.base_url() + "/v1/x"),
                                                 }));
  for (const auto& result : results) {
    REQUIRE(value_of(result).text == "ok");
  }
  const auto conns = connections(fake);
  REQUIRE(conns.size() == 3);
  REQUIRE(conns[1] == conns[0]);
  REQUIRE(conns[2] == conns[0]);
}

TEST_CASE("http::idle pooled connections expire") {
  const EnvGuard clean({});
  const FakeProvider fake{
      Value::object({{"rules", Value::array({respond_text("/v1/x", "ok", 2)})}})};
  asio::io_context io;
  http::ClientOptions options;
  options.pool_idle_timeout = 100ms;
  const http::Client client{options};
  const auto first = run(io, exchange(client, post(fake.base_url() + "/v1/x")));
  std::this_thread::sleep_for(500ms);
  const auto second = run(io, exchange(client, post(fake.base_url() + "/v1/x")));
  REQUIRE(value_of(first).text == "ok");
  REQUIRE(value_of(second).text == "ok");
  const auto conns = connections(fake);
  REQUIRE(conns.size() == 2);
  REQUIRE(conns[1] != conns[0]);
}

TEST_CASE("http::connect timeout covers the TLS handshake") {
  const EnvGuard clean({});
  asio::io_context io;
  // Listening but never accepting: the kernel completes TCP, nothing ever answers the TLS hello.
  tcp::acceptor silent{io, tcp::endpoint{asio::ip::make_address("127.0.0.1"), 0}};
  const auto port = silent.local_endpoint().port();
  http::ClientOptions options;
  options.connect_timeout = 200ms;
  const http::Client client{options};
  const auto url = "https://127.0.0.1:" + std::to_string(port) + "/v1/x";
  const auto started = std::chrono::steady_clock::now();
  const auto result = run(io, exchange(client, post(url)));
  const auto elapsed = std::chrono::steady_clock::now() - started;
  const http::HttpError& error = error_of(result);
  REQUIRE(error.kind == http::HttpError::Kind::Request);
  REQUIRE(error.connect);
  REQUIRE(error.timeout);
  REQUIRE(http::to_string(error) == "error sending request for url (" + url + ")");
  REQUIRE(elapsed < 4s);
}

TEST_CASE("http::connect timeout covers name resolution") {
  const EnvGuard clean({});
  asio::io_context io;
  http::ClientOptions options;
  options.connect_timeout = 200ms;
  options.resolver = std::make_shared<SlowResolver>(io.get_executor());
  const http::Client client{options};
  const auto started = std::chrono::steady_clock::now();
  const auto result = run(io, exchange(client, post("http://slow.test/v1/x")));
  const auto elapsed = std::chrono::steady_clock::now() - started;
  const http::HttpError& error = error_of(result);
  REQUIRE(error.kind == http::HttpError::Kind::Request);
  REQUIRE(error.connect);
  REQUIRE(error.timeout);
  REQUIRE(elapsed < 4s);
}

namespace {

// A resolver that answers every name with the same addresses, in order.
class FixedResolver final : public http::Resolver {
public:
  explicit FixedResolver(std::vector<asio::ip::address> addresses)
      : addresses_(std::move(addresses)) {}

  asio::awaitable<std::expected<std::vector<tcp::endpoint>, std::string>>
  resolve(std::string /*host*/, std::uint16_t /*port*/) override {
    std::vector<tcp::endpoint> endpoints;
    endpoints.reserve(addresses_.size());
    for (const auto& address : addresses_) {
      endpoints.emplace_back(address, 0);
    }
    co_return endpoints;
  }

private:
  std::vector<asio::ip::address> addresses_;
};

// Whether a TCP connect to `address` neither succeeds nor fails within a second.
asio::awaitable<bool> unanswered(asio::ip::address address, std::uint16_t port) {
  const auto executor = co_await asio::this_coro::executor;
  tcp::socket socket{executor};
  auto [error] = co_await socket.async_connect(
      tcp::endpoint{address, port}, asio::cancel_after(1s, asio::as_tuple(asio::use_awaitable)));
  co_return error == asio::error::operation_aborted;
}

// The first of `candidates` whose SYNs go unanswered from this host. Which non-routable addresses
// are dropped silently depends on the network (a VPN may answer for private ranges, a host with
// no route refuses at once), so each is tried before it is used.
std::optional<asio::ip::address>
blackhole(asio::io_context& io, const std::vector<std::string>& candidates, std::uint16_t port) {
  for (const auto& candidate : candidates) {
    auto address = asio::ip::make_address(candidate);
    if (run(io, unanswered(address, port))) {
      return address;
    }
  }
  return std::nullopt;
}

std::chrono::nanoseconds timed(const std::function<void()>& body) {
  const auto started = std::chrono::steady_clock::now();
  body();
  return std::chrono::steady_clock::now() - started;
}

asio::ip::address loopback() { return asio::ip::address_v4::loopback(); }

} // namespace

TEST_CASE("http::each address gets its share of the connect budget") {
  const EnvGuard clean({});
  const FakeProvider fake{
      Value::object({{"rules", Value::array({respond_text("/v1/x", "ok", 1)})}})};
  asio::io_context io;
  const auto hole = blackhole(io, {"10.255.255.1", "240.0.0.1", "192.0.2.1"}, fake.port());
  if (!hole) {
    SKIP("no IPv4 address leaves a TCP connect unanswered from this host");
  }
  http::ClientOptions options;
  options.connect_timeout = 2s;

  // Two addresses of one family: the unanswered one gives up after half the budget.
  options.resolver = std::make_shared<FixedResolver>(std::vector{*hole, loopback()});
  const http::Client client{options};
  std::expected<Exchange, http::HttpError> reached;
  const auto elapsed = timed([&] {
    reached = run(
        io, exchange(client, post("http://fake.test:" + std::to_string(fake.port()) + "/v1/x")));
  });
  REQUIRE(value_of(reached).text == "ok");
  REQUIRE(elapsed >= 900ms);
  REQUIRE(elapsed < 1900ms);

  // When every address fails, the error is the first one met.
  const std::string dead = eros::llm::testing::dead_base_url() + "/v1/x";
  const std::string dead_by_name = "http://fake.test:" + dead.substr(dead.rfind(':') + 1);
  options.connect_timeout = 1s;
  options.resolver = std::make_shared<FixedResolver>(std::vector{*hole, loopback()});
  const auto timeout_first = run(io, exchange(http::Client{options}, post(dead_by_name)));
  REQUIRE(error_of(timeout_first).connect);
  REQUIRE(error_of(timeout_first).timeout);
  options.resolver = std::make_shared<FixedResolver>(std::vector{loopback(), *hole});
  const auto refused_first = run(io, exchange(http::Client{options}, post(dead_by_name)));
  REQUIRE(error_of(refused_first).connect);
  REQUIRE(!error_of(refused_first).timeout);
}

namespace {

// Accepts one connection on `acceptor` within five seconds, reads a request head and answers
// `200 ok`.
asio::awaitable<void> answer_once(tcp::acceptor& acceptor) {
  constexpr std::string_view RESPONSE =
      "HTTP/1.1 200 OK\r\ncontent-length: 2\r\nconnection: close\r\n\r\nok";
  auto [accept_error, socket] =
      co_await acceptor.async_accept(asio::cancel_after(5s, asio::as_tuple(asio::use_awaitable)));
  if (accept_error) {
    co_return;
  }
  std::string head;
  auto [read_error, read] = co_await asio::async_read_until(
      socket, asio::dynamic_buffer(head), "\r\n\r\n", asio::as_tuple(asio::use_awaitable));
  if (!read_error) {
    std::ignore = co_await asio::async_write(socket, asio::buffer(RESPONSE),
                                             asio::as_tuple(asio::use_awaitable));
  }
}

} // namespace

TEST_CASE("http::the other address family starts after 300 ms") {
  const EnvGuard clean({});
  asio::io_context io;
  // IPv6 loopback answers; the IPv4 address resolved first never does.
  boost::system::error_code no_ipv6;
  tcp::acceptor ipv6{io};
  std::ignore = ipv6.open(tcp::v6(), no_ipv6);
  if (!no_ipv6) {
    std::ignore = ipv6.bind(tcp::endpoint{asio::ip::make_address("::1"), 0}, no_ipv6);
  }
  if (!no_ipv6) {
    std::ignore = ipv6.listen(asio::socket_base::max_listen_connections, no_ipv6);
  }
  if (no_ipv6) {
    SKIP("no IPv6 loopback on this host");
  }
  const auto port = ipv6.local_endpoint().port();
  const auto hole = blackhole(io, {"10.255.255.1", "240.0.0.1", "192.0.2.1"}, port);
  if (!hole) {
    SKIP("no IPv4 address leaves a TCP connect unanswered from this host");
  }
  http::ClientOptions options;
  options.connect_timeout = 10s;
  options.resolver =
      std::make_shared<FixedResolver>(std::vector{*hole, asio::ip::make_address("::1")});
  const http::Client client{options};
  asio::co_spawn(io, answer_once(ipv6), asio::detached);
  std::expected<Exchange, http::HttpError> reached;
  const auto elapsed = timed([&] {
    reached = run(io, exchange(client, post("http://fake.test:" + std::to_string(port) + "/")));
  });
  REQUIRE(value_of(reached).text == "ok");
  REQUIRE(elapsed >= 250ms);
  REQUIRE(elapsed < 2s);
}

TEST_CASE("http::a resolver is asked for host names only") {
  const EnvGuard clean({});
  const FakeProvider fake{
      Value::object({{"rules", Value::array({respond_text("/v1/x", "ok", 2)})}})};
  const auto port = std::to_string(fake.port());
  auto resolver = std::make_shared<LoopbackResolver>();
  asio::io_context io;
  http::ClientOptions options;
  options.resolver = resolver;
  const http::Client client{options};
  const auto by_name = run(io, exchange(client, post("http://fake.test:" + port + "/v1/x")));
  REQUIRE(value_of(by_name).text == "ok");
  const auto by_address = run(io, exchange(client, post("http://127.0.0.1:" + port + "/v1/x")));
  REQUIRE(value_of(by_address).text == "ok");
  REQUIRE(resolver->names == std::vector<std::string>{"fake.test:" + port});

  const auto unknown = run(io, exchange(client, post("http://nowhere.test:" + port + "/")));
  const http::HttpError& error = error_of(unknown);
  REQUIRE(error.kind == http::HttpError::Kind::Request);
  REQUIRE(error.connect);
  REQUIRE(!error.timeout);
  REQUIRE(http::to_string(error) ==
          "error sending request for url (http://nowhere.test:" + port + "/)");
}

TEST_CASE("http::TLS to the fake provider with the test CA") {
  const EnvGuard clean({});
  const FakeProvider fake{
      Value::object({{"rules", Value::array({respond_text("/v1/x", "secure", 4)})}}), true};
  const auto port = std::to_string(fake.port());
  asio::io_context io;
  http::ClientOptions options;
  options.extra_ca_file = test_ca();
  const http::Client client{options};

  // By address (the certificate names 127.0.0.1), twice on one connection, then by name.
  const auto results = run(io, exchanges(client, {
                                                     post(fake.base_url() + "/v1/x"),
                                                     post(fake.base_url() + "/v1/x"),
                                                     post("https://localhost:" + port + "/v1/x"),
                                                 }));
  for (const auto& result : results) {
    REQUIRE(value_of(result).status == 200);
    REQUIRE(value_of(result).text == "secure");
  }
  const auto conns = connections(fake);
  REQUIRE(conns.size() == 3);
  REQUIRE(conns[1] == conns[0]);
  REQUIRE(conns[2] != conns[0]);

  // A name the certificate does not hold.
  options.resolver = std::make_shared<LoopbackResolver>();
  const http::Client wrong_name{options};
  const auto mismatch = run(io, exchange(wrong_name, post("https://other.test:" + port + "/v1/x")));
  REQUIRE(error_of(mismatch).kind == http::HttpError::Kind::Request);
  REQUIRE(error_of(mismatch).connect);

  // Without the test CA the certificate is not trusted.
  const http::Client untrusting;
  const auto refused = run(io, exchange(untrusting, post(fake.base_url() + "/v1/x")));
  REQUIRE(error_of(refused).kind == http::HttpError::Kind::Request);
  REQUIRE(error_of(refused).connect);
  REQUIRE(!error_of(refused).timeout);
  REQUIRE(fake.requests().size() == 3);
}

namespace {

// The embeddings of a text of `n` bytes, as `total_tokens` (the fake counts characters).
asio::awaitable<std::expected<std::size_t, std::string>> embed(http::Client client, std::string url,
                                                               std::size_t n) {
  const std::string body =
      Value::object({{"model", "m"}, {"input", Value::array({std::string(n, 'x')})}}).dump();
  auto result = co_await exchange(client, post(std::move(url), body));
  if (!result) {
    co_return std::unexpected(http::to_string(result.error()));
  }
  const Value reply = Value::parse(result->text);
  if (reply.at("data").at(0).at("embedding").size() != 512) {
    co_return std::unexpected("wrong embedding size");
  }
  co_return reply.at("usage").at("total_tokens").get<std::size_t>();
}

} // namespace

TEST_CASE("http::32 concurrent requests on four threads") {
  const EnvGuard clean({});
  constexpr std::size_t REQUESTS = 32;
  const FakeProvider fake{Value::object({{"rules", Value::array()}})};
  const std::string url = fake.base_url() + "/v1/embeddings";
  asio::thread_pool threads{4};
  {
    const http::Client client;
    for (int round = 0; round < 2; ++round) {
      std::vector<std::future<std::expected<std::size_t, std::string>>> answers;
      answers.reserve(REQUESTS);
      for (std::size_t i = 1; i <= REQUESTS; ++i) {
        answers.push_back(asio::co_spawn(threads, embed(client, url, i), asio::use_future));
      }
      for (std::size_t i = 1; i <= REQUESTS; ++i) {
        const auto answer = answers[i - 1].get();
        INFO(answer.error_or(""));
        REQUIRE(answer.has_value());
        REQUIRE(answer.value_or(0) == i);
      }
    }
  }
  threads.join();
  const auto conns = connections(fake);
  REQUIRE(conns.size() == 2 * REQUESTS);
  // The first round opens at most one connection per request and pools each one; the second
  // round takes them all back before it opens any more.
  REQUIRE(std::set<std::string>(conns.begin(), conns.end()).size() <= REQUESTS);
}

namespace {

// Reads the first chunk of the stream, then a chunk under a 100 ms cancellation, then once more;
// answers the three results.
asio::awaitable<std::vector<std::expected<std::optional<std::string>, http::HttpError>>>
cancelled_read(http::Client client, std::string url) {
  std::vector<std::expected<std::optional<std::string>, http::HttpError>> reads;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto response = co_await client.send(post(std::move(url)));
  if (!response) {
    co_return reads;
  }
  reads.push_back(co_await response->chunk());
  const auto executor = co_await asio::this_coro::executor;
  auto [thrown, cancelled] = co_await asio::co_spawn(
      executor, response->chunk(), asio::cancel_after(100ms, asio::as_tuple(asio::use_awaitable)));
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  reads.push_back(std::move(cancelled));
  reads.push_back(co_await response->chunk());
  co_return reads;
}

} // namespace

TEST_CASE("http::a cancelled chunk read discards the connection") {
  const EnvGuard clean({});
  const Value stream_rule = Value::object({
      {"match", Value::object({{"path", "/v1/stream"}})},
      {
          "respond",
          Value::object({
              {
                  "chunks",
                  Value::array({
                      Value::object({{"data", "first"}}),
                      Value::object({{"data", "late"}, {"delay_ms", 3000}}),
                  }),
              },
          }),
      },
  });
  const FakeProvider fake{
      Value::object({{"rules", Value::array({stream_rule, respond_text("/v1/x", "ok", 1)})}})};
  asio::io_context io;
  const http::Client client;
  const auto reads = run(io, cancelled_read(client, fake.base_url() + "/v1/stream"));
  REQUIRE(reads.size() == 3);
  REQUIRE(value_of(reads[0]) == std::optional<std::string>{"first"});
  for (std::size_t i = 1; i < 3; ++i) {
    REQUIRE(!reads[i].has_value());
    REQUIRE(reads[i].error().kind == http::HttpError::Kind::Decode);
    REQUIRE(http::to_string(reads[i].error()) == "error decoding response body");
  }
  const auto next = run(io, exchange(client, post(fake.base_url() + "/v1/x")));
  REQUIRE(value_of(next).text == "ok");
  const auto conns = connections(fake);
  REQUIRE(conns.size() == 2);
  REQUIRE(conns[1] != conns[0]);
}

namespace {

// Reads the first chunk of the stream and drops the response with the rest of the body unread.
asio::awaitable<std::expected<std::optional<std::string>, http::HttpError>>
first_chunk(http::Client client, std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto response = co_await client.send(post(std::move(url)));
  if (!response) {
    co_return std::unexpected(response.error());
  }
  co_return co_await response->chunk();
}

} // namespace

TEST_CASE("http::a response dropped mid-body discards the connection") {
  const EnvGuard clean({});
  const Value stream_rule = Value::object({
      {"match", Value::object({{"path", "/v1/stream"}})},
      {
          "respond",
          Value::object({
              {
                  "chunks",
                  Value::array({
                      Value::object({{"data", "first"}}),
                      Value::object({{"data", "second"}, {"delay_ms", 200}}),
                  }),
              },
          }),
      },
  });
  const FakeProvider fake{
      Value::object({{"rules", Value::array({stream_rule, respond_text("/v1/x", "ok", 1)})}})};
  asio::io_context io;
  const http::Client client;
  const auto first = run(io, first_chunk(client, fake.base_url() + "/v1/stream"));
  REQUIRE(value_of(first) == std::optional<std::string>{"first"});
  const auto next = run(io, exchange(client, post(fake.base_url() + "/v1/x")));
  REQUIRE(value_of(next).text == "ok");
  const auto conns = connections(fake);
  REQUIRE(conns.size() == 2);
  REQUIRE(conns[1] != conns[0]);
}

TEST_CASE("http::default headers fill in what the request leaves out") {
  const EnvGuard clean({});
  const FakeProvider fake{
      Value::object({{"rules", Value::array({respond_text("/v1/x", "ok", 2)})}})};
  http::HeaderMap defaults;
  defaults.append("x-default", "one");
  defaults.append("x-default", "two");
  defaults.insert("accept", "application/json");
  asio::io_context io;
  http::ClientOptions options;
  options.default_headers = defaults;
  const http::Client client{options};
  http::Request mine = post(fake.base_url() + "/v1/x");
  mine.headers.insert("X-Default", "mine");
  const auto results =
      run(io, exchanges(client, {post(fake.base_url() + "/v1/x"), std::move(mine)}));
  REQUIRE(value_of(results.at(0)).text == "ok");
  REQUIRE(value_of(results.at(1)).text == "ok");
  const auto requests = fake.requests();
  // `default_headers` inserts each pair: the last value of a name wins.
  REQUIRE(requests.at(0).at("headers") ==
          Value::object({{"accept", "application/json"}, {"x-default", "two"}}));
  REQUIRE(requests.at(1).at("headers") ==
          Value::object({{"accept", "application/json"}, {"x-default", "mine"}}));
}

TEST_CASE("http::https_only refuses an http URL") {
  const EnvGuard clean({});
  asio::io_context io;
  http::ClientOptions options;
  options.https_only = true;
  const http::Client client{options};
  const auto result = run(io, exchange(client, post("http://127.0.0.1:9/x")));
  const http::HttpError& error = error_of(result);
  REQUIRE(error.kind == http::HttpError::Kind::Builder);
  REQUIRE(http::to_string(error) == "builder error for url (http://127.0.0.1:9/x)");
}

TEST_CASE("http::a context destroyed with a lookup in flight waits for it") {
  std::atomic<bool> answered = false;
  {
    asio::io_context io;
    std::latch started{1};
    asio::co_spawn(io, give_up_on([&answered, &started] {
                     started.count_down();
                     return slow_answer(answered);
                   }),
                   asio::detached);
    // The caller gives up after 20 ms; the lookup still holds work, so the context runs until the
    // lookup has started and is then stopped.
    while (!started.try_wait()) {
      io.run_for(10ms);
    }
    io.stop();
  }
  // The context's destructor waited for the lookup to deliver its answer through it.
  REQUIRE(answered);
}

namespace {

// Held by a lookup: lets go 300 ms after it is released, then records that it has.
struct SlowRelease {
  SlowRelease(const SlowRelease&) = delete;
  SlowRelease& operator=(const SlowRelease&) = delete;
  SlowRelease(SlowRelease&&) = delete;
  SlowRelease& operator=(SlowRelease&&) = delete;
  explicit SlowRelease(std::atomic<bool>& released) : released_(released) {}
  ~SlowRelease() {
    std::this_thread::sleep_for(300ms);
    released_ = true;
  }

private:
  std::atomic<bool>& released_;
};

} // namespace

TEST_CASE("http::a context destroyed with a lookup in flight waits for the lookup to be released") {
  std::atomic<bool> answered = false;
  std::atomic<bool> released = false;
  {
    asio::io_context io;
    std::latch started{1};
    auto held = std::make_shared<SlowRelease>(released);
    asio::co_spawn(io, give_up_on([&answered, &started, held = std::move(held)] {
                     started.count_down();
                     return slow_answer(answered);
                   }),
                   asio::detached);
    while (!started.try_wait()) {
      io.run_for(10ms);
    }
    io.stop();
  }
  // What the lookup held, which may belong to the context, went before the context did.
  REQUIRE(released);
}

namespace {

// Sends through a client that is gone by the time the request is awaited.
asio::awaitable<std::expected<Exchange, http::HttpError>> send_from_a_temporary(std::string url) {
  auto pending = http::Client{}.send(post(std::move(url)));
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model the frame.
  auto response = co_await std::move(pending);
  if (!response) {
    co_return std::unexpected(response.error());
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  auto text = co_await response->text();
  if (!text) {
    co_return std::unexpected(text.error());
  }
  co_return Exchange{.status = response->status(), .text = std::move(*text)};
}

} // namespace

TEST_CASE("http::a request outlives the client that made it") {
  const EnvGuard clean({});
  const FakeProvider fake{
      Value::object({{"rules", Value::array({respond_text("/v1/x", "ok", 1)})}})};
  asio::io_context io;
  const auto result = run(io, send_from_a_temporary(fake.base_url() + "/v1/x"));
  REQUIRE(value_of(result).text == "ok");
}

namespace {

// Starts a chunk read, destroys the response while the read waits for its bytes, then waits for
// the read to end; what it read.
asio::awaitable<std::optional<std::expected<std::optional<std::string>, http::HttpError>>>
read_past_its_response(http::Client client, std::string url) {
  using Read = std::expected<std::optional<std::string>, http::HttpError>;
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model the frame.
  auto response = co_await client.send(post(std::move(url)));
  if (!response) {
    co_return std::nullopt;
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  const auto first = co_await response->chunk();
  if (!first || *first != std::optional<std::string>{"first"}) {
    co_return std::nullopt;
  }
  // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): as above.
  const auto executor = co_await asio::this_coro::executor;
  using Done = asio::experimental::concurrent_channel<void(boost::system::error_code, Read)>;
  auto done = std::make_shared<Done>(executor, 1);
  asio::co_spawn(executor, response->chunk(), [done](const std::exception_ptr& thrown, Read got) {
    std::ignore = done->try_send(
        thrown ? asio::error::operation_aborted : boost::system::error_code{}, std::move(got));
  });
  // The second chunk comes a second later: the read waits on the socket when the response goes.
  asio::steady_timer wait{executor, 50ms};
  co_await wait.async_wait(asio::use_awaitable);
  response = std::unexpected(http::HttpError{.kind = http::HttpError::Kind::Builder});
  auto [error, read] =
      co_await done->async_receive(asio::cancel_after(10s, asio::as_tuple(asio::use_awaitable)));
  if (error) {
    co_return std::nullopt;
  }
  co_return std::move(read);
}

} // namespace

TEST_CASE("http::a read in flight outlives its response") {
  const EnvGuard clean({});
  const Value stream_rule = Value::object({
      {"match", Value::object({{"path", "/v1/stream"}})},
      {
          "respond",
          Value::object({
              {
                  "chunks",
                  Value::array({
                      Value::object({{"data", "first"}}),
                      Value::object({{"data", "second"}, {"delay_ms", 1000}}),
                  }),
              },
          }),
      },
  });
  const FakeProvider fake{Value::object({{"rules", Value::array({stream_rule})}})};
  asio::io_context io;
  const http::Client client;
  const auto read = run(io, read_past_its_response(client, fake.base_url() + "/v1/stream"));
  REQUIRE(read.has_value());
  REQUIRE(value_of(read.value_or(decltype(read)::value_type{})) ==
          std::optional<std::string>{"second"});
}

namespace {

// A server that answers the requests it gets, in the order they arrive on any connection, with
// `replies` (raw responses, written as given), and keeps every connection open. A request's body is
// as long as its `content-length` says, or as `bodies` says when it names a length for it.
class ScriptedServer {
public:
  explicit ScriptedServer(std::vector<std::string> replies, std::vector<std::size_t> bodies = {})
      : replies_(std::move(replies)), bodies_(std::move(bodies)),
        acceptor_(io_, {asio::ip::address_v4::loopback(), 0}) {
    asio::co_spawn(io_, accept(), asio::detached);
    thread_ = std::thread([this] { io_.run(); });
  }
  ScriptedServer(const ScriptedServer&) = delete;
  ScriptedServer& operator=(const ScriptedServer&) = delete;
  ScriptedServer(ScriptedServer&&) = delete;
  ScriptedServer& operator=(ScriptedServer&&) = delete;
  ~ScriptedServer() {
    io_.stop();
    thread_.join();
  }

  [[nodiscard]] std::string url() const {
    return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + "/v1/x";
  }

  [[nodiscard]] std::size_t connections() const { return connections_; }

  // The bytes of each request, in the order they were answered, with the server's own address as
  // `HOST`.
  [[nodiscard]] std::vector<std::string> requests() const {
    const std::string address = "127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port());
    const std::scoped_lock lock{mutex_};
    std::vector<std::string> out = requests_;
    for (std::string& request : out) {
      if (const std::size_t at = request.find(address); at != std::string::npos) {
        request.replace(at, address.size(), "HOST");
      }
    }
    return out;
  }

private:
  asio::awaitable<void> accept() {
    while (true) {
      // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model the frame.
      auto socket = co_await acceptor_.async_accept(asio::use_awaitable);
      ++connections_;
      asio::co_spawn(io_, serve(std::move(socket)), asio::detached);
    }
  }

  // Answers until the peer closes `socket`, or leaves a body unfinished for five seconds.
  asio::awaitable<void> serve(tcp::socket socket) {
    // The analyzer does not model the frame, and stops at its first finding on a path: here, where
    // it can be told so, rather than inside Boost.
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await asio::this_coro::executor;
    std::string buffer;
    while (true) {
      const auto [read_error, head] = co_await asio::async_read_until(
          socket, asio::dynamic_buffer(buffer), "\r\n\r\n", asio::as_tuple(asio::use_awaitable));
      if (read_error) {
        co_return;
      }
      constexpr std::string_view LENGTH = "content-length: ";
      const std::size_t at = buffer.find(LENGTH);
      std::size_t length = 0;
      if (next_ < bodies_.size()) {
        length = bodies_[next_];
      } else if (at < head) {
        length = std::stoul(buffer.substr(at + LENGTH.size()));
      }
      if (buffer.size() < head + length) {
        co_await asio::async_read(socket, asio::dynamic_buffer(buffer),
                                  asio::transfer_exactly(head + length - buffer.size()),
                                  asio::cancel_after(5s, asio::use_awaitable));
      }
      {
        const std::scoped_lock lock{mutex_};
        requests_.push_back(buffer.substr(0, head + length));
      }
      buffer.erase(0, head + length);
      const std::string reply = next_ < replies_.size() ? replies_[next_++] : std::string{};
      co_await asio::async_write(socket, asio::buffer(reply), asio::use_awaitable);
    }
  }

  std::vector<std::string> replies_;
  std::vector<std::size_t> bodies_;
  std::size_t next_ = 0;
  mutable std::mutex mutex_;
  std::vector<std::string> requests_;
  asio::io_context io_;
  tcp::acceptor acceptor_;
  std::atomic<std::size_t> connections_ = 0;
  std::thread thread_;
};

constexpr std::string_view OK_REPLY = "HTTP/1.1 200 OK\r\ncontent-length: 2\r\n\r\nok";

// A request of one user's own headers, with the body `body of A`.
struct OwnHeaders {
  std::vector<std::pair<std::string, std::string>> headers;
  // What the server reads after the request line, and how much of it is the body.
  std::string sent;
  std::size_t body = 0;
  // Whether the next user's request goes over the same connection.
  bool shared = false;
};

// Sends the request, which the server refuses and keeps the connection of, and then another
// user's to the same server, which has to arrive whole.
void check_own_headers(const OwnHeaders& own) {
  constexpr std::string_view REFUSED = "HTTP/1.1 401 Unauthorized\r\ncontent-length: 2\r\n\r\nno";
  constexpr std::string_view NEXT = "the next user's";
  const ScriptedServer server{{std::string{REFUSED}, std::string{OK_REPLY}},
                              {own.body, NEXT.size()}};
  http::Request request = post(server.url(), "body of A");
  std::string described;
  for (const auto& [name, value] : own.headers) {
    request.headers.insert(name, value);
    described += std::format("{}: {}; ", name, value);
  }
  INFO(described);
  asio::io_context io;
  const http::Client client;
  const auto results =
      run(io, exchanges(client, {std::move(request), post(server.url(), std::string{NEXT})}));
  CHECK(value_of(results.at(0)).status == 401);
  CHECK(value_of(results.at(1)).text == "ok");
  const auto requests = server.requests();
  REQUIRE(requests.size() == 2);
  CHECK(requests[0] == "POST /v1/x HTTP/1.1\r\n" + own.sent);
  CHECK(requests[1] == "POST /v1/x HTTP/1.1\r\naccept: */*\r\nhost: HOST\r\n"
                       "content-length: 15\r\n\r\nthe next user's");
  CHECK(server.connections() == (own.shared ? std::size_t{1} : std::size_t{2}));
}

// Answers the first request of every connection with a response in two TLS records, and a second
// response in a third that nobody asked for. Every connection stays open.
asio::awaitable<void> answer_twice(tcp::acceptor& acceptor, asio::ssl::context& tls,
                                   std::atomic<std::size_t>& connections) {
  std::vector<std::unique_ptr<asio::ssl::stream<tcp::socket>>> open;
  while (true) {
    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): the analyzer does not model the frame.
    auto socket = co_await acceptor.async_accept(asio::use_awaitable);
    ++connections;
    open.push_back(std::make_unique<asio::ssl::stream<tcp::socket>>(std::move(socket), tls));
    auto& stream = *open.back();
    co_await stream.async_handshake(asio::ssl::stream_base::server, asio::use_awaitable);
    std::string request;
    co_await asio::async_read_until(stream, asio::dynamic_buffer(request), "\r\n\r\n",
                                    asio::use_awaitable);
    for (const std::string_view record : {
             std::string_view{"HTTP/1.1 200 OK\r\ncontent-length: 2\r\n\r\n"},
             std::string_view{"ok"},
             std::string_view{"HTTP/1.1 200 OK\r\ncontent-length: 5\r\n\r\nstale"},
         }) {
      co_await asio::async_write(stream, asio::buffer(record), asio::use_awaitable);
    }
  }
}

// The text of a response whose body is read 100 ms after its head.
asio::awaitable<std::string> read_late(http::Client client, http::Request request) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto response = co_await client.send(std::move(request));
  const auto executor = co_await asio::this_coro::executor;
  asio::steady_timer timer{executor, 100ms};
  co_await timer.async_wait(asio::use_awaitable);
  std::ignore = value_of(response);
  const auto text = co_await response->text();
  co_return value_of(text);
}

// Runs a context on a thread of its own until it goes.
struct Serving {
  explicit Serving(asio::io_context& io) : context(io), thread([&io] { io.run(); }) {}
  Serving(const Serving&) = delete;
  Serving& operator=(const Serving&) = delete;
  Serving(Serving&&) = delete;
  Serving& operator=(Serving&&) = delete;
  ~Serving() {
    context.stop();
    thread.join();
  }
  asio::io_context& context;
  std::thread thread;
};

} // namespace

TEST_CASE("http::a length of the caller's own frames the bytes that are sent") {
  const EnvGuard clean({});
  const std::string end = "accept: */*\r\nhost: HOST\r\n\r\n";
  // Smaller than the body: the body is cut to it.
  check_own_headers({
      .headers = {{"content-length", "5"}},
      .sent = "content-length: 5\r\n" + end + "body ",
      .body = 5,
      .shared = true,
  });
  check_own_headers({
      .headers = {{"content-length", "0"}},
      .sent = "content-length: 0\r\n" + end,
      .body = 0,
      .shared = true,
  });
  // Larger: the server still waits for the rest, wherever it comes from.
  check_own_headers({
      .headers = {{"content-length", "50"}},
      .sent = "content-length: 50\r\n" + end + "body of A",
      .body = 9,
  });
  // No number: the body's own.
  for (const std::string value : {"x", "", "+5", "5, 6", "99999999999999999999", "\xc3\xa9"}) {
    check_own_headers({
        .headers = {{"content-length", value}},
        .sent = "content-length: 9\r\n" + end + "body of A",
        .body = 9,
        .shared = true,
    });
  }
  // A list of one number is that number to hyper, and whatever it likes to a server.
  check_own_headers({
      .headers = {{"content-length", "5, 5"}},
      .sent = "content-length: 5, 5\r\n" + end + "body ",
      .body = 5,
  });
}

TEST_CASE("http::a transfer coding of the caller's own frames the bytes that are sent") {
  const EnvGuard clean({});
  const std::string end = "accept: */*\r\nhost: HOST\r\n\r\n9\r\nbody of A\r\n0\r\n\r\n";
  const std::size_t body = 19;
  check_own_headers({
      .headers = {{"transfer-encoding", "chunked"}},
      .sent = "transfer-encoding: chunked\r\n" + end,
      .body = body,
      .shared = true,
  });
  check_own_headers({
      .headers = {{"transfer-encoding", "chunked"}, {"content-length", "5"}},
      .sent = "transfer-encoding: chunked\r\n" + end,
      .body = body,
      .shared = true,
  });
  for (const auto& [value, sent] : std::vector<std::pair<std::string, std::string>>{
           {"gzip", "gzip, chunked"},
           {"chunked, gzip", "chunked, gzip, chunked"},
           {"gzip, Chunked", "gzip, Chunked"},
           {"", ", chunked"},
       }) {
    check_own_headers({
        .headers = {{"transfer-encoding", value}},
        .sent = std::format("transfer-encoding: {}\r\n{}", sent, end),
        .body = body,
    });
  }
  // hyper removes only a length it can read.
  check_own_headers({
      .headers = {{"transfer-encoding", "chunked"}, {"content-length", "x"}},
      .sent = "transfer-encoding: chunked\r\ncontent-length: x\r\n" + end,
      .body = body,
  });
}

TEST_CASE("http::a caller's word about the connection keeps it out of the pool") {
  const EnvGuard clean({});
  const auto check = [](const std::string& name, const std::string& value, bool shared) {
    check_own_headers({
        .headers = {{name, value}},
        .sent = std::format("{}: {}\r\naccept: */*\r\n{}content-length: 9\r\n\r\nbody of A", name,
                            value, name == "host" ? "" : "host: HOST\r\n"),
        .body = 9,
        .shared = shared,
    });
  };
  check("connection", "close", false);
  check("connection", "keep-alive, content-length", false);
  check("expect", "100-continue", false);
  check("host", "other.test", false);
  check("keep-alive", "timeout=1", false);
  check("proxy-connection", "close", false);
  check("upgrade", "h2c", false);
  check("accept-encoding", "gzip", true);
  check("te", "trailers", true);
  check("trailer", "x-a", true);
}

TEST_CASE("http::a connection to an HTTP/1.0 server is not used again") {
  const EnvGuard clean({});
  const ScriptedServer server{{
      "HTTP/1.0 200 OK\r\nconnection: keep-alive\r\ncontent-length: 2\r\n\r\nok",
      std::string{OK_REPLY},
  }};
  asio::io_context io;
  const http::Client client;
  const auto results = run(io, exchanges(client, {post(server.url()), post(server.url())}));
  REQUIRE(value_of(results.at(1)).text == "ok");
  REQUIRE(server.connections() == 2);
}

TEST_CASE("http::a TLS connection with an answer nobody asked for is not used again") {
  const EnvGuard clean({});
  asio::io_context served;
  asio::ssl::context tls{asio::ssl::context::tls_server};
  const auto certificates = test_ca().parent_path();
  tls.use_certificate_chain_file((certificates / "server.pem").string());
  tls.use_private_key_file((certificates / "server-key.pem").string(), asio::ssl::context::pem);
  tcp::acceptor acceptor{served, {asio::ip::address_v4::loopback(), 0}};
  const auto port = acceptor.local_endpoint().port();
  std::atomic<std::size_t> connections = 0;
  asio::co_spawn(served, answer_twice(acceptor, tls, connections), asio::detached);
  const Serving serving{served};
  asio::io_context io;
  http::ClientOptions options;
  options.extra_ca_file = test_ca();
  options.resolver = std::make_shared<LoopbackResolver>();
  const http::Client client{options};
  const std::string url = "https://localhost:" + std::to_string(port) + "/v1/x";
  REQUIRE(run(io, read_late(client, post(url))) == "ok");
  REQUIRE(run(io, read_late(client, post(url))) == "ok");
  REQUIRE(connections == 2);
}

TEST_CASE("http::a request that asks to close its connection leaves it out of the pool") {
  const EnvGuard clean({});
  const ScriptedServer server{{std::string{OK_REPLY}, std::string{OK_REPLY}}};
  asio::io_context io;
  const http::Client client;
  http::Request closing = post(server.url());
  closing.headers.insert("connection", "keep-alive, Close");
  const auto results = run(io, exchanges(client, {std::move(closing), post(server.url())}));
  REQUIRE(value_of(results.at(0)).text == "ok");
  REQUIRE(value_of(results.at(1)).text == "ok");
  REQUIRE(server.connections() == 2);
}

TEST_CASE("http::a connection that switched protocols leaves the pool") {
  const EnvGuard clean({});
  const ScriptedServer server{{
      "HTTP/1.1 101 Switching Protocols\r\nconnection: upgrade\r\nupgrade: websocket\r\n\r\n",
      std::string{OK_REPLY},
  }};
  asio::io_context io;
  const http::Client client;
  const auto results = run(io, exchanges(client, {post(server.url()), post(server.url())}));
  REQUIRE(value_of(results.at(0)).status == 101);
  REQUIRE(value_of(results.at(1)).text == "ok");
  REQUIRE(server.connections() == 2);
}

TEST_CASE("http::the pool closes an expired connection while it is not used") {
  asio::io_context io;
  tcp::acceptor acceptor{io, {asio::ip::address_v4::loopback(), 0}};
  auto connection = std::make_unique<http::detail::Connection>(io.get_executor());
  connection->socket.connect(acceptor.local_endpoint());
  connection->key = "http://127.0.0.1";
  tcp::socket peer{io};
  acceptor.accept(peer);
  auto pool = std::make_shared<http::detail::Pool>(100ms);
  pool->put(std::move(connection));
  // No checkout or put after this one: only the idle sweep can close it.
  std::array<char, 1> byte{};
  boost::system::error_code error;
  peer.non_blocking(true);
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  do {
    std::this_thread::sleep_for(10ms);
    std::ignore = peer.read_some(asio::buffer(byte), error);
  } while (error == asio::error::would_block && std::chrono::steady_clock::now() < deadline);
  REQUIRE(error == asio::error::eof);
}

TEST_CASE("http::an absolute host name is verified without its trailing dot") {
  const EnvGuard clean({});
  const FakeProvider fake{
      Value::object({{"rules", Value::array({respond_text("/v1/x", "secure", 1)})}}), true};
  asio::io_context io;
  http::ClientOptions options;
  options.extra_ca_file = test_ca();
  options.resolver = std::make_shared<LoopbackResolver>();
  const http::Client client{options};
  const auto result = run(
      io, exchange(client, post("https://localhost.:" + std::to_string(fake.port()) + "/v1/x")));
  REQUIRE(value_of(result).text == "secure");
}
