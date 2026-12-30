// SPDX-License-Identifier: MIT
// `POST /v2/comp/session/{session_id}/message/async`: what it stores and answers, and what it
// refuses.
#include "config/env.hpp"
#include "support/app_test.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace {

using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::bearer;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::store::testing::id;

std::string uid(std::string_view tail) {
  return std::format("00000000-0000-0000-0000-0000000000{}", tail);
}

Reply send(const RouteServer& server, std::string_view body, std::string_view session = "d1") {
  return server.call("POST", std::format("/v2/comp/session/{}/message/async", uid(session)),
                     std::format("authorization: Bearer {}\r\ncontent-type: application/json\r\n",
                                 bearer(id(uid("c1")))),
                     body);
}

// A `client_msg_id` of its own for every `n`.
std::string client_msg_id(int n) { return std::format("client-message-{:011}", n); }

// A send of `content` under `client_msg_id(n)`; `more` is members to add, each after a comma.
std::string body(std::string_view content, int n, std::string_view more = "") {
  return std::format(R"({{"content":"{}","client_msg_id":"{}"{}}})", content, client_msg_id(n),
                     more);
}

void answered(const Reply& reply, unsigned status, std::string_view outcome,
              std::string_view message) {
  CAPTURE(reply.body);
  CHECK(reply.status == status);
  CHECK(reply.body == std::format(R"({{"status":"{}","user_message_id":"{}"}})", outcome, message));
}

void refused(const Reply& reply, unsigned status, std::string_view code, std::string_view message) {
  CAPTURE(reply.body);
  CHECK(reply.status == status);
  CHECK(reply.json()["code"] == code);
  CHECK(reply.json()["message"] == message);
}

// The messages and the queue rows there are.
constexpr const char* kFootprint =
    "SELECT concat_ws('|', (SELECT count(*) FROM engine.chat_messages), (SELECT count(*) FROM "
    "engine.chat_turn_queue))";

std::string user_row(int n) {
  return std::format("SELECT id::text FROM engine.chat_messages WHERE client_msg_id = '{}'",
                     client_msg_id(n));
}

} // namespace

TEST_CASE("companion_async::a_send_is_queued_with_its_params", "[db]") {
  RouteServer server(std::make_shared<Env>());
  const Reply reply =
      send(server, body("hi", 1,
                        R"(,"tier":"gold","user_timezone":" Asia/Tokyo ","user_country":"JP",)"
                        R"("outfit":" 红色旗袍 ","user_gender":"female","reply_to_message_id":)"
                        R"("00000000-0000-0000-0000-0000000000ee","action":{"type":"hug"})"));
  answered(reply, 202, "queued", server.text(user_row(1)));
  CHECK(server.text("SELECT concat_ws('|', status, attempts, claimed_at IS NULL, user_id, "
                    "session_id) FROM engine.chat_turn_queue") ==
        std::format("pending|0|t|{}|{}", uid("c1"), uid("d1")));
  CHECK(Value::parse(server.text("SELECT params::text FROM engine.chat_turn_queue")) ==
        Value::parse(R"({"action":{"type":"hug"},"affinity_scope":null,"audit":null,"image":null,)"
                     R"("image_url":null,"memory_scope":null,"outfit":"红色旗袍",)"
                     R"("prompt_traits":null,)"
                     R"("reply_to_message_id":"00000000-0000-0000-0000-0000000000ee",)"
                     R"("tier":"gold","user_country":"JP","user_gender":"female",)"
                     R"("user_region":null,"user_timezone":"Asia/Tokyo"})"));
  const Value metadata =
      Value::parse(server.text("SELECT metadata::text FROM engine.chat_messages"));
  CHECK(metadata["user_timezone"] == "Asia/Tokyo");
  CHECK(metadata["user_country"] == "JP");
  CHECK(metadata["outfit"] == "红色旗袍");
  CHECK(metadata["reply_to_error"] == "not_found");
}

TEST_CASE("companion_async::a_repeated_send_gives_its_outcome", "[db]") {
  RouteServer server(std::make_shared<Env>());
  REQUIRE(send(server, body("hi", 1)).status == 202);
  const std::string message = server.text(user_row(1));
  answered(send(server, body("hi", 1)), 202, "already_queued", message);
  server.run("UPDATE engine.chat_turn_queue SET status = 'claimed'");
  answered(send(server, body("hi", 1)), 202, "already_queued", message);
  server.run("UPDATE engine.chat_turn_queue SET status = 'failed'");
  answered(send(server, body("hi", 1)), 200, "failed", message);
  server.run(std::format("INSERT INTO engine.chat_messages (session_id, role, content, "
                         "user_message_id) VALUES ('{}', 'assistant', 'here', '{}'); UPDATE "
                         "engine.chat_turn_queue SET status = 'done';",
                         uid("d1"), message));
  answered(send(server, body("hi", 1)), 200, "already_completed", message);
  CHECK(server.text(kFootprint) == "2|1");
}

