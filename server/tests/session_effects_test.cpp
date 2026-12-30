// SPDX-License-Identifier: MIT
// `GET /v2/comp/session/{session_id}/effects`: what is at work on the persona now, and when that
// changes on its own.
#include "app_state.hpp"
#include "support/app_test.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <memory>
#include <regex>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace core = eros::core;
using core::Value;
using eros::llm::model_config::ModelConfig;
using eros::server::AppState;
using eros::server::testing::bearer;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::server::testing::test_state;
using eros::store::testing::at;
using eros::store::testing::id;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kNothing =
    R"({"effects":[],"needs":null,"event":null,"background_event":null,"cycle_event":null,)"
    R"("as_of":"<now>","changes_at":null})";

// A user row `ago` (an interval) with `metadata`.
std::string row(std::string_view ago, std::string_view metadata) {
  return std::format("INSERT INTO engine.chat_messages (session_id, role, content, metadata, "
                     "sent_at) VALUES ('{}', 'user', '', '{}', now() - interval '{}');",
                     kSession, metadata, ago);
}

// An event of the persona's from `start` to `end` (SQL).
std::string event(std::string_view kind, std::string_view start, std::string_view end) {
  return std::format("INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, "
                     "started_at, ends_at) VALUES ('00000000-0000-0000-0000-0000000000b1', '{0}', "
                     "'{1}', '{1}', {2}, {3});",
                     kSession, kind, start, end);
}

std::string art(std::string_view json) {
  return std::format("UPDATE engine.persona_genomes SET art_metadata = '{}';", json);
}

class Effects {
public:
  // `judged`: the deployment runs the LLM judge, without which there are no needs.
  explicit Effects(const std::string& sql, bool judged = true)
      : server_(
            [judged](eros::store::Pool pool) {
              AppState state = test_state(std::move(pool));
              if (judged) {
                state.model_config = std::make_shared<const ModelConfig>(
                    ModelConfig::from_toml_str(
                        "[tasks.pde_decision]\nmodel=\"j\"\nfilter_prompt=\"Decide.\"\n")
                        .value());
              }
              return state;
            },
            sql) {}

  [[nodiscard]] Reply reply(std::string_view session = kSession,
                            std::string_view user = kUser) const {
    return server_.call("GET", std::format("/v2/comp/session/{}/effects", session),
                        std::format("authorization: Bearer {}\r\n", bearer(id(user))));
  }
  // The body of a 200, `as_of` written `<now>`.
  [[nodiscard]] std::string body(std::string_view session = kSession) const {
    const Reply answer = reply(session);
    INFO(answer.body);
    REQUIRE(answer.status == 200);
    static const std::regex as_of(R"re("as_of":"[0-9T:.-]+Z")re");
    REQUIRE(std::regex_search(answer.body, as_of));
    return std::regex_replace(answer.body, as_of, R"("as_of":"<now>")");
  }
  [[nodiscard]] Value json() const { return Value::parse(body()); }

  // Whether `field`'s instant is the one `sql` gives.
  bool is_at(const Value& field, std::string_view sql) {
    return field.is_string() && server_.text(std::format("SELECT ('{}'::timestamptz = ({}))::text",
                                                         field.get<std::string>(), sql)) == "true";
  }
  RouteServer& server() { return server_; }

private:
  RouteServer server_;
};

constexpr std::string_view kRated = "SELECT max(sent_at) FROM engine.chat_messages";

} // namespace

TEST_CASE("session_effects::nothing_at_work", "[db]") {
  CHECK(Effects("").body() == kNothing);
  // A sealed character has no genome, so no traits, habits or cycle either.
  CHECK(Effects("UPDATE engine.persona_instances SET genome_id = NULL, byoc_key = "
                "decode(repeat('00', 32), 'hex') WHERE id = "
                "'00000000-0000-0000-0000-0000000000b1';")
            .body() == kNothing);
}

TEST_CASE("session_effects::the_newest_turn_counts_as_step_one", "[db]") {
  const Effects effects(
      row("3 minutes", R"({"action": {"type": "give", "item": "alcohol", "name": "威士忌",
                           "quantity": 3, "response": "accept"}})") +
      row("2 minutes", "{}") +
      row("1 minute", R"({"action": {"type": "give", "item": "cigarette", "quantity": 1,
                          "response": "accept"}})"));
  CHECK(effects.body() ==
        R"({"effects":[{"item":"cigarette","quantity":1,"level":3,"phase":"peak","step":1,)"
        R"("steps":1},{"item":"alcohol","name":"威士忌","quantity":3,"level":3,"phase":"peak",)"
        R"("step":3,"steps":3}],"needs":null,"event":null,"background_event":null,)"
        R"("cycle_event":null,"as_of":"<now>","changes_at":null})");
}

