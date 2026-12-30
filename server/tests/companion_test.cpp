// SPDX-License-Identifier: MIT
// `POST /comp/chat/start` over a migrated database: the session it resolves or creates, the errors
// it answers with, and which of two faults a request is refused for.

#include "app_state.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/http_server.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <regex>
#include <string>
#include <string_view>

namespace {

namespace asio = boost::asio;
using eros::core::Uuid;
using eros::server::testing::Answer;
using eros::server::testing::bearer;
using eros::server::testing::Client;
using eros::server::testing::post;
using eros::server::testing::post_json;
using eros::server::testing::read_answer;
using eros::server::testing::run_until_done;
using eros::server::testing::test_state;
using eros::server::testing::TestServer;
using eros::store::testing::id;
using eros::store::testing::TestDatabase;

constexpr std::string_view kPath = "/comp/chat/start";

std::string json_head(unsigned status, std::string_view reason, std::size_t length) {
  return std::format("HTTP/1.1 {} {}\r\ncontent-type: application/json\r\ncontent-length: "
                     "{}\r\ndate: <date>\r\n\r\n",
                     status, reason, length);
}

std::string text_head(unsigned status, std::string_view reason, std::size_t length) {
  return std::format("HTTP/1.1 {} {}\r\ncontent-type: text/plain; charset=utf-8\r\ncontent-length: "
                     "{}\r\ndate: <date>\r\n\r\n",
                     status, reason, length);
}

Answer start(const TestServer& server, const Uuid& user, std::string_view body) {
  Client client(server.port());
  client.send(post_json(kPath, user, body));
  return read_answer(client);
}

// The session id of a start answer whose fields are in `StartChatResponse`'s order.
std::string started(const Answer& answer, std::string_view instance, bool is_new) {
  static const std::regex shape(
      R"re(\{"session_id":"([0-9a-f-]{36})","instance_id":"([0-9a-f-]{36})","persona_name":"Aria","is_new":(true|false)\})re");
  std::smatch match;
  REQUIRE(std::regex_match(answer.body, match, shape));
  CHECK(answer.head == json_head(200, "OK", answer.body.size()));
  if (!instance.empty()) {
    CHECK(match[2].str() == instance);
  }
  CHECK(match[3] == (is_new ? "true" : "false"));
  return match[1];
}

} // namespace

TEST_CASE("companion::start_creates_then_resumes", "[db]") {
  const TestDatabase database;
  const TestServer server([&](asio::io_context& io) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto pool = run_until_done(io, eros::store::testing::seeded_pool(database.url(), ""));
    return eros::server::routes::router(test_state(std::move(pool)));
  });

  // A user with no instance of the genome gets one, and a new text session.
  const Uuid newcomer = id("00000000-0000-0000-0000-0000000000c3");
  const Answer first =
      start(server, newcomer, R"({"genome_id":"00000000-0000-0000-0000-0000000000a1"})");
  const std::string session = started(first, "", true);
  const Answer again =
      start(server, newcomer, R"({"genome_id":"00000000-0000-0000-0000-0000000000a1"})");
  CHECK(started(again, "", false) == session);
  CHECK(again.body.substr(0, 90) == first.body.substr(0, 90));

  // An explicit instance resumes its latest session of the channel.
  const Uuid owner = id("00000000-0000-0000-0000-0000000000c1");
  constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b1";
  const Answer text =
      start(server, owner, R"({"instance_id":"00000000-0000-0000-0000-0000000000b1"})");
  CHECK(text.body ==
        R"({"session_id":"00000000-0000-0000-0000-0000000000d1","instance_id":)"
        R"("00000000-0000-0000-0000-0000000000b1","persona_name":"Aria","is_new":false})");
  const Answer voice = start(
      server, owner,
      R"({"instance_id":"00000000-0000-0000-0000-0000000000b1","channel":"voice","is_demo":true})");
  CHECK(started(voice, kInstance, false) == "00000000-0000-0000-0000-0000000000d2");

  // `force_new` skips the resume; `is_demo` lands in the new session's metadata.
  const Answer fresh = start(
      server, owner,
      R"({"instance_id":"00000000-0000-0000-0000-0000000000b1","force_new":true,"is_demo":true})");
  const std::string fresh_id = started(fresh, kInstance, true);
  CHECK(fresh_id != "00000000-0000-0000-0000-0000000000d1");
  // A pool of the test's own, as a pool serves only the context it was built on.
  asio::io_context io;
  const eros::store::Pool pool =
      run_until_done(io, eros::store::build(io.get_executor(), database.url())).value();
  const std::string metadata = run_until_done(
      io, eros::store::testing::scalar<std::string>(
              pool, std::format("SELECT metadata::text FROM engine.chat_sessions WHERE id = '{}'",
                                fresh_id)));
  CHECK(metadata == R"({"is_demo": true})");
  // The resume now finds the newest text session.
  const Answer resumed =
      start(server, owner, R"({"instance_id":"00000000-0000-0000-0000-0000000000b1"})");
  CHECK(started(resumed, kInstance, false) == fresh_id);

  // Errors: upstream's ordinary bodies.
  const auto refused = [&](std::string_view body, unsigned status, std::string_view reason,
                           std::string_view expected) {
    const Answer answer = start(server, owner, body);
    CHECK(answer.body == expected);
    CHECK(answer.head == json_head(status, reason, expected.size()));
  };
  refused(R"({"instance_id":"00000000-0000-0000-0000-0000000000b2"})", 403, "Forbidden",
          R"({"error":"forbidden","message":"forbidden: instance not owned by this user"})");
  refused(R"({"instance_id":"00000000-0000-0000-0000-0000000000ff"})", 404, "Not Found",
          R"({"error":"not_found","message":"not found: instance not found"})");
  refused(R"({"genome_id":"00000000-0000-0000-0000-0000000000ff"})", 404, "Not Found",
          R"({"error":"not_found","message":"not found: genome not found"})");
  refused(
      "{}", 400, "Bad Request",
      R"~({"error":"bad_request","message":"bad request: missing genome_id (or instance_id)"})~");
  // The channel is checked before the instance is looked up.
  refused(R"({"instance_id":"00000000-0000-0000-0000-0000000000ff","channel":"group"})", 400,
          "Bad Request",
          R"({"error":"bad_request","message":"bad request: invalid channel: group"})");
}