TEST_CASE("companion_async::a_session_holds_no_more_than_the_cap", "[db]") {
  auto env = std::make_shared<Env>();
  env->chat_queue.pending_cap = 2;
  RouteServer server(env);
  CHECK(send(server, body("one", 1)).status == 202);
  CHECK(send(server, body("two", 2)).status == 202);
  const Reply third = send(server, body("three", 3));
  refused(third, 429, "rate_limited", "per-session pending cap reached (2)");
  CHECK(third.json()["user_message"] == "请求过多，请稍后再试");
  // One it holds already is no more.
  CHECK(send(server, body("two", 2)).json()["status"] == "already_queued");
  CHECK(server.text(kFootprint) == "2|2");
}

TEST_CASE("companion_async::what_the_worker_could_not_drive_is_refused", "[db]") {
  RouteServer server(
      std::make_shared<Env>(),
      std::format("INSERT INTO engine.persona_instances (id, owner_uid, byoc_key) VALUES ('{0}', "
                  "'{1}', decode(repeat('ab', 32), 'hex')); INSERT INTO engine.chat_sessions (id, "
                  "user_id, instance_id, channel) VALUES ('{2}', '{1}', '{0}', 'text'), ('{3}', "
                  "'{4}', '{5}', 'text');",
                  uid("b5"), uid("c1"), uid("d5"), uid("d6"), uid("c2"), uid("b2")));
  const std::string_view byok =
      R"(,"byok":{"providers":{"p":{"chat":"https://x.example/v1","api_key":"k"}},"model":"m@p"})";
  // BYOK is refused before the card, and both before what else is wrong.
  refused(send(server, body("", 1, std::string(byok) + R"(,"character":"sealed")")), 400,
          "invalid_payload", "byok is not accepted on the async endpoint");
  refused(send(server, body("", 1, R"(,"character":"sealed")")), 400, "invalid_payload",
          "character is not accepted on the async endpoint");
  refused(send(server, body("", 1)), 422, "unprocessable", "content must not be empty");
  refused(send(server, body("hi", 1, R"(,"image":{"force":true})")), 422, "unprocessable",
          "image.force requires [tasks.chat_image_prompt_compose] to be configured");
  CHECK(send(server, body("hi", 1, R"(,"prompt_traits":[{"tag":"","text":"x"}])")).status == 400);
  refused(send(server, body("hi", 1), "d5"), 400, "byoc_unsupported",
          "the async send route does not serve a BYOC instance");
  refused(send(server, body("hi", 1), "d2"), 409, "wrong_channel",
          "session is a voice-channel session");
  refused(send(server, body("hi", 1), "d6"), 403, "session_forbidden",
          "session not owned by JWT user");
  refused(send(server, body("hi", 1), "ff"), 404, "session_not_found", "session not found");
  server.run("UPDATE engine.persona_instances SET status = 'archived'");
  const Reply archived = send(server, body("hi", 1));
  CHECK(archived.status == 404);
  CHECK(archived.body == R"({"error":"not_found","message":"not found: instance not found"})");
  CHECK(server.text(kFootprint) == "0|0");
}

TEST_CASE("companion_async::a_date_takes_its_own_sends_alone", "[db]") {
  RouteServer server(
      std::make_shared<Env>(),
      std::format("INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES "
                  "('{0}', '{1}', '{2}', 'activity'); INSERT INTO engine.persona_events (id, "
                  "instance_id, session_id, event_key, kind, started_at, ends_at) VALUES ('{4}', "
                  "'{2}', '{3}', 'activity:1', 'on_a_date', now(), now() + interval '1 hour'); "
                  "INSERT INTO engine.activities (session_id, sub_session_id, event_id, duration, "
                  "place, content) VALUES ('{3}', '{0}', '{4}', 'short', '海边', '看日落');",
                  uid("d9"), uid("c1"), uid("b1"), uid("d1"), uid("a9")));
  refused(send(server, body("hi", 1)), 409, "activity_in_progress",
          "a date of this persona is in progress");
  CHECK(server.text(kFootprint) == "0|0");
  CHECK(send(server, body("hi", 1), "d9").status == 202);
}
