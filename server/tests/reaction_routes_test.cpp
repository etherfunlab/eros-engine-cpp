// SPDX-License-Identifier: MIT
// The routes of the user's reaction on a message of hers, and the one of the allowed range.
#include "config/env.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/http_server.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/uuid.hpp"

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace routes = eros::server::routes;
using eros::core::Uuid;
using eros::server::testing::Answer;
using eros::server::testing::bearer;
using eros::server::testing::Client;
using eros::server::testing::read_answer;
using eros::server::testing::run_until_done;
using eros::server::testing::test_state;
using eros::server::testing::TestServer;
using eros::store::testing::id;
using eros::store::testing::TestDatabase;

std::string uid(std::string_view tail) {
  return std::format("00000000-0000-0000-0000-0000000000{}", tail);
}

// The server's configuration with `CHAT_REACTION_EMOJI` set to `emoji`.
std::shared_ptr<const eros::server::config::Env> env_with(std::optional<std::string_view> emoji) {
  auto env = std::make_shared<eros::server::config::Env>();
  env->reaction_emoji = eros::server::reaction::ReactionAllowlist::parse(emoji).value();
  return env;
}

std::string path(std::string_view session, std::string_view message) {
  return std::format("/v2/comp/session/{}/message/{}/reaction", session, message);
}
// The reaction of the message `...e2`, which is hers.
std::string hers() { return path(uid("d1"), uid("e2")); }

Answer send(const TestServer& server, std::string_view method, std::string_view target,
            std::string_view body = "", std::string_view user = "c1") {
  Client client(server.port());
  client.send(std::format("{} {} HTTP/1.1\r\nhost: localhost\r\nauthorization: Bearer {}\r\n"
                          "content-type: application/json\r\ncontent-length: {}\r\n\r\n{}",
                          method, target, bearer(id(uid(user))), body.size(), body));
  return read_answer(client);
}

std::string emoji_body(std::string_view emoji) { return std::format(R"({{"emoji":"{}"}})", emoji); }

void answered(const Answer& answer, std::string_view status, std::string_view body) {
  INFO(answer.body);
  CHECK(answer.head.starts_with(std::format("HTTP/1.1 {} ", status)));
  CHECK(answer.body == body);
}

std::string error_body(std::string_view code, std::string_view message) {
  return std::format(R"({{"error":"{}","message":"{}"}})", code, message);
}

// `...e1` is the user's and `...e2` hers in session `...d1`; `...e3` is hers in `...d2`, and
// `...e4` a member's in the group `...d7`.
std::string messages() {
  return std::format(
      "INSERT INTO engine.chat_sessions (id, user_id, channel) VALUES ('{0}', '{1}', 'group');"
      "INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
      "('{2}', '{6}', 'user', 'x'), ('{3}', '{6}', 'assistant', 'y'), "
      "('{4}', '{7}', 'assistant', 'z'), ('{5}', '{0}', 'assistant', 'g');",
      uid("d7"), uid("c1"), uid("e1"), uid("e2"), uid("e3"), uid("e4"), uid("d1"), uid("d2"));
}

eros::server::http::Router seeded(asio::io_context& io, const TestDatabase& database,
                                  std::optional<std::string_view> emoji = std::nullopt) {
  auto pool = run_until_done(io, eros::store::testing::seeded_pool(database.url(), messages()));
  return routes::router(test_state(std::move(pool), env_with(emoji)));
}

} // namespace

