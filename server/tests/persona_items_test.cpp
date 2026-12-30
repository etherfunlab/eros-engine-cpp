// SPDX-License-Identifier: MIT
// A persona's items: the genome's presets and the instance's own rows, adding one and deleting one.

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

namespace {

using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::bearer;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::store::testing::id;

constexpr std::string_view kItems = "/v2/comp/instance/00000000-0000-0000-0000-0000000000b1/items";
constexpr std::string_view kByocItems =
    "/v2/comp/instance/00000000-0000-0000-0000-0000000000b9/items";
constexpr std::string_view kNoInstance =
    R"({"error":"not_found","message":"not found: no such instance"})";
constexpr std::string_view kNotYours =
    R"({"error":"forbidden","message":"forbidden: not your data"})";

Reply ask(const RouteServer& server, std::string_view method, std::string_view path,
          std::string_view body = "", std::string_view user = "c1") {
  const auto caller = id(std::format("00000000-0000-0000-0000-0000000000{}", user));
  return server.call(
      method, path,
      "authorization: Bearer " + bearer(caller) + "\r\ncontent-type: application/json\r\n", body);
}

void refused(const Reply& reply, unsigned status, std::string_view body) {
  CHECK(reply.status == status);
  CHECK(reply.body == body);
}

// Presets on the genome, two rows of `b1` and a BYOC instance `b9` of the same user.
constexpr std::string_view kSeed = R"(
UPDATE engine.persona_genomes SET art_metadata =
  '{"wardrobe": ["白色开衫", " ", 5, "白色开衫"], "possessions": ["a \"lamp\""]}';
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key)
VALUES ('00000000-0000-0000-0000-0000000000b9', '00000000-0000-0000-0000-0000000000c1',
        decode(repeat('ab', 32), 'hex'));
INSERT INTO engine.chat_messages (id, session_id, role, content)
VALUES ('00000000-0000-0000-0000-000000000071', '00000000-0000-0000-0000-0000000000d1', 'user', 'x');
INSERT INTO engine.persona_instance_items
  (id, instance_id, kind, name, source, user_message_id, created_at) VALUES
  ('00000000-0000-0000-0000-000000000001', '00000000-0000-0000-0000-0000000000b1', 'item', 'ring',
   'gift', '00000000-0000-0000-0000-000000000071', '2026-12-01T10:00:00Z'),
  ('00000000-0000-0000-0000-000000000002', '00000000-0000-0000-0000-0000000000b1', 'clothing',
   '白色开衫', 'caller', NULL, '2026-12-01T10:00:00.5Z');
)";

} // namespace

TEST_CASE("persona_items::presets first, then the instance's own, newest first", "[db]") {
  RouteServer server(std::make_shared<Env>(), kSeed);
  const std::string rows =
      R"({"id":"00000000-0000-0000-0000-000000000002","kind":"clothing","name":"白色开衫",)"
      R"("source":"caller","user_message_id":null,"created_at":"2026-12-01T10:00:00.500Z"},)"
      R"({"id":"00000000-0000-0000-0000-000000000001","kind":"item","name":"ring","source":"gift",)"
      R"("user_message_id":"00000000-0000-0000-0000-000000000071",)"
      R"("created_at":"2026-12-01T10:00:00Z"}]})";
  const std::string presets =
      R"({"items":[{"id":null,"kind":"item","name":"a \"lamp\"","source":"preset",)"
      R"("user_message_id":null,"created_at":null},{"id":null,"kind":"clothing",)"
      R"("name":"白色开衫","source":"preset","user_message_id":null,"created_at":null},)";
  refused(ask(server, "GET", kItems), 200, presets + rows);
  // A row of a kind this build does not know is left out.
  server.run("ALTER TABLE engine.persona_instance_items DROP CONSTRAINT "
             "persona_instance_items_kind_check;\n"
             "INSERT INTO engine.persona_instance_items (instance_id, kind, name, source) "
             "VALUES ('00000000-0000-0000-0000-0000000000b1', 'pet', 'cat', 'caller')");
  refused(ask(server, "GET", kItems), 200, presets + rows);
}

TEST_CASE("persona_items::one is added and deleted", "[db]") {
  RouteServer server(std::make_shared<Env>(), kSeed);
  for (const std::string_view path : {kItems, kByocItems}) {
    INFO(path);
    const Reply added = ask(server, "POST", path, R"({"kind":"item","name":" 摩托车 ","x":1})");
    CHECK(added.status == 201);
    const Value item = added.json();
    CHECK(item.at("name") == "摩托车");
    CHECK(added.body == std::format(R"({{"id":"{}","kind":"item","name":"摩托车","source":)"
                                    R"("caller","user_message_id":null,"created_at":"{}"}})",
                                    item.at("id").get<std::string>(),
                                    item.at("created_at").get<std::string>()));
    CHECK(ask(server, "GET", path).body.contains(added.body));

    const std::string one = std::format("{}/{}", path, item.at("id").get<std::string>());
    refused(ask(server, "DELETE", one), 204, "");
    refused(ask(server, "DELETE", one), 404,
            R"({"error":"not_found","message":"not found: no such item"})");
  }
  // A BYOC instance has no presets to list, and another instance's row is not its.
  refused(ask(server, "GET", kByocItems), 200, R"({"items":[]})");
  CHECK(ask(server, "DELETE", std::string(kByocItems) + "/00000000-0000-0000-0000-000000000001")
            .status == 404);
}

TEST_CASE("persona_items::what is refused, in order", "[db]") {
  RouteServer server(std::make_shared<Env>(), kSeed);
  const std::string unknown = "/v2/comp/instance/00000000-0000-0000-0000-000000000099/items";
  const std::string good = R"({"kind":"item","name":"x"})";
  const std::string bad_name = R"({"kind":"item","name":" "})";
  // The path, the body, the instance, the name.
  CHECK(ask(server, "POST", "/v2/comp/instance/x/items", "{").body.starts_with("Invalid URL: "));
  CHECK(ask(server, "POST", unknown, "{").status == 400);
  CHECK(ask(server, "POST", unknown, R"({"kind":"pet","name":"x"})").status == 422);
  CHECK(ask(server, "POST", unknown, R"({"kind":"item"})").body.contains("missing field `name`"));
  refused(ask(server, "POST", unknown, bad_name), 404, kNoInstance);
  refused(ask(server, "POST", kItems, bad_name, "c2"), 403, kNotYours);
  refused(ask(server, "POST", kItems, bad_name), 422,
          R"({"error":"unprocessable","message":"unprocessable: name must be 1..=64 chars after )"
          R"(trim"})");
  CHECK(ask(server, "POST", kItems, R"({"kind":"item","name":"a\nb"})").status == 422);

  for (const std::string_view path : {kItems, kByocItems}) {
    refused(ask(server, "GET", path, "", "c2"), 403, kNotYours);
    refused(ask(server, "DELETE", std::string(path) + "/00000000-0000-0000-0000-000000000001", "",
                "c2"),
            403, kNotYours);
    CHECK(server.call("GET", path).status == 401);
  }
  CHECK(ask(server, "DELETE", std::string(kItems) + "/x").body.starts_with("Invalid URL: "));
  server.run("UPDATE engine.persona_instances SET status = 'archived'");
  for (const std::string_view path : {kItems, kByocItems}) {
    refused(ask(server, "GET", path), 404, kNoInstance);
    refused(ask(server, "POST", path, good), 404, kNoInstance);
  }
}
