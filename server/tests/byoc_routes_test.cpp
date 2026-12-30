// SPDX-License-Identifier: MIT
// `POST /v2/comp/byoc/init` and `/create`: who is admitted, which keys make an instance, and which
// of two faults a request is refused for.

#include "byoc.hpp"
#include "config/env.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/http_server.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <memory>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace byoc = eros::server::byoc;
using eros::core::Uuid;
using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::bearer;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::server::testing::test_state;
using eros::server::testing::TestServer;
using eros::store::testing::id;
using eros::store::testing::must;

constexpr std::string_view kInit = "/v2/comp/byoc/init";
constexpr std::string_view kCreate = "/v2/comp/byoc/create";
constexpr std::string_view kSecret = "byoc-0123456789abcdef0123456789abcdef";
constexpr std::string_view kSuper = "super-0123456789abcdef0123456789abcdef";

std::shared_ptr<Env> byoc_env() {
  auto env = std::make_shared<Env>();
  env->byoc_caller_secret = std::string{kSecret};
  env->super_secret = std::string{kSuper};
  return env;
}

Uuid user(char digit) { return id(std::string{"00000000-0000-0000-0000-0000000000c"} + digit); }

// A JSON request of `who`, with `secret` as the caller's unless it is empty.
std::string headers_of(const Uuid& who, std::string_view secret) {
  return std::format("authorization: Bearer {}\r\ncontent-type: application/json\r\n{}",
                     bearer(who),
                     secret.empty() ? "" : std::format("x-byoc-caller-secret: {}\r\n", secret));
}

// The body of a pre-error of these routes.
std::string refusal(std::string_view code, std::string_view message) {
  return std::format(R"({{"code":"{}","message":"{}","user_message":"请求无效"}})", code, message);
}

std::string not_enabled() {
  return refusal("byoc_forbidden", "byoc is not enabled on this deployment");
}
std::string wrong_secret() {
  return refusal("byoc_forbidden", "byoc caller secret missing or wrong");
}
std::string not_issued_to_user() {
  return refusal("byoc_forbidden", "key was not issued to this user");
}
std::string malformed() {
  return refusal("invalid_payload", "key and ticket must be base64url of 32 bytes each");
}

// What `init` answers `who`, which is also the body of `create`.
std::string issued(const RouteServer& server, const Uuid& who, std::string_view secret = kSecret) {
  const Reply reply = server.call("POST", kInit, headers_of(who, secret));
  static const std::regex shape(
      R"re(\{"key":"[A-Za-z0-9_-]{43}","ticket":"[A-Za-z0-9_-]{43}"\})re");
  INFO(reply.body);
  CHECK(reply.status == 200);
  REQUIRE(std::regex_match(reply.body, shape));
  return reply.body;
}

Reply create(const RouteServer& server, const Uuid& who, std::string_view body,
             std::string_view secret = kSecret) {
  return server.call("POST", kCreate, headers_of(who, secret), body);
}

std::string with(const std::string& body, const char* field, const std::string& value) {
  Value changed = Value::parse(body);
  changed[field] = value;
  return changed.dump();
}

constexpr const char* kCount = "SELECT count(*)::text FROM engine.persona_instances WHERE "
                               "byoc_key IS NOT NULL";

} // namespace

TEST_CASE("byoc_routes::init_then_create_makes_an_instance", "[db]") {
  RouteServer server(byoc_env());
  const std::string body = issued(server, user('1'));
  CHECK(server.text(kCount) == "0");

  const Reply first = create(server, user('1'), body);
  CHECK(first.status == 200);
  const std::string instance = first.json().at("instance_id").get<std::string>();
  CHECK(first.body == std::format(R"({{"instance_id":"{}"}})", instance));
  const auto key = byoc::b64_decode(Value::parse(body)["key"].get<std::string>());
  std::string hex;
  for (const char c : must(key)) {
    hex += std::format("{:02x}", static_cast<std::uint8_t>(c));
  }
  const auto row = [&] {
    return server.text(std::format("SELECT concat_ws('|', genome_id IS NULL, encode(byoc_key, "
                                   "'hex'), owner_uid, status) FROM engine.persona_instances WHERE "
                                   "id = '{}'",
                                   instance));
  };
  CHECK(row() == std::format("t|{}|{}|active", hex, user('1').to_string()));

  // The same key gives the same instance, set back to active when it was archived. A padding
  // encoder's output is the same key and ticket.
  server.run("UPDATE engine.persona_instances SET status = 'archived'");
  Value padded = Value::parse(body);
  for (Value& text : padded) {
    text = text.get<std::string>() + "=";
  }
  CHECK(create(server, user('1'), padded.dump()).body == first.body);
  CHECK(row() == std::format("t|{}|{}|active", hex, user('1').to_string()));
  CHECK(server.text(kCount) == "1");
}