TEST_CASE("reaction_routes::set_replace_and_clear", "[db]") {
  const TestDatabase database;
  const TestServer server([&](asio::io_context& io) { return seeded(io, database); });
  const Answer first = send(server, "PUT", hers(), emoji_body("❤"));
  INFO(first.body);
  CHECK(first.head.starts_with("HTTP/1.1 200 "));
  const std::string head =
      std::format(R"({{"message_id":"{}","emoji":"❤️","reacted_at":"20)", uid("e2"));
  CHECK(first.body.starts_with(head));
  CHECK(first.body.ends_with(R"(Z"})"));
  // The same emoji keeps its time.
  answered(send(server, "PUT", hers(), emoji_body("❤️")), "200", first.body);
  const Answer other = send(server, "PUT", hers(), emoji_body("👍🏽"));
  CHECK(other.body.contains(R"("emoji":"👍🏽")"));
  const std::string history = "/comp/chat/" + uid("d1") + "/history";
  CHECK(send(server, "GET", history).body.contains(R"("reaction":{"emoji":"👍🏽",)"));

  for (int i = 0; i < 2; ++i) {
    const Answer cleared = send(server, "DELETE", hers());
    answered(cleared, "204", "");
    CHECK_FALSE(cleared.head.contains("content-type"));
  }
  CHECK_FALSE(send(server, "GET", history).body.contains("reaction"));
}

// Whether an emoji is valid is said last, and only to the owner of a message of hers.
TEST_CASE("reaction_routes::errors_in_order", "[db]") {
  const TestDatabase database;
  const TestServer server([&](asio::io_context& io) { return seeded(io, database, "👍"); });
  const auto refused = [&](std::string_view session, std::string_view message,
                           std::string_view status, const std::string& body,
                           std::string_view user = "c1") {
    const std::string target = path(uid(session), uid(message));
    answered(send(server, "PUT", target, emoji_body("ok"), user), status, body);
    answered(send(server, "DELETE", target, "", user), status, body);
  };
  refused("ff", "ff", "404", error_body("not_found", "not found: session not found"));
  refused("d7", "ff", "403", error_body("forbidden", "forbidden: not your session"), "c2");
  refused("d7", "ff", "409", error_body("conflict", "conflict: wrong_channel"));
  refused("d1", "ff", "404", error_body("not_found", "not found: no such message"));
  refused("d1", "e3", "404", error_body("not_found", "not found: no such message"));
  refused("d1", "e1", "409", error_body("conflict", "conflict: not an assistant message"));
  for (const std::string_view emoji : {"ok", "", "👍👍", " 👍"}) {
    answered(send(server, "PUT", hers(), emoji_body(emoji)), "400",
             error_body("bad_request", "bad request: emoji must be exactly one standard emoji"));
  }
  answered(send(server, "PUT", hers(), emoji_body("🔥")), "400",
           error_body("bad_request", "bad request: emoji is not allowed on this deployment"));
  CHECK(send(server, "PUT", hers(), emoji_body("👍🏿")).body.contains(R"("emoji":"👍🏿")"));
}

TEST_CASE("reaction_routes::the_path_then_the_body_before_the_session") {
  const TestServer server(routes::router(test_state({})));
  const std::string bad_path =
      "Invalid URL: Cannot parse `session_id` with value `x`: UUID parsing "
      "failed: invalid character: found `x` at 0";
  answered(send(server, "PUT", path("x", "y"), "{"), "400", bad_path);
  answered(send(server, "DELETE", path("x", "y")), "400", bad_path);
  const auto body = [&](std::string_view text) {
    return send(server, "PUT", path(uid("ff"), uid("ff")), text);
  };
  answered(body("{}"), "422",
           "Failed to deserialize the JSON body into the target type: missing field `emoji` at "
           "line 1 column 2");
  answered(body(R"({"emoji":null})"), "422",
           "Failed to deserialize the JSON body into the target type: emoji: invalid type: null, "
           "expected a string at line 1 column 13");
}

TEST_CASE("reaction_routes::the_allowed_range") {
  const auto listed = [](std::optional<std::string_view> emoji) {
    const TestServer server(routes::router(test_state({}, env_with(emoji))));
    return send(server, "GET", "/v2/comp/reactions").body;
  };
  CHECK(listed(std::nullopt) == R"({"allowed":null})");
  CHECK(listed("👍🏽, ❤") == R"({"allowed":["👍","❤️"]})");
}

TEST_CASE("reaction_routes::another_method") {
  const TestServer server(routes::router(test_state({})));
  CHECK(send(server, "GET", path(uid("d1"), uid("e2"))).head.contains("\r\nallow: PUT,DELETE\r\n"));
}
