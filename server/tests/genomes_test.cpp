// SPDX-License-Identifier: MIT
// `POST /svc/v1/genomes` and `PUT /svc/v1/genomes/{id}`: what a card writes, and that no refusal
// quotes it.

#include "config/env.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/http_server.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::server::testing::test_state;
using eros::server::testing::TestServer;

constexpr std::string_view kPath = "/svc/v1/genomes";
constexpr std::string_view kSecret = "9876543210fedcba9876543210fedcba";
constexpr std::string_view kAdmin = "admin-0123456789abcdef0123456789abcdef";
constexpr std::string_view kId = "00000000-0000-0000-0000-00000000aa01";
// Placed in card text that must never come back in a response.
constexpr const char* kMarker = "zz-card-marker-4f1c";

std::shared_ptr<Env> genome_env() {
  auto env = std::make_shared<Env>();
  env->genome_write_secret = std::string{kSecret};
  return env;
}

std::string headers_of(std::string_view secret) {
  return std::format("content-type: application/json\r\nx-genome-write-secret: {}\r\n", secret);
}

Value card_of(std::string_view name, std::string_view system_prompt) {
  return Value{
      {"spec", "eros-character"},
      {"spec_version", "1.1"},
      {
          "data",
          {
              {"name", name},
              {"system_prompt", system_prompt},
              {"tip_personality", "shy"},
              {"art_metadata", {{"hair", "red"}, {"age", 27}}},
          },
      },
  };
}

std::string body_of(const Value& card, std::string_view with_id = "") {
  Value body = Value::object();
  if (!with_id.empty()) {
    body["id"] = with_id;
  }
  body["card"] = card;
  return body.dump();
}

// A card whose text, written again, is `size` bytes.
Value card_of_size(std::size_t size) {
  const std::size_t base = card_of("Big", "").dump().size();
  return card_of("Big", std::string(size - base, 'a'));
}

std::string bad_request(std::string_view message) {
  return Value{{"error", "bad_request"}, {"message", "bad request: " + std::string{message}}}
      .dump();
}

std::string row_of(RouteServer& server, std::string_view id) {
  return server.text(std::format("SELECT concat_ws('|', name, system_prompt, "
                                 "COALESCE(tip_personality, '-'), art_metadata) FROM "
                                 "engine.persona_genomes WHERE id = '{}'",
                                 id));
}

} // namespace

