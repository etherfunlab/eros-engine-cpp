// SPDX-License-Identifier: MIT
#pragma once

// What the tests of the calls around a reply share: a seeded database with the turn's user message
// `...e1`, the state of a server whose models are a fake provider's, and rules for those models.

#include "app_state.hpp"
#include "log.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/system_error.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <format>
#include <future>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::testing {

inline core::Uuid turn_user() { return store::testing::id("00000000-0000-0000-0000-0000000000c1"); }
inline core::Uuid turn_session() {
  return store::testing::id("00000000-0000-0000-0000-0000000000d1");
}
inline core::Uuid turn_message() {
  return store::testing::id("00000000-0000-0000-0000-0000000000e1");
}

inline constexpr std::string_view kTurnRow =
    "INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
    "('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000d1', 'user', "
    "'hello');";

// The value a temporary holds; a test that finds none fails here.
template <class T> T unwrap(std::optional<T> value) {
  if (!value) {
    throw std::runtime_error("expected a value, found none");
  }
  return *std::move(value);
}

// A rule for `model`, good for every request.
inline core::Value rule_for(std::string_view model, core::Value respond) {
  core::Value out;
  out["match"]["model"] = std::string(model);
  out["times"] = 100;
  out["respond"] = std::move(respond);
  return out;
}

inline core::Value event_chunk(const std::string& data) {
  core::Value out;
  out["data"] = "data: " + data + "\n\n";
  return out;
}

inline core::Value some_usage() {
  return core::Value::parse(R"({"prompt_tokens":1,"completion_tokens":1,"total_tokens":2})");
}

// A piece of a streamed answer, and the `finish_reason` in its frame.
struct Piece {
  std::string text;
  std::optional<std::string> finish = std::nullopt;
};

// `model` streams `pieces`, a frame each; the last one carries the usage and the generation id
// `gen-<model>`. `end` is the fake provider's: without one the stream ends well.
inline core::Value streams(std::string_view model, const std::vector<Piece>& pieces,
                           std::string_view end = "") {
  core::Value respond;
  respond["chunks"] = core::Value::array();
  for (std::size_t i = 0; i < pieces.size(); ++i) {
    const Piece& piece = pieces[i];
    core::Value choice;
    choice["delta"]["content"] = piece.text;
    if (piece.finish) {
      choice["finish_reason"] = *piece.finish;
    }
    core::Value frame;
    frame["choices"] = core::Value::array();
    frame["choices"].push_back(std::move(choice));
    if (i + 1 == pieces.size()) {
      frame["usage"] = some_usage();
      frame["id"] = "gen-" + std::string(model);
      frame["model"] = std::string(model);
    }
    respond["chunks"].push_back(event_chunk(frame.dump()));
  }
  if (end.empty()) {
    respond["chunks"].push_back(event_chunk("[DONE]"));
  } else {
    respond["end"] = std::string(end);
  }
  return rule_for(model, std::move(respond));
}

// `model` answers `text` whole, under the generation id `gen-<model>`.
inline core::Value answers(std::string_view model, std::string_view text,
                           std::string_view finish = "stop") {
  core::Value choice;
  choice["message"]["content"] = std::string(text);
  choice["finish_reason"] = std::string(finish);
  core::Value respond;
  core::Value& body = respond["body"];
  body["id"] = "gen-" + std::string(model);
  body["model"] = std::string(model);
  body["choices"] = core::Value::array();
  body["choices"].push_back(std::move(choice));
  body["usage"] = some_usage();
  return rule_for(model, std::move(respond));
}

// `model` answers every request with `status`.
inline core::Value fails(std::string_view model, int status) {
  core::Value respond;
  core::Value& error = respond["openrouter_error"];
  error["status"] = status;
  error["code"] = status;
  error["message"] = "down";
  return rule_for(model, std::move(respond));
}

// `model` answers with a head and no body: it says nothing more (`stall`), or hangs up (`close`).
inline core::Value answers_nothing(std::string_view model, std::string_view end) {
  core::Value respond;
  respond["chunks"] = core::Value::array();
  respond["end"] = std::string(end);
  return rule_for(model, std::move(respond));
}

