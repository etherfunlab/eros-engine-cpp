// SPDX-License-Identifier: MIT
#pragma once

// What the tests of the calls around a reply share: a seeded database with the turn's user message
// `...e1`, the state of a server whose models are a fake provider's, and rules for those models.

#include "app_state.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>

#include <cstddef>
#include <optional>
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

inline core::Value script(const std::vector<core::Value>& rules) {
  core::Value out;
  out["rules"] = core::Value::array();
  for (const core::Value& rule : rules) {
    out["rules"].push_back(rule);
  }
  return out;
}

class FilterTurn {
public:
  // `config` holds the `[tasks.*]` blocks; `sql` runs after the seed.
  FilterTurn(const core::Value& rules, std::string_view config, std::string_view sql = "")
      : provider_(rules), pool_(run(store::testing::seeded_pool(
                              database_.url(), std::string(kTurnRow) + std::string(sql)))),
        state_(provider_state(pool_, provider_, config)) {}

  template <class T> T run(boost::asio::awaitable<T> task) {
    return run_until_done(io_, std::move(task));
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

  [[nodiscard]] const llm::testing::FakeProvider& provider() const { return provider_; }
  [[nodiscard]] const AppState& state() const { return state_; }
  boost::asio::io_context& io() { return io_; }

private:
  store::testing::TestDatabase database_;
  llm::testing::FakeProvider provider_;
  boost::asio::io_context io_;
  store::Pool pool_;
  AppState state_;
};

} // namespace eros::server::testing
