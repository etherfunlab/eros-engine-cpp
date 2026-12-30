// SPDX-License-Identifier: MIT
#pragma once

// What the tests of a side call share: a migrated database with the repository tests' seed, the
// fake provider with one rule per model, and the server state over both.

#include "app_state.hpp"
#include "log.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::testing {

inline constexpr std::string_view kSideSession = "00000000-0000-0000-0000-0000000000d1";
inline constexpr std::string_view kSideInstance = "00000000-0000-0000-0000-0000000000b1";

// The provider's rule that gives every call to `model` this `respond`.
inline core::Value responding(std::string_view model, core::Value respond) {
  core::Value out = core::Value::parse(R"({"match":{},"times":100})");
  out["match"]["model"] = model;
  out["respond"] = std::move(respond);
  return out;
}

// `model` answers `content` under the generation id `generation`.
inline core::Value answers(std::string_view model, std::string_view generation,
                           std::string_view content) {
  core::Value respond = core::Value::parse(
      R"({"body":{"model":"served/model","choices":[{"message":{"role":"assistant"},
      "finish_reason":"stop"}],"usage":{"total_tokens":10}}})");
  respond["body"]["id"] = generation;
  respond["body"]["choices"][0]["message"]["content"] = content;
  return responding(model, std::move(respond));
}

// `model` refuses every call with a 500.
inline core::Value fails(std::string_view model) {
  return responding(
      model,
      core::Value::parse(R"({"openrouter_error":{"status":500,"code":500,"message":"down"}})"));
}

// `model` never finishes its answer.
inline core::Value stalls(std::string_view model) {
  return responding(model, core::Value::parse(R"({"chunks":[{"data":"{"}],"end":"stall"})"));
}

inline core::Value rules_of(const std::vector<core::Value>& rules) {
  core::Value out = core::Value::parse(R"({"rules":[]})");
  for (const core::Value& rule : rules) {
    out["rules"].push_back(rule);
  }
  return out;
}

template <class T> boost::asio::awaitable<T> on_own_strand(boost::asio::awaitable<T> task) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await boost::asio::this_coro::executor;
  co_return co_await boost::asio::co_spawn(boost::asio::make_strand(executor), std::move(task),
                                           boost::asio::use_awaitable);
}

class SideCall {
public:
  SideCall(const std::vector<core::Value>& rules, std::string_view tasks, std::string sql)
      : provider_(rules_of(rules)),
        pool_(run_until_done(io_, store::testing::seeded_pool(database_.url(), std::move(sql)))),
        state_(provider_state(pool_, provider_, tasks)) {
    log::init([](std::string_view) { return std::optional<std::string>{}; }, logged_, errors_);
  }

  template <class T> T run(boost::asio::awaitable<T> task) {
    return run_until_done(io_, on_own_strand(std::move(task)));
  }

  // The seed's persona, its card replaced by `art`.
  core::CompanionPersona persona(std::string_view art) {
    const auto read =
        run(store::repo::persona::load_companion(pool_, store::testing::id(kSideInstance)));
    core::CompanionPersona out = store::testing::must(read.value());
    out.genome.art_metadata = core::Value::parse(art);
    return out;
  }

  // The one text `sql` returns.
  std::string text(std::string sql) {
    return run_until_done(io_, store::testing::scalar<std::string>(pool_, std::move(sql)));
  }
  void sql(std::string script) {
    run_until_done(io_, store::testing::run_script(pool_, std::move(script)));
  }

  // The user messages of the calls to `model`.
  [[nodiscard]] std::vector<std::string> payloads_to(std::string_view model) const {
    std::vector<std::string> out;
    for (const core::Value& request : provider_.requests()) {
      if (request["body"]["model"] == model) {
        out.push_back(request["body"]["messages"][1]["content"].get<std::string>());
      }
    }
    return out;
  }
  [[nodiscard]] std::vector<core::Value> requests() const { return provider_.requests(); }
  [[nodiscard]] std::string logged() const { return logged_.str(); }
  [[nodiscard]] const AppState& state() const { return state_; }
  [[nodiscard]] const store::Pool& pool() const { return pool_; }
  boost::asio::io_context& io() { return io_; }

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