// SQL that makes each `write` (INSERT or UPDATE) of `table` that `when` picks out take five
// seconds.
inline std::string slow_write(std::string_view write, std::string_view table,
                              std::string_view when) {
  return std::format(
      "CREATE FUNCTION engine.wait_a_while() RETURNS trigger LANGUAGE plpgsql AS "
      "$$ BEGIN PERFORM pg_sleep(5); RETURN NEW; END $$; CREATE TRIGGER wait_a_while "
      "BEFORE {} ON {} FOR EACH ROW WHEN ({}) EXECUTE FUNCTION engine.wait_a_while();",
      write, table, when);
}

// Returns once a write is in its `slow_write`; fails the test after ten seconds.
inline boost::asio::awaitable<void> until_a_slow_write(store::Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor);
  for (int tries = 0; tries < 1000; ++tries) {
    const bool sleeps = co_await store::testing::scalar<bool>(
        pool, "SELECT EXISTS (SELECT 1 FROM pg_stat_activity WHERE datname = current_database() "
              "AND wait_event = 'PgSleep')");
    if (sleeps) {
      co_return;
    }
    timer.expires_after(std::chrono::milliseconds(10));
    co_await timer.async_wait(boost::asio::use_awaitable);
  }
  FAIL("no slow write began");
}

class FilterTurn {
public:
  // `config` holds the `[tasks.*]` blocks; `sql` runs after the seed.
  FilterTurn(const core::Value& rules, std::string_view config, std::string_view sql = "")
      : provider_(rules), pool_(run(store::testing::seeded_pool(
                              database_.url(), std::string(kTurnRow) + std::string(sql)))),
        state_(provider_state(pool_, provider_, config)) {
    log::init([](std::string_view) { return std::optional<std::string>{}; }, logged_, errors_);
  }

  template <class T> T run(boost::asio::awaitable<T> task) {
    return run_until_done(io_, std::move(task));
  }

  // Cancels `task` during its `slow_write`, and checks that it ends by the exception and logs
  // nothing from then on.
  template <class T> void check_cancelled_in_write(boost::asio::awaitable<T> task) {
    boost::asio::cancellation_signal cancel;
    auto done = boost::asio::co_spawn(
        io_, std::move(task),
        boost::asio::bind_cancellation_slot(cancel.slot(), boost::asio::use_future));
    run(until_a_slow_write(pool_));
    logged_.str("");
    cancel.emit(boost::asio::cancellation_type::terminal);
    while (done.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      io_.run_one();
    }
    CHECK_THROWS_AS(done.get(), boost::system::system_error);
    const std::string logged = logged_.str();
    CAPTURE(logged);
    CHECK(logged.empty());
  }

  // The text of the one value `sql` reads.
  std::string text(std::string sql) {
    return run(store::testing::scalar<std::string>(pool_, std::move(sql)));
  }
  core::Value json(std::string sql) { return core::Value::parse(text(std::move(sql))); }

  // The models asked, in order.
  [[nodiscard]] std::vector<std::string> asked() const {
    std::vector<std::string> out;
    for (const core::Value& request : provider_.requests()) {
      out.push_back(request["body"]["model"].get<std::string>());
    }
    return out;
  }

  // Runs what is spawned until the one value `sql` reads is `expected`; fails after ten seconds.
  void until(const std::string& sql, std::string_view expected) {
    std::string found;
    for (int i = 0; i < 1000; ++i) {
      found = text(sql);
      if (found == expected) {
        return;
      }
      io_.run_for(std::chrono::milliseconds(10));
    }
    CAPTURE(sql, found, expected);
    FAIL("the value never came");
  }

  [[nodiscard]] const llm::testing::FakeProvider& provider() const { return provider_; }
  [[nodiscard]] const AppState& state() const { return state_; }
  [[nodiscard]] const store::Pool& pool() const { return pool_; }
  [[nodiscard]] std::string logged() const { return logged_.str(); }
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
