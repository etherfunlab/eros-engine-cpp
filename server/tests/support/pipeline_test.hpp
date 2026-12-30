// SPDX-License-Identifier: MIT
#pragma once

// What the tests of the background pipelines share: a seeded database, a scripted provider and a
// state over both, and the rules of the script.

#include "app_state.hpp"
#include "config/env.hpp"
#include "log.hpp"
#include "support/app_test.hpp"
#include "support/background.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::testing {

// ─── The provider's script ─────────────────────────────────────────────────────────────────────

// A completion of `model` that says `content`, with `finish_reason` when it is not empty.
inline core::Value completion(std::string_view model, std::string_view content,
                              std::string_view generation, std::string_view finish_reason = "") {
  core::Value choice = core::Value::object();
  choice["message"]["role"] = "assistant";
  choice["message"]["content"] = content;
  if (!finish_reason.empty()) {
    choice["finish_reason"] = finish_reason;
  }
  core::Value body = core::Value::object();
  body["id"] = generation;
  body["model"] = model;
  body["choices"] = core::Value::array({choice});
  return body;
}

// The rule by which the provider's next `times` answers to `model` are `respond`.
inline core::Value answers(std::string_view model, core::Value respond, int times = 1) {
  core::Value rule = core::Value::object();
  rule["match"]["model"] = model;
  rule["times"] = times;
  rule["respond"] = std::move(respond);
  return rule;
}

inline core::Value says(std::string_view model, std::string_view content,
                        std::string_view generation, int times = 1) {
  core::Value respond = core::Value::object();
  respond["body"] = completion(model, content, generation);
  return answers(model, std::move(respond), times);
}

// `says`, `delay` after the request.
inline core::Value says_late(std::string_view model, std::string_view content,
                             std::string_view generation, std::chrono::milliseconds delay) {
  core::Value chunk = core::Value::object();
  chunk["delay_ms"] = delay.count();
  chunk["data"] = completion(model, content, generation).dump();
  core::Value respond = core::Value::object();
  respond["chunks"] = core::Value::array({chunk});
  return answers(model, std::move(respond));
}

// `model` refuses the next `times` requests with a 400.
inline core::Value refuses(std::string_view model, int times = 100) {
  return answers(model,
                 core::Value::parse(
                     R"({"openrouter_error":{"status":400,"code":400,"message":"no such model"}})"),
                 times);
}

// SQL for a trigger that runs `body` at `when`, such as `AFTER INSERT ON <table> FOR EACH ROW`.
inline std::string trigger(std::string_view when, std::string_view body) {
  return std::format("CREATE FUNCTION engine.meddle() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN "
                     "{} RETURN NEW; END $$; CREATE TRIGGER meddle {} EXECUTE FUNCTION "
                     "engine.meddle();",
                     body, when);
}

// ─── The state ─────────────────────────────────────────────────────────────────────────────────

class Bench {
public:
  // `models` is the model configuration beside the provider's and the embedding's sections. `sql`
  // runs on the seeded database.
  Bench(const core::Value& rules, std::string_view models, std::string_view sql = "",
        const config::Env& env = {})
      : provider_(rules),
        pool_(run_until_done(io_, store::testing::seeded_pool(database_.url(), std::string(sql)))),
        state_(provider_state(pool_, provider_, models, std::make_shared<config::Env>(env))) {
    log::init([](std::string_view) { return std::optional<std::string>{}; }, logged_, errors_);
  }

  // Runs `task` on a strand, as a spawned task runs.
  template <class T> T run(boost::asio::awaitable<T> task) {
    return run_until_done(io_, boost::asio::co_spawn(boost::asio::make_strand(io_), std::move(task),
                                                     boost::asio::use_awaitable));
  }

  void sql(std::string text) {
    run_until_done(io_, store::testing::run_script(pool_, std::move(text)));
  }
  std::string text(std::string query) {
    return run_until_done(io_, store::testing::scalar<std::string>(pool_, std::move(query)));
  }

  // How often `model` was asked.
  [[nodiscard]] std::int64_t asked(std::string_view model) const {
    const auto requests = provider_.requests();
    return std::ranges::count_if(requests, [model](const core::Value& request) {
      return request["body"].contains("model") && request["body"]["model"] == model;
    });
  }

  // Waits until `model` has been asked `times` times.
  boost::asio::awaitable<void> when_asked(std::string model, std::int64_t times = 1) const {
    for (int i = 0; i < 1000; ++i) {
      if (asked(model) >= times) {
        co_return;
      }
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
      // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      co_await store::testing::pause();
    }
    throw std::runtime_error("the model was never asked");
  }

  // Runs `sql` once `model` has been asked, while its answer is out.
  boost::asio::awaitable<void> meanwhile(std::string model, std::string sql) const {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await when_asked(std::move(model));
    co_await store::testing::run_script(pool_, std::move(sql));
  }

  [[nodiscard]] const llm::testing::FakeProvider& provider() const { return provider_; }
  [[nodiscard]] std::string logged() const { return logged_.str(); }
  [[nodiscard]] const AppState& state() const { return state_; }
  [[nodiscard]] const store::Pool& pool() const { return pool_; }

private:
  std::ostringstream logged_;
  std::ostringstream errors_;
  store::testing::TestDatabase database_;
  llm::testing::FakeProvider provider_;
  boost::asio::io_context io_;
  store::Pool pool_;
  AppState state_;
};

} // namespace eros::server::testing
