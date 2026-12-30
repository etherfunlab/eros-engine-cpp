// SPDX-License-Identifier: MIT
// `POST /comp/chat/{session_id}/message/stream` on a BYOC instance: the turn runs on the card the
// request carries, and the opened card stays in memory: no row, error body or log line has it.
#include "app_state.hpp"
#include "byoc.hpp"
#include "config/env.hpp"
#include "log.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"
#include "support/sealed_card.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using eros::core::Value;
using eros::llm::testing::FakeProvider;
using eros::server::config::Env;
using eros::server::testing::bearer;
using eros::server::testing::card_json;
using eros::server::testing::provider_state;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::server::testing::seal;
using eros::store::testing::id;

using Key = std::array<std::uint8_t, 32>;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kGenomeSession = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d3";
constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b3";
constexpr std::string_view kSecret = "byoc-0123456789abcdef0123456789abcdef";
constexpr std::string_view kClient = "client-message-00000000001";
constexpr std::array<std::string_view, 3> kMarkers{"BYOC-NAME-MARKER", "BYOC-SYSTEM-MARKER",
                                                   "BYOC-ITEM-MARKER"};

Key key_of(std::uint8_t byte) {
  Key key{};
  key.fill(byte);
  return key;
}

// The BYOC instance `kInstance`, whose key is 32 times 0x07, and its text session.
std::string seed() {
  return std::format(
      "INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES ('{0}', '{1}', "
      "decode(repeat('07', 32), 'hex')); INSERT INTO engine.chat_sessions (id, user_id, "
      "instance_id, "
      "channel) VALUES ('{2}', '{1}', '{0}', 'text');",
      kInstance, kUser, kSession);
}

// A card with a marker in each field.
std::string marker_card(const Key& key) {
  return seal(key, card_json(kMarkers[0], kMarkers[1],
                             Value{{"possessions", Value::array({kMarkers[2]})}}));
}

std::string body_with(const std::string& character, std::string_view more = "") {
  return std::format(R"({{"content":"hi","client_msg_id":"{}","character":"{}"{}}})", kClient,
                     character, more);
}

// The system prompts of the streamed calls `provider` got.
std::vector<std::string> system_prompts(const FakeProvider& provider) {
  std::vector<std::string> out;
  for (const Value& request : provider.requests()) {
    const Value& body = request["body"];
    if (body.contains("stream") && body["stream"] == true) {
      out.push_back(body["messages"][0]["content"]);
    }
  }
  return out;
}

class ByocServer {
public:
  explicit ByocServer(std::shared_ptr<Env> env = std::make_shared<Env>(),
                      const Value& rules = Value::parse(R"({"rules":[]})"), bool enabled = true)
      : provider_(rules), server_(
                              [&](eros::store::Pool pool) {
                                if (enabled) {
                                  env->byoc_caller_secret = std::string(kSecret);
                                }
                                return provider_state(std::move(pool), provider_,
                                                      eros::server::testing::kOneModel, env);
                              },
                              seed()) {}

  // `more` holds further header lines.
  [[nodiscard]] Reply send(std::string_view body, std::string_view session = kSession,
                           std::string_view secret = kSecret, std::string_view more = "") const {
    std::string headers =
        std::format("authorization: Bearer {}\r\ncontent-type: application/json\r\n{}",
                    bearer(id(kUser)), more);
    if (!secret.empty()) {
      headers += std::format("x-byoc-caller-secret: {}\r\n", secret);
    }
    return server_.call("POST", std::format("/comp/chat/{}/message/stream", session), headers,
                        body);
  }