TEST_CASE("session_effects::both_events_are_listed", "[db]") {
  Effects effects(
      event("business_trip", "now() - interval '2 hours'", "now() + interval '22 hours'") +
      event("away_from_phone", "now() - interval '5 minutes'", "now() + interval '1 hour'"));
  const Value body = effects.json();
  CHECK(body["event"]["kind"] == "away_from_phone");
  CHECK(body["event"]["category"] == "mid");
  CHECK(body["event"]["offline"] == true);
  CHECK(body["event"]["message_id"].is_null());
  CHECK(body["event"]["text"].is_null());
  CHECK(body["background_event"]["kind"] == "business_trip");
  CHECK(body["background_event"]["category"] == "trip");
  CHECK(body["background_event"]["offline"] == false);
  // The foreground ends first.
  CHECK(body["changes_at"] == body["event"]["ends_at"]);
}

// The event a user's action placed points at the message that asked and carries its words.
TEST_CASE("session_effects::an_event_carries_the_words_that_asked", "[db]") {
  Effects effects(
      row("5 minutes", R"({"action": {"type": "custom_together", "text": "放风筝",
                           "response": "accept"}})") +
      event("custom_together", "now() - interval '4 minutes'", "now() + interval '1 hour'") +
      "UPDATE engine.persona_events SET message_id = (SELECT id FROM engine.chat_messages);");
  const Reply reply = effects.reply();
  const Value event = reply.json()["event"];
  INFO(reply.body);
  CHECK(event["text"] == "放风筝");
  CHECK(event["message_id"] == effects.server().text("SELECT id::text FROM engine.chat_messages"));
  CHECK(reply.body.contains(std::format(
      R"("event":{{"kind":"custom_together","category":"{}","offline":{},"started_at":"{}",)"
      R"("ends_at":"{}","message_id":"{}","text":"放风筝"}},"background_event":null)",
      event["category"].get<std::string>(), event["offline"].dump(),
      event["started_at"].get<std::string>(), event["ends_at"].get<std::string>(),
      event["message_id"].get<std::string>())));
}

TEST_CASE("session_effects::out_shopping_is_offline_only_for_a_woman", "[db]") {
  const std::string shopping =
      event("out_shopping", "now() - interval '5 minutes'", "now() + interval '2 hours'");
  CHECK(Effects(art(R"({"gender": "female"})") + shopping).json()["event"]["offline"] == true);
  CHECK(Effects(art(R"({"gender": "male"})") + shopping).json()["event"]["offline"] == false);
  CHECK(Effects(shopping).json()["event"]["offline"] == false);
}

TEST_CASE("session_effects::her_period", "[db]") {
  constexpr std::string_view kStart = "SELECT started_at FROM engine.persona_events WHERE kind = "
                                      "'period'";
  const auto period = [](std::string_view ago) {
    return event("period", std::format("now() - interval '{}'", ago),
                 std::format("now() - interval '{}' + interval '3 days'", ago));
  };
  SECTION("the second one under way") {
    Effects effects(art(R"({"gender": "female", "species": "human"})") + period("28 days 1 hour") +
                    event("long_trip", "now() - interval '2 hours'", "now() + interval '5 days'"));
    const Value body = effects.json();
    CHECK(body["background_event"]["kind"] == "long_trip");
    const Value& cycle = body["cycle_event"];
    CHECK(cycle["kind"] == "period");
    CHECK(cycle["category"] == "body");
    CHECK(cycle["offline"] == false);
    CHECK(cycle["message_id"].is_null());
    CHECK(cycle["text"].is_null());
    CHECK(effects.is_at(cycle["started_at"], std::format("({}) + interval '28 days'", kStart)));
    CHECK(effects.is_at(cycle["ends_at"], std::format("({}) + interval '31 days'", kStart)));
    // It ends before the trip does.
    CHECK(body["changes_at"] == cycle["ends_at"]);
  }
  SECTION("the next one to come") {
    Effects effects(art(R"({"gender": "female"})") + period("10 days"));
    const Value body = effects.json();
    CHECK(body["cycle_event"].is_null());
    CHECK(effects.is_at(body["changes_at"], std::format("({}) + interval '28 days'", kStart)));
  }
  SECTION("none for a man") {
    const Value body = Effects(art(R"({"gender": "male"})") + period("10 days")).json();
    CHECK(body["cycle_event"].is_null());
    CHECK(body["changes_at"].is_null());
  }
}