TEST_CASE("genomes::create", "[db]") {
  RouteServer server(genome_env());
  const auto create = [&](const std::string& body) {
    return server.call("POST", kPath, headers_of(kSecret), body);
  };
  // Without an id the database makes one.
  const Reply minted = create(body_of(card_of("Nova", "you are Nova")));
  CHECK(minted.status == 201);
  const std::string id = minted.json().at("id").get<std::string>();
  CHECK(minted.body == std::format(R"({{"id":"{}"}})", id));
  CHECK(row_of(server, id) == R"(Nova|you are Nova|shy|{"age": 27, "hair": "red"})");

  // With one, the row has it; a card without the optional fields leaves them empty.
  const Value bare = Value::parse(
      R"({"spec":"eros-character","spec_version":"1","data":{"name":"Echo","system_prompt":"sp"}})");
  const Reply given = create(body_of(bare, kId));
  CHECK(given.status == 201);
  CHECK(given.body == std::format(R"({{"id":"{}"}})", kId));
  CHECK(row_of(server, kId) == "Echo|sp|-|{}");

  // The same id again answers 200 and writes nothing, whatever the card.
  const Reply again = create(body_of(card_of("Second", "second prompt"), kId));
  CHECK(again.status == 200);
  CHECK(again.body == given.body);
  CHECK(row_of(server, kId) == "Echo|sp|-|{}");

  // The limit is on the card, not on the request, which may hold white space.
  std::string at = body_of(card_of_size(65'536));
  at.insert(at.size() - 1, 1000, ' ');
  CHECK(create(at).status == 201);
}

TEST_CASE("genomes::update", "[db]") {
  RouteServer server(genome_env());
  const auto update = [&](std::string_view id, const Value& card) {
    return server.call("PUT", std::format("{}/{}", kPath, id), headers_of(kSecret), body_of(card));
  };
  REQUIRE(
      server.call("POST", kPath, headers_of(kSecret), body_of(card_of("Old", "old"), kId)).status ==
      201);
  const std::string created_at =
      "SELECT created_at::text FROM engine.persona_genomes WHERE name = ";
  const std::string before = server.text(created_at + "'Old'");
  Value next = card_of("New", "new");
  next["data"].erase("tip_personality");
  next["data"]["art_metadata"] = nullptr;
  const Reply reply = update(kId, next);
  CHECK(reply.head == "HTTP/1.1 204 No Content\r\ndate: <date>\r\n\r\n");
  CHECK(row_of(server, kId) == "New|new|-|{}");
  CHECK(server.text(created_at + "'New'") == before);

  const Reply missing = update("00000000-0000-0000-0000-00000000aa02", next);
  CHECK(missing.status == 404);
  CHECK(missing.body == R"({"error":"not_found","message":"not found: genome"})");
}

// None of these reaches the database.
TEST_CASE("genomes::refusals_never_quote_the_request") {
  const TestServer server(eros::server::routes::router(test_state({}, genome_env())));
  const std::string by_id = std::format("{}/{}", kPath, kId);
  const std::vector<std::pair<std::string_view, std::string>> targets{
      {"POST", std::string{kPath}},
      {"PUT", by_id},
  };
  const auto refused = [&](const std::string& body, std::string_view message) {
    for (const auto& [method, path] : targets) {
      const Reply reply =
          eros::server::testing::call(server, method, path, headers_of(kSecret), body);
      INFO(method << " " << body.substr(0, 200));
      CHECK(reply.status == 400);
      CHECK(reply.body == bad_request(message));
    }
  };

  constexpr std::string_view kBody = "body must be a JSON object of the documented fields";
  const Value good = card_of("Nova", "sp");
  Value unknown = Value{{"card", good}};
  unknown[kMarker] = 1;
  for (const std::string& body : {
           unknown.dump(),
           Value{{"id", kMarker}, {"card", good}}.dump(),
           std::format(R"({{"id":"{}"}})", kId),
           Value::array({kMarker}).dump() + "x",
           std::format(R"({{"card": {})", kMarker),
           std::string{"{}"},
           std::string{},
       }) {
    refused(body, kBody);
  }
  // An update takes no id; a body of another type or over 2 MiB has the same answer.
  const auto body_refused = [&](std::string_view method, const std::string& path,
                                const std::string& headers, const std::string& body) {
    CHECK(eros::server::testing::call(server, method, path, headers, body).body ==
          bad_request(kBody));
  };
  body_refused("PUT", by_id, headers_of(kSecret), body_of(good, kId));
  body_refused("POST", std::string{kPath}, std::format("x-genome-write-secret: {}\r\n", kSecret),
               body_of(good));
  body_refused("POST", std::string{kPath}, headers_of(kSecret), std::string((2U << 20U) + 1, ' '));

  Value top = card_of("Nova", kMarker);
  top[kMarker] = kMarker;
  refused(body_of(top), "unknown top-level field");
  Value field = card_of("Nova", kMarker);
  field["data"][kMarker] = kMarker;
  refused(body_of(field), "unknown field in data");
  Value spec = card_of("Nova", kMarker);
  spec["spec"] = kMarker;
  refused(body_of(spec), "spec must be \"eros-character\"");
  Value tip = card_of("Nova", kMarker);
  tip["data"]["tip_personality"] = Value::array({kMarker});
  refused(body_of(tip), "data.tip_personality must be a string or null");
  refused(body_of(card_of("   ", kMarker)), "data.name must be a non-blank string");
  refused(body_of(kMarker), "not a JSON object");
  refused(body_of(nullptr), "not a JSON object");
  refused(body_of(card_of_size(65'537)), "card exceeds 64 KiB");

  // A NUL anywhere in the card, a key included.
  constexpr std::string_view kNul = "card contains a NUL character";
  const std::string nul{"zz\0zz", 5};
  refused(body_of(card_of(nul, "sp")), kNul);
  refused(body_of(card_of("Nova", nul)), kNul);
  tip["data"]["tip_personality"] = nul;
  refused(body_of(tip), kNul);
  Value art = good;
  art["data"]["art_metadata"] = Value{{"look", {{"tags", Value::array({"ok", nul})}}}};
  refused(body_of(art), kNul);
  art["data"]["art_metadata"] = Value{{"look", Value::object()}};
  art["data"]["art_metadata"]["look"][nul] = "ok";
  refused(body_of(art), kNul);
}

TEST_CASE("genomes::admission_comes_first") {
  const TestServer server(eros::server::routes::router(test_state({}, genome_env())));
  const std::string bad_id = std::format("{}/{}", kPath, kMarker);
  const std::string good = body_of(card_of("Nova", "sp"));
  constexpr std::string_view kForbidden =
      R"({"error":"forbidden","message":"forbidden: genome write secret missing or wrong"})";
  for (const std::string& body : {good, std::string{"not json at all"}}) {
    for (const std::string& headers : {
             std::string{"content-type: application/json\r\n"},
             headers_of("wrong"),
             headers_of(""),
             std::format("content-type: application/json\r\nx-user-erase-secret: {}\r\n", kSecret),
         }) {
      const Reply post = eros::server::testing::call(server, "POST", kPath, headers, body);
      CHECK(post.status == 403);
      CHECK(post.body == kForbidden);
      CHECK(eros::server::testing::call(server, "PUT", bad_id, headers, body).body == kForbidden);
    }
  }
  // Then the id, then the body.
  const Reply id = eros::server::testing::call(server, "PUT", bad_id, headers_of(kSecret), "{");
  CHECK(id.status == 400);
  CHECK(id.body == bad_request("id must be a uuid"));

  // Without a key the paths are not there; a master key mounts them and is admitted.
  const auto status = [&](std::shared_ptr<const Env> env, std::string_view secret,
                          std::string_view body) {
    const TestServer other(eros::server::routes::router(test_state({}, std::move(env))));
    return eros::server::testing::call(other, "POST", kPath, headers_of(secret), body).status;
  };
  CHECK(status(std::make_shared<Env>(), kSecret, good) == 404);
  auto admin = std::make_shared<Env>();
  admin->admin_secret = std::string{kAdmin};
  CHECK(status(admin, kAdmin, "{") == 400);
  CHECK(status(admin, kSecret, "{") == 403);
}