  // The queue row's status once the turn is over, or after ten seconds.
  std::string settled() {
    std::string status;
    for (int i = 0; i < 400; ++i) {
      status = server_.text("SELECT coalesce(string_agg(status, ','), 'none') FROM "
                            "engine.chat_turn_queue");
      if (status != "claimed") {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return status;
  }

  // Every row the engine reads back to drive the session.
  std::string at_rest() {
    return server_.text(std::format(
        "SELECT coalesce(string_agg(t, ' '), '') FROM ("
        "SELECT row_to_json(m)::text AS t FROM engine.chat_messages m WHERE m.session_id = '{0}' "
        "UNION ALL SELECT row_to_json(q)::text FROM engine.chat_turn_queue q WHERE q.session_id = "
        "'{0}' UNION ALL SELECT row_to_json(p)::text FROM engine.persona_instances p WHERE "
        "p.owner_uid = '{1}' UNION ALL SELECT row_to_json(i)::text FROM "
        "engine.persona_instance_items i JOIN engine.persona_instances p ON p.id = i.instance_id "
        "WHERE p.owner_uid = '{1}') s",
        kSession, kUser));
  }

  // The system prompt of the call for her reply; empty without one.
  [[nodiscard]] std::string prompted() const {
    const std::vector<std::string> prompts = system_prompts(provider_);
    return prompts.empty() ? std::string() : prompts.front();
  }

  [[nodiscard]] const FakeProvider& provider() const { return provider_; }
  RouteServer& server() { return server_; }

private:
  FakeProvider provider_;
  RouteServer server_;
};

void check_no_marker(std::string_view text) {
  INFO(text);
  for (const std::string_view marker : kMarkers) {
    CHECK_FALSE(text.contains(marker));
  }
}

} // namespace

TEST_CASE("byoc_turn::a_turn_runs_on_the_card_and_keeps_none", "[db]") {
  std::ostringstream lines;
  // Everything the server can log.
  eros::server::log::init(
      [](std::string_view name) {
        return name == "RUST_LOG" ? std::optional<std::string>("trace") : std::nullopt;
      },
      lines, std::cerr);
  {
    ByocServer byoc;
    const std::string card = marker_card(key_of(7));
    const Reply reply = byoc.send(body_with(card));
    INFO(reply.body);
    REQUIRE(reply.status == 200);
    CHECK(reply.body.contains(R"("type":"final")"));
    CHECK(byoc.prompted().contains("BYOC-SYSTEM-MARKER"));
    CHECK(byoc.prompted().contains("BYOC-ITEM-MARKER"));

    CHECK(byoc.settled() == "done");
    const std::string at_rest = byoc.at_rest();
    CHECK(at_rest.contains(kClient));
    CHECK(at_rest.contains(R"("role":"assistant")"));
    check_no_marker(at_rest);
    CHECK_FALSE(at_rest.contains(card));

    // The same send again is answered from what is stored, on the card as well.
    const Reply replayed = byoc.send(body_with(card));
    CHECK(replayed.status == 200);
    CHECK(replayed.body.contains(R"("type":"final")"));
  }
  eros::server::log::init([](std::string_view) { return std::optional<std::string>{}; }, std::cerr,
                          std::cerr);
  CHECK_FALSE(lines.str().empty());
  check_no_marker(lines.str());
}

// The provider fails with a message that quotes nothing of the request; the turn outlives its time.
TEST_CASE("byoc_turn::a_failed_turn_keeps_no_card", "[db]") {
  auto env = std::make_shared<Env>();
  env->chat_queue.generation_timeout = std::chrono::seconds(3);
  ByocServer byoc(env, Value::parse(R"~({"rules":[{"match":{"path":"/api/v1/chat/completions"},
    "respond":{"chunks":[{"delay_ms":8000,"data":"data: [DONE]\n\n"}]}}]})~"));
  const Reply reply = byoc.send(body_with(marker_card(key_of(7))));
  INFO(reply.body);
  CHECK(reply.status == 200);
  CHECK(reply.body.contains(R"("code":"generation_timeout")"));
  check_no_marker(reply.body);
  CHECK(byoc.settled() == "failed");
  // The card reached the call that failed.
  CHECK(byoc.prompted().contains("BYOC-SYSTEM-MARKER"));
  const std::string at_rest = byoc.at_rest();
  CHECK(at_rest.contains(kClient));
  CHECK(at_rest.contains("system_error"));
  check_no_marker(at_rest);
}

