// SPDX-License-Identifier: MIT
// The two sides of a relationship's profile.

#include "config/env.hpp"
#include "support/app_test.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <memory>
#include <string>
#include <string_view>

namespace {

using eros::server::config::Env;
using eros::server::testing::bearer;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::store::testing::id;

std::string path(std::string_view tail, std::string_view side) {
  return std::format("/v2/comp/instance/00000000-0000-0000-0000-0000000000{}/insight/{}", tail,
                     side);
}

Reply get(const RouteServer& server, const std::string& path, std::string_view user = "c1") {
  const auto caller = id(std::format("00000000-0000-0000-0000-0000000000{}", user));
  return server.call("GET", path, "authorization: Bearer " + bearer(caller) + "\r\n");
}

void refused(const Reply& reply, unsigned status, std::string_view body) {
  CHECK(reply.status == status);
  CHECK(reply.body == body);
}

} // namespace

TEST_CASE("insight::each side is its own row", "[db]") {
  RouteServer server(std::make_shared<Env>());
  const std::string none =
      R"({"instance_id":"00000000-0000-0000-0000-0000000000b1","location":null,"occupation":null,)"
      R"("current_situation":null,"desires":null,"vulnerabilities":null,"habits":null,)"
      R"("personal_values":null,"likes":[],"dislikes":[],"relationships":[],"updated_at":null})";
  refused(get(server, path("b1", "character")), 200, none);
  refused(get(server, path("b1", "user")), 200, none);

  server.run(R"(
INSERT INTO engine.user_insights
  (instance_id, location, occupation, current_situation, desires, vulnerabilities, habits,
   personal_values, likes, dislikes, relationships, updated_at)
VALUES ('00000000-0000-0000-0000-0000000000b1', '东京', 'baker', 'c', 'd', 'v', 'h', 'p',
        ARRAY['tea', 'a "b"'], ARRAY['rain'], ARRAY['a sister'], '2026-12-01T10:00:00.5Z');
)");
  refused(get(server, path("b1", "character")), 200, none);
  refused(get(server, path("b1", "user")), 200,
          R"({"instance_id":"00000000-0000-0000-0000-0000000000b1","location":"东京",)"
          R"("occupation":"baker","current_situation":"c","desires":"d","vulnerabilities":"v",)"
          R"("habits":"h","personal_values":"p","likes":["tea","a \"b\""],"dislikes":["rain"],)"
          R"("relationships":["a sister"],"updated_at":"2026-12-01T10:00:00.500Z"})");
  server.run("INSERT INTO engine.character_insights (instance_id, desires) "
             "VALUES ('00000000-0000-0000-0000-0000000000b1', 'rest')");
  CHECK(
      get(server, path("b1", "character")).body.contains(R"("desires":"rest","vulnerabilities")"));
}

TEST_CASE("insight::only the owner's, while the instance is active", "[db]") {
  RouteServer server(std::make_shared<Env>());
  const std::string missing = R"({"error":"not_found","message":"not found: no such instance"})";
  for (const std::string_view side : {"character", "user"}) {
    INFO(side);
    CHECK(get(server, "/v2/comp/instance/x/insight/" + std::string(side))
              .body.starts_with("Invalid URL: "));
    refused(get(server, path("99", side)), 404, missing);
    refused(get(server, path("b1", side), "c2"), 403,
            R"({"error":"forbidden","message":"forbidden: not your data"})");
    CHECK(server.call("GET", path("b1", side)).status == 401);
  }
  server.run("UPDATE engine.persona_instances SET status = 'archived'");
  refused(get(server, path("b1", "character")), 404, missing);
  refused(get(server, path("b1", "user"), "c2"), 404, missing);
}