TEST_CASE("session_effects::needs_are_carried_to_now", "[db]") {
  constexpr std::string_view kLow = R"({"needs": {"social": "low", "emotional": "mid"}})";
  constexpr std::string_view kRest = R"({"needs": {"social": "high", "emotional": "mid"}})";
  const std::string hooked = art(R"({"smoking": true, "alcoholic": true})");

  SECTION("a step taken, and the next") {
    Effects effects(row("13 hours", kLow));
    const std::string body = effects.body();
    CHECK(body.contains(
        R"("needs":{"social":"mid","emotional":"mid","outing":"mid","indulgence":"mid"})"));
    CHECK(effects.is_at(Value::parse(body)["changes_at"],
                        std::format("({}) + interval '24 hours'", kRated)));
  }
  SECTION("a step before the event ends") {
    Effects effects(row("710 minutes", kLow) +
                    event("reading", "now() - interval '5 minutes'", "now() + interval '2 hours'"));
    const Value body = effects.reply().json();
    CHECK(body["event"]["kind"] == "reading");
    CHECK(effects.is_at(body["changes_at"], std::format("({}) + interval '12 hours'", kRated)));
    // Ten minutes away, counted from `as_of`.
    const auto away =
        at(body["changes_at"].get<std::string>()) - at(body["as_of"].get<std::string>());
    CHECK(away > core::Duration::minutes(8));
    CHECK(away <= core::Duration::minutes(10));
  }
  SECTION("at rest") {
    const Value body = Effects(row("10 minutes", kRest)).json();
    CHECK(body["needs"].is_object());
    CHECK(body["changes_at"].is_null());
  }
  SECTION("what she is hooked on, risen") {
    const Value body = Effects(hooked + row("9 hours", kRest)).json();
    CHECK(body["needs"]["indulgence"] == "high");
    CHECK(body["changes_at"].is_null());
  }
  SECTION("what she is hooked on, about to rise") {
    Effects effects(hooked + row("3 hours", kRest));
    const Value body = effects.json();
    CHECK(body["needs"]["indulgence"] == "mid");
    CHECK(effects.is_at(body["changes_at"], std::format("({}) + interval '8 hours'", kRated)));
  }
  SECTION("none without the judge") {
    CHECK(Effects(row("10 minutes", kRest), false).body() == kNothing);
  }
}

TEST_CASE("session_effects::a_date_is_shown_until_settled", "[db]") {
  constexpr std::string_view kSub = "00000000-0000-0000-0000-0000000000d5";
  Effects effects(
      event("on_a_date", "now() - interval '10 minutes'", "now() + interval '50 minutes'") +
      std::format("INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
                  "('{0}', '{1}', '00000000-0000-0000-0000-0000000000b1', 'activity');"
                  "INSERT INTO engine.activities (session_id, sub_session_id, event_id, duration, "
                  "place, content) SELECT '{2}', '{0}', id, 'short', '海边', '散步' FROM "
                  "engine.persona_events;",
                  kSub, kUser, kSession));
  const std::string body = effects.body();
  const Value date = Value::parse(body)["activity"];
  CHECK(date["status"] == "ongoing");
  CHECK(date["sub_session_id"] == kSub);
  CHECK(body.ends_with(std::format(R"(,"activity":{{"id":"{}","sub_session_id":"{}",)"
                                   R"("duration":"short","place":"海边","content":"散步",)"
                                   R"("status":"ongoing","started_at":"{}","ends_at":"{}"}}}})",
                                   date["id"].get<std::string>(), kSub,
                                   date["started_at"].get<std::string>(),
                                   date["ends_at"].get<std::string>())));

  effects.server().run("UPDATE engine.persona_events SET ends_at = now();");
  CHECK(effects.json()["activity"]["status"] == "ended");
  effects.server().run("UPDATE engine.activities SET settled_at = now();");
  CHECK_FALSE(effects.json().contains("activity"));
}

TEST_CASE("session_effects::only_the_owner_of_a_text_session", "[db]") {
  const Effects effects("");
  CHECK(effects.reply(kSession, "00000000-0000-0000-0000-0000000000c2").status == 403);
  CHECK(effects.reply("00000000-0000-0000-0000-0000000000d9").status == 404);
  const Reply voice = effects.reply("00000000-0000-0000-0000-0000000000d2");
  CHECK(voice.status == 409);
  CHECK(voice.json()["code"] == "wrong_channel");
  CHECK(effects.reply("nonsense").status == 400);
}
