// SPDX-License-Identifier: MIT
#pragma once

// A server over a seeded database whose models are a fake provider's, for the routes that answer
// as JSON or as a stream.

#include "app_state.hpp"
#include "config/env.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/http_server.hpp"
#include "support/provider_app.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace eros::server::testing {

// The texts of a stream's events, in order.
inline std::vector<std::string> events_of(std::string_view stream) {
  std::vector<std::string> out;
  while (!stream.empty()) {
    const std::size_t end = stream.find("\n\n");
    REQUIRE(end != std::string_view::npos);
    const std::string_view event = stream.substr(0, end);
    if (event != ": ping") {
      REQUIRE(event.starts_with("data: "));
      out.emplace_back(event.substr(6));
    }
    stream.remove_prefix(end + 2);
  }
  return out;
}

class ProviderServer {
public:
  // `tasks` holds the `[tasks.*]` blocks; `sql` runs after the seed of `repo_test.hpp`.
  ProviderServer(const core::Value& script, std::string_view tasks, std::string_view sql = "",
                 const std::shared_ptr<const config::Env>& env = std::make_shared<config::Env>())
      : provider_(script),
        server_(
            [&](store::Pool pool) {
              AppState state = provider_state(std::move(pool), provider_, tasks, env);
              slots_ = state.stream_slots;
              return state;
            },
            sql) {}

  // A JSON `POST` with `user`'s bearer token, on a connection of its own whose answer the caller
  // reads. `headers` are lines ending in CRLF.
  [[nodiscard]] std::unique_ptr<Client> send(std::string_view path, const core::Uuid& user,
                                             std::string_view body,
                                             std::string_view headers = "") const {
    auto client = std::make_unique<Client>(server_.http().port());
    client->send(testing::post(
        path,
        std::format("authorization: Bearer {}\r\ncontent-type: application/json\r\n{}",
                    bearer(user), headers),
        body));
    return client;
  }

  // The whole answer, a stream's body without its chunk framing.
  static Reply read(Client& client) {
    Reply out;
    out.head = without_date(client.read_head());
    out.status = static_cast<unsigned>(std::stoul(out.head.substr(9, 3)));
    if (out.head.contains("transfer-encoding: chunked")) {
      out.body = dechunk(client.read_chunked());
    } else if (const std::size_t at = out.head.find("content-length: "); at != std::string::npos) {
      out.body = client.read(std::stoul(out.head.substr(at + 16)));
    }
    return out;
  }

  [[nodiscard]] Reply post(std::string_view path, const core::Uuid& user, std::string_view body,
                           std::string_view headers = "") const {
    return read(*send(path, user, body, headers));
  }

  [[nodiscard]] Reply get(std::string_view path, const core::Uuid& user) const {
    return server_.call("GET", path, std::format("authorization: Bearer {}\r\n", bearer(user)));
  }

  std::string text(std::string sql) { return server_.text(std::move(sql)); }

  // Waits for the one text `sql` gives to be `expected`; fails the test after ten seconds.
  void until(std::string_view sql, std::string_view expected) {
    std::string found;
    const bool came = in_time([&] {
      found = text(std::string(sql));
      return found == expected;
    });
    INFO(sql << "\n" << found << "\n" << expected);
    REQUIRE(came);
  }

  // The bodies of the provider's requests, oldest first.
  [[nodiscard]] std::vector<core::Value> asked() const {
    std::vector<core::Value> out;
    for (const core::Value& request : provider_.requests()) {
      out.push_back(request["body"]);
    }
    return out;
  }

  // Whether the provider has had `count` requests within ten seconds.
  [[nodiscard]] bool asked_of(std::size_t count) const {
    return in_time([&] { return provider_.requests().size() >= count; });
  }

  // Whether `user` comes to hold no stream slot within ten seconds.
  [[nodiscard]] bool slots_free(const core::Uuid& user) const {
    return in_time([&] { return slots_->try_acquire(user, 1).has_value(); });
  }

  [[nodiscard]] const std::shared_ptr<StreamSlots>& slots() const { return slots_; }

private:
  static bool in_time(const std::function<bool()>& holds) {
    for (int i = 0; i < 400; ++i) {
      if (holds()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  }

  llm::testing::FakeProvider provider_;
  std::shared_ptr<StreamSlots> slots_;
  RouteServer server_;
};

} // namespace eros::server::testing
