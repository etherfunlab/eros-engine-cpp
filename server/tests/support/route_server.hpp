// SPDX-License-Identifier: MIT
#pragma once

// A server over a seeded database, and a pool of the test's own to look into the database with.

#include "app_state.hpp"
#include "config/env.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/http_server.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/io_context.hpp>

#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::testing {

struct Reply {
  unsigned status = 0;
  std::string head;
  std::string body;

  // The body as JSON; `null` when it is empty.
  [[nodiscard]] core::Value json() const {
    return body.empty() ? core::Value(nullptr) : core::Value::parse(body);
  }
};

// One request on a connection of its own. `headers` are lines ending in CRLF.
inline Reply call(const TestServer& server, std::string_view method, std::string_view path,
                  std::string_view headers = "", std::string_view body = "") {
  Client client(server.port());
  const std::string length =
      body.empty() ? std::string{} : std::format("content-length: {}\r\n", body.size());
  client.send(std::format("{} {} HTTP/1.1\r\nhost: localhost\r\n{}{}\r\n{}", method, path, headers,
                          length, body));
  Answer answer = read_answer(client);
  const unsigned status = static_cast<unsigned>(std::stoul(answer.head.substr(9, 3)));
  return Reply{.status = status, .head = std::move(answer.head), .body = std::move(answer.body)};
}

class RouteServer {
public:
  // `make` builds the server's state over its pool; `sql` runs after the seed of `repo_test.hpp`.
  explicit RouteServer(const std::function<AppState(store::Pool)>& make, std::string_view sql = "")
      : server_([&](boost::asio::io_context& io) {
          const std::string more(sql);
          // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads
          // as uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
          auto pool = run_until_done(io, store::testing::seeded_pool(database_.url(), more));
          return routes::router(make(std::move(pool)));
        }),
        pool_(run_until_done(io_, store::build(io_.get_executor(), database_.url())).value()) {}
  explicit RouteServer(const std::shared_ptr<const config::Env>& env, std::string_view sql = "")
      : RouteServer([&env](store::Pool pool) { return test_state(std::move(pool), env); }, sql) {}

  [[nodiscard]] const TestServer& http() const { return server_; }
  [[nodiscard]] Reply call(std::string_view method, std::string_view path,
                           std::string_view headers = "", std::string_view body = "") const {
    return testing::call(server_, method, path, headers, body);
  }

  // The database's, for a connection beside the pool.
  [[nodiscard]] std::string url() const { return database_.url(); }

  // The one text a query gives.
  std::string text(std::string sql) {
    return run_until_done(io_, store::testing::scalar<std::string>(pool_, std::move(sql)));
  }
  void run(std::string sql) {
    run_until_done(io_, store::testing::run_script(pool_, std::move(sql)));
  }

private:
  // The database outlives the server, whose connections it would otherwise cut.
  store::testing::TestDatabase database_;
  TestServer server_;
  boost::asio::io_context io_;
  store::Pool pool_;
};

} // namespace eros::server::testing
