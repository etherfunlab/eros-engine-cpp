// SPDX-License-Identifier: MIT
#pragma once

// What the tests of the world's sweepers share: an enrolled owner with two personas over a migrated
// database, the fake provider that answers their models, and the log.

#include "app_state.hpp"
#include "config/env.hpp"
#include "log.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <chrono>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::testing {

// The owner of `kAria` (`SEED`'s genome) and `kRin`.
inline constexpr std::string_view kOwner = "00000000-0000-0000-0000-0000000000c1";
inline constexpr std::string_view kAria = "00000000-0000-0000-0000-0000000000b1";
inline constexpr std::string_view kRin = "00000000-0000-0000-0000-0000000000b3";

inline constexpr std::string_view kWorldModels = R"(
[tasks.world_director]
model = "fake/director"
filter_prompt = "direct"
[tasks.world_stories_director]
model = "fake/stories"
filter_prompt = "live"
[tasks.world_comment]
model = "fake/comment"
filter_prompt = "comment"
[tasks.world_reply]
model = "fake/reply"
filter_prompt = "reply"
)";

// The second persona, the enrollment with every flag on, the state row and a worldview.
inline constexpr std::string_view WORLD_SEED = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt)
VALUES ('00000000-0000-0000-0000-0000000000a3', 'Rin', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid, created_at) VALUES
  ('00000000-0000-0000-0000-0000000000b3', '00000000-0000-0000-0000-0000000000a3',
   '00000000-0000-0000-0000-0000000000c1', now() + interval '1 second');
INSERT INTO engine.world_enrollments (owner_uid, town_enabled, stories_enabled)
VALUES ('00000000-0000-0000-0000-0000000000c1', true, true);
INSERT INTO engine.world_states (owner_uid, seed, digests, worldview_set_at)
VALUES ('00000000-0000-0000-0000-0000000000c1', '{}', '{}', now() - interval '1 day');
INSERT INTO engine.world_worldviews (owner_uid, content)
VALUES ('00000000-0000-0000-0000-0000000000c1', '现代都市');
)";

// The value `value` holds; a test that finds none fails here.
template <class T> T take(std::optional<T> value) {
  if (!value) {
    throw std::runtime_error("expected a value, found none");
  }
  return *std::move(value);
}

// The rule that answers every call of `model` with `content`, `delay` after the request.
inline core::Value answer_rule(std::string_view model, std::string_view content,
                               std::chrono::milliseconds delay = {}) {
  core::Value body = core::Value::parse(
      R"({"choices":[{"message":{"role":"assistant"},"finish_reason":"stop"}],
          "usage":{"prompt_tokens":7,"completion_tokens":3,"total_tokens":10}})");
  body["id"] = std::string("gen-") + std::string(model);
  body["model"] = model;
  body["choices"][0]["message"]["content"] = content;
  core::Value out = core::Value::parse(R"({"match":{},"times":100,"respond":{"chunks":[{}]}})");
  out["match"]["model"] = model;
  out["respond"]["chunks"][0]["data"] = body.dump();
  out["respond"]["chunks"][0]["delay_ms"] = delay.count();
  return out;
}

inline core::Value script_of(const std::vector<core::Value>& rules) {
  core::Value out = core::Value::parse(R"({"rules":[]})");
  for (const core::Value& rule : rules) {
    out["rules"].push_back(rule);
  }
  return out;
}

// The data of a payload: header, blank line, pretty JSON, blank line, rules.
inline core::Value data_of(std::string_view payload) {
  const std::size_t from = payload.find("\n\n") + 2;
  return core::Value::parse(payload.substr(from, payload.find("\n\n", from) - from));
}

// A server's state over a database that holds `SEED`, `WORLD_SEED` and `sql`, and a provider that
// answers by `rules`.
class World {
public:
  explicit World(const std::vector<core::Value>& rules, std::string_view sql = "",
                 const config::Env& env = config::Env(), std::string_view models = kWorldModels)
      : provider_(script_of(rules)) {
    log::init([](std::string_view) { return std::optional<std::string>{}; }, logged_, errors_);
    state_ = provider_state(
        run_until_done(io_, store::testing::seeded_pool(database_.url(), std::string(WORLD_SEED) +
                                                                             std::string(sql))),
        provider_, models, std::make_shared<config::Env>(env));
  }

  boost::asio::io_context& io() { return io_; }
  [[nodiscard]] const AppState& state() const { return store::testing::must(state_); }
  [[nodiscard]] store::Pool pool() const { return state().pool; }

  template <class T> T run(boost::asio::awaitable<T> task) {
    return run_until_done(io_, std::move(task));
  }

  // The outcome of `task`, with `during` run while the provider holds the first call back.
  template <class T>
  T run_while_answering(boost::asio::awaitable<T> task, const std::function<void()>& during) {
    auto result = boost::asio::co_spawn(io_, std::move(task), boost::asio::use_future);
    io_.restart();
    run_until([this] { return !provider_.requests().empty(); });
    during();
    io_.restart();
    while (result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      io_.run_one();
    }
    return result.get();
  }

  // Runs the context until `done`; throws after ten seconds.
  void run_until(const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done()) {
      if (std::chrono::steady_clock::now() > deadline) {
        throw std::runtime_error("the context ran for ten seconds in vain");
      }
      io_.restart();
      io_.run_for(std::chrono::milliseconds(20));
    }
  }

  void sql(std::string text) { run(store::testing::run_script(pool(), std::move(text))); }
  template <class T> T one(std::string text) {
    return run(store::testing::scalar<T>(pool(), std::move(text)));
  }

  [[nodiscard]] std::vector<core::Value> requests() const { return provider_.requests(); }
  // The user message of the `n`th request.
  [[nodiscard]] std::string payload(std::size_t n) const {
    return provider_.requests().at(n)["body"]["messages"][1]["content"].get<std::string>();
  }
  [[nodiscard]] std::string log() const { return logged_.str(); }

private:
  std::ostringstream logged_;
  std::ostringstream errors_;
  store::testing::TestDatabase database_;
  llm::testing::FakeProvider provider_;
  boost::asio::io_context io_;
  std::optional<AppState> state_;
};

} // namespace eros::server::testing