// Authentication runs before the handler's extractors, and `Json` checks the content type before
// it reads the body, and reads the body before it decodes it. The route has no path parameter.
TEST_CASE("companion::start_refuses_in_axum_order") {
  const TestServer server(eros::server::routes::router(test_state({})));
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  const std::string token = "authorization: Bearer " + bearer(user) + "\r\n";

  // No token and a bad body: 401 with no body.
  {
    Client client(server.port());
    client.send(post(kPath, "content-type: application/json\r\n", "{"));
    const Answer answer = read_answer(client);
    CHECK(answer.head == "HTTP/1.1 401 Unauthorized\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n");
  }
  // No token and a wrong method: 401, with the route's `allow`.
  {
    Client client(server.port());
    client.send("GET /comp/chat/start HTTP/1.1\r\nhost: localhost\r\n\r\n");
    CHECK(read_answer(client).head ==
          "HTTP/1.1 401 Unauthorized\r\nallow: POST\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n");
  }
  // A wrong content type and a body over the limit: 415, before any of the body is read.
  {
    Client client(server.port());
    client.send(std::format("POST {} HTTP/1.1\r\nhost: localhost\r\n{}content-type: "
                            "text/plain\r\ncontent-length: {}\r\n\r\n",
                            kPath, token, 3U << 20U));
    const Answer answer = read_answer(client);
    constexpr std::string_view kBody = "Expected request with `Content-Type: application/json`";
    CHECK(answer.body == kBody);
    CHECK(answer.head == text_head(415, "Unsupported Media Type", kBody.size()));
  }
  // `application/<x>+json` with parameters is JSON; a body over the limit is then 413.
  {
    Client client(server.port());
    const std::string big((2U << 20U) + 1, ' ');
    client.send(
        post(kPath, token + "content-type: application/vnd.x+json; charset=utf-8\r\n", big));
    const Answer answer = read_answer(client);
    constexpr std::string_view kBody = "Failed to buffer the request body: length limit exceeded";
    CHECK(answer.body == kBody);
    CHECK(answer.head.starts_with("HTTP/1.1 413 Payload Too Large\r\n"));
  }
  // A body serde refuses: 422 with the path, before any database read.
  {
    Client client(server.port());
    client.send(post_json(kPath, user, R"({"is_demo":true,"genome_id":"zz"})"));
    const Answer answer = read_answer(client);
    constexpr std::string_view kBody =
        "Failed to deserialize the JSON body into the target type: genome_id: UUID parsing failed: "
        "invalid character: found `z` at 0 at line 1 column 32";
    CHECK(answer.body == kBody);
    CHECK(answer.head == text_head(422, "Unprocessable Entity", kBody.size()));
  }
  // A content type mime refuses (white space before `;`) is not JSON.
  {
    Client client(server.port());
    client.send(post(kPath, token + "content-type: application/json ;charset=utf-8\r\n", "{}"));
    CHECK(read_answer(client).head.starts_with("HTTP/1.1 415 Unsupported Media Type\r\n"));
  }
}