TEST_CASE("byoc_turn::refusals_write_nothing_and_quote_no_card", "[db]") {
  ByocServer byoc;
  const auto refused = [&](const Reply& reply, unsigned status, std::string_view code,
                           std::string_view message) {
    INFO(reply.body);
    CHECK(reply.status == status);
    CHECK(reply.json()["code"] == code);
    CHECK(reply.json()["message"] == message);
    check_no_marker(reply.body);
    CHECK(byoc.server().text("SELECT ((SELECT count(*) FROM engine.chat_messages) + (SELECT "
                             "count(*) FROM engine.chat_turn_queue))::text") == "0");
  };
  const std::string card = marker_card(key_of(7));
  constexpr std::string_view kPlain =
      R"({"content":"hi","client_msg_id":"client-message-00000000001"})";

  refused(byoc.send(kPlain), 400, "invalid_payload", "character is required for a BYOC instance");
  refused(byoc.send(body_with(card), kGenomeSession), 400, "invalid_payload",
          "character is only accepted for a BYOC instance");
  refused(byoc.send(body_with(marker_card(key_of(8)))), 403, "byoc_card_rejected",
          "character does not open under this instance's key");
  refused(byoc.send(body_with(card), kSession, ""), 403, "byoc_forbidden",
          "byoc caller secret missing or wrong");
  refused(byoc.send(body_with(card, R"(,"action":{"type":"date","duration":"short",)"
                                    R"("place":"海边","content":"吃饭"})")),
          400, "byoc_unsupported", "date invitations does not serve a BYOC instance");

  // A card that opens and does not read names no field of it.
  const std::string unknown_field =
      seal(key_of(7), R"({"spec":"eros-character","spec_version":"1","data":{"name":)"
                      R"("BYOC-NAME-MARKER","system_prompt":"p","BYOC-ITEM-MARKER":1}})");
  refused(byoc.send(body_with(unknown_field)), 400, "invalid_payload",
          "character: unknown field in data");

  // An archived instance is none.
  byoc.server().run("UPDATE engine.persona_instances SET status = 'archived' WHERE id = "
                    "'00000000-0000-0000-0000-0000000000b3'");
  const Reply archived = byoc.send(body_with(card));
  CHECK(archived.status == 404);
  check_no_marker(archived.body);
  CHECK(byoc.provider().requests().empty());
}

// The missing feature is told before the kind of the instance.
TEST_CASE("byoc_turn::a_deployment_without_byoc", "[db]") {
  const ByocServer off(std::make_shared<Env>(), Value::parse(R"({"rules":[]})"), false);
  const Reply reply = off.send(body_with(marker_card(key_of(7))), kGenomeSession);
  CHECK(reply.status == 403);
  CHECK(reply.body == R"({"code":"byoc_forbidden","message":"byoc is not enabled on this )"
                      R"(deployment","user_message":"请求无效"})");
}

// The operator who sets `PROMPT_LOG_DIR` gets the prompt of a BYOC turn as of any other.
TEST_CASE("byoc_turn::the_prompt_log_holds_the_prompt_as_sent", "[db]") {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      std::format("byoc-prompt-log-{}",
                  std::chrono::steady_clock::now().time_since_epoch().count());
  auto env = std::make_shared<Env>();
  env->prompt_log_dir = dir.string();
  std::string logged;
  {
    ByocServer byoc(env);
    REQUIRE(byoc.send(body_with(marker_card(key_of(7)))).status == 200);
    for (int i = 0; i < 400 && !logged.contains("BYOC-ITEM-MARKER"); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
      if (!std::filesystem::exists(dir)) {
        continue;
      }
      for (const auto& file : std::filesystem::directory_iterator(dir)) {
        std::ifstream in(file.path());
        logged.assign(std::istreambuf_iterator<char>(in), {});
      }
    }
  }
  CHECK(logged.contains("BYOC-SYSTEM-MARKER"));
  std::filesystem::remove_all(dir);
}

// The user's own model gets the card's prompt, and the platform's is not asked for the reply.
TEST_CASE("byoc_turn::on_the_users_own_provider", "[db]") {
  constexpr std::string_view kByokSecret = "byok-0123456789abcdef0123456789abcdef";
  const FakeProvider own(Value::parse(R"({"rules":[]})"));
  auto env = std::make_shared<Env>();
  env->byok_caller_secret = std::string(kByokSecret);
  env->byok_allow_private_network = true;
  ByocServer byoc(env);
  const std::string block = std::format(
      R"(,"byok":{{"providers":{{"mine":{{"chat":"{}/v1/chat/completions","api_key":"sk-own"}}}},)"
      R"("model":"gpt-x@mine"}})",
      own.base_url());
  const Reply reply = byoc.send(body_with(marker_card(key_of(7)), block), kSession, kSecret,
                                std::format("x-byok-caller-secret: {}\r\n", kByokSecret));
  INFO(reply.body);
  CHECK(reply.status == 200);
  CHECK(reply.body.contains(R"("type":"final")"));
  CHECK(byoc.settled() == "done");
  const auto streamed = system_prompts(own);
  REQUIRE(streamed.size() == 1);
  CHECK(streamed[0].contains("BYOC-SYSTEM-MARKER"));
  CHECK(system_prompts(byoc.provider()).empty());
  check_no_marker(byoc.at_rest());
}
