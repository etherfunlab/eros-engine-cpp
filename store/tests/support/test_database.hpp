// SPDX-License-Identifier: MIT
#pragma once

// A fresh database for one test, on the server `DATABASE_URL` names. A test without
// `DATABASE_URL` is skipped.

#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/options.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <random>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>

namespace eros::store::testing {

// Runs `task` on `io` until every operation it started has finished. A connection lives on the
// context it was made on, so `io` must outlive every connection `task` makes.
template <class T> T run(boost::asio::io_context& io, boost::asio::awaitable<T> task) {
  auto result = boost::asio::co_spawn(io, std::move(task), boost::asio::use_future);
  io.restart();
  io.run();
  return result.get();
}

// Connects to `options` and runs `sql` as a script.
inline boost::asio::awaitable<std::expected<void, Error>> connect_and_run(ConnectOptions options,
                                                                          std::string sql) {
  auto connection = co_await Connection::connect(std::move(options));
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await execute_script(*connection, std::move(sql));
}

inline std::expected<void, Error> run_script(ConnectOptions options, std::string sql) {
  boost::asio::io_context io;
  return run(io, connect_and_run(std::move(options), std::move(sql)));
}

// Creates `eros_test_<16 hex digits>` with the `vector` extension; drops it, with every session
// still on it, when destroyed.
class TestDatabase {
public:
  TestDatabase() {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read before the test starts any thread.
    const char* url = std::getenv("DATABASE_URL");
    if (url == nullptr) {
      SKIP("DATABASE_URL not set");
    }
    url_ = url;
    auto server = parse_url(url_, process_environment());
    if (!server) {
      throw std::runtime_error("DATABASE_URL: " + to_string(server.error()));
    }
    server_ = std::move(*server);
    std::random_device random;
    const std::uint64_t id = (std::uint64_t{random()} << 32U) | random();
    name_ = std::format("eros_test_{:016x}", id);
    options_ = server_;
    options_.database = name_;
    check(run_script(server_, "CREATE DATABASE " + name_));
    check(run_script(options_, "CREATE EXTENSION IF NOT EXISTS vector"));
  }

  TestDatabase(const TestDatabase&) = delete;
  TestDatabase& operator=(const TestDatabase&) = delete;
  TestDatabase(TestDatabase&&) = delete;
  TestDatabase& operator=(TestDatabase&&) = delete;

  ~TestDatabase() {
    try {
      std::ignore = run_script(server_, "DROP DATABASE IF EXISTS " + name_ + " WITH (FORCE)");
      // NOLINTNEXTLINE(bugprone-empty-catch): a database left behind costs disk, not correctness.
    } catch (...) {
    }
  }

  [[nodiscard]] const std::string& name() const { return name_; }

  // The settings of `DATABASE_URL` with this database.
  [[nodiscard]] const ConnectOptions& options() const { return options_; }

  // `DATABASE_URL` with its path naming this database.
  [[nodiscard]] std::string url() const {
    const auto authority = url_.find("://") + 3;
    const auto path = url_.find_first_of("/?#", authority);
    if (path == std::string::npos) {
      return url_ + "/" + name_;
    }
    const auto rest = url_[path] == '/' ? url_.find_first_of("?#", path) : path;
    return url_.substr(0, path) + "/" + name_ +
           (rest == std::string::npos ? std::string{} : url_.substr(rest));
  }

private:
  static void check(const std::expected<void, Error>& done) {
    if (!done) {
      throw std::runtime_error(to_string(done.error()));
    }
  }

  std::string url_;
  ConnectOptions server_;
  ConnectOptions options_;
  std::string name_;
};

} // namespace eros::store::testing