TEST_CASE("byoc_routes::create_refuses_keys_the_engine_did_not_issue", "[db]") {
  RouteServer server(byoc_env());
  const std::string body = issued(server, user('1'));
  const auto not_issued = [&](const Uuid& who, std::string_view sent,
                              std::string_view secret = kSecret) {
    const Reply reply = create(server, who, sent, secret);
    CHECK(reply.status == 403);
    CHECK(reply.body == not_issued_to_user());
  };
  const std::string zeros = byoc::b64_encode(std::vector<std::uint8_t>(32));
  not_issued(user('1'), with(body, "ticket", zeros));
  not_issued(user('1'), with(body, "key", zeros));
  not_issued(user('2'), body);
  // The key the caller presented signs the ticket, so another admitted key does not redeem it.
  not_issued(user('1'), body, kSuper);
  const std::string by_super = issued(server, user('1'), kSuper);
  not_issued(user('1'), by_super);
  CHECK(server.text(kCount) == "0");
  CHECK(create(server, user('1'), by_super, kSuper).status == 200);
  CHECK(create(server, user('1'), body).status == 200);
  CHECK(server.text(kCount) == "2");
}

TEST_CASE("byoc_routes::refused_in_upstreams_order") {
  const TestServer on(eros::server::routes::router(test_state({}, byoc_env())));
  const TestServer off(eros::server::routes::router(test_state({})));
  const std::string bytes = byoc::b64_encode(std::vector<std::uint8_t>(32, 1));
  const std::string body = std::format(R"({{"key":"{0}","ticket":"{0}"}})", bytes);
  const auto call = [](const TestServer& server, std::string_view path, std::string_view secret,
                       std::string_view sent) {
    return eros::server::testing::call(server, "POST", path, headers_of(user('1'), secret), sent);
  };
  for (const std::string_view path : {kInit, kCreate}) {
    CHECK(call(off, path, kSecret, body).body == not_enabled());
    CHECK(call(on, path, "", body).body == wrong_secret());
    const Reply wrong = call(on, path, "not-the-deployments-secret-0123456789", body);
    CHECK(wrong.status == 403);
    CHECK(wrong.body == wrong_secret());
    CHECK(eros::server::testing::call(on, "POST", path, "", body).status == 401);
  }

  // A body that does not decode comes before the secret, the secret before what the values are.
  const auto undecodable = [&](std::string_view sent, unsigned status, std::string_view text) {
    const Reply reply = call(on, kCreate, "wrong", sent);
    CHECK(reply.status == status);
    CHECK(reply.body == text);
  };
  undecodable(R"({"key":"a","x":1})", 422,
              "Failed to deserialize the JSON body into the target type: x: unknown field `x`, "
              "expected `key` or `ticket` at line 1 column 14");
  undecodable(R"({"key":"a"})", 422,
              "Failed to deserialize the JSON body into the target type: missing field `ticket` "
              "at line 1 column 11");
  CHECK(call(on, kCreate, "wrong", R"({"key":"!","ticket":"!"})").body == wrong_secret());
  const std::string short_one = byoc::b64_encode(std::vector<std::uint8_t>(31));
  const std::string long_one = byoc::b64_encode(std::vector<std::uint8_t>(33));
  for (const std::string& bad : {std::string{"!!"}, std::string{}, short_one, long_one}) {
    for (const char* field : {"key", "ticket"}) {
      const Reply reply = call(on, kCreate, kSecret, with(body, field, bad));
      CHECK(reply.status == 400);
      CHECK(reply.body == malformed());
    }
  }
}
