// SPDX-License-Identifier: MIT
// The service routes under `/svc/v1`: which secret opens which, the pages of the feeds, and the
// erasure of a user, a turn of whom may be under way.

#include "config/env.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/http_server.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace {

using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::call;
using eros::server::testing::Client;
using eros::server::testing::post_json;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::server::testing::test_state;
using eros::server::testing::TestServer;
using eros::store::testing::id;

constexpr std::string_view kInsights = "insights-0123456789abcdef0123456789";
constexpr std::string_view kFacts = "facts-fedcba9876543210fedcba98765432";
constexpr std::string_view kErase = "erase-abcdef0123456789abcdef01234567";
constexpr std::string_view kSuper = "super-0123456789abcdef0123456789abcd";
constexpr std::string_view kAdmin = "admin-0123456789abcdef0123456789abcd";

constexpr std::string_view kInsightsHeader = "x-insights-export-secret";
constexpr std::string_view kFactsHeader = "x-facts-export-secret";
constexpr std::string_view kEraseHeader = "x-user-erase-secret";

constexpr std::string_view kErasePath = "/svc/v1/users/00000000-0000-0000-0000-0000000000c1/erase";

std::string header(std::string_view name, std::string_view secret) {
  return std::format("{}: {}\r\n", name, secret);
}

// The own secrets of the feeds and the erasure, those of them that are not empty.
std::shared_ptr<Env> env_of(std::string_view insights, std::string_view facts,
                            std::string_view erase) {
  auto env = std::make_shared<Env>();
  const auto set = [](std::optional<std::string>& secret, std::string_view value) {
    if (!value.empty()) {
      secret = std::string{value};
    }
  };
  set(env->insights_export_secret, insights);
  set(env->facts_export_secret, facts);
  set(env->user_erase_secret, erase);
  return env;
}

std::string forbidden(std::string_view message) {
  return std::format(R"({{"error":"forbidden","message":"forbidden: {}"}})", message);
}
std::string bad_request(std::string_view message) {
  return std::format(R"({{"error":"bad_request","message":"bad request: {}"}})", message);
}

struct Feed {
  std::string_view path;
  std::string_view header;
  std::string_view secret;
  std::string_view what;
  std::string_view after;
};
constexpr auto kFeeds = std::to_array<Feed>({
    Feed{
        .path = "/svc/v1/insights/changes",
        .header = kInsightsHeader,
        .secret = kInsights,
        .what = "insights export",
        .after = "after_user",
    },
    Feed{
        .path = "/svc/v1/memories/changes",
        .header = kInsightsHeader,
        .secret = kInsights,
        .what = "insights export",
        .after = "after_id",
    },
    Feed{
        .path = "/svc/v1/insights/deletions",
        .header = kInsightsHeader,
        .secret = kInsights,
        .what = "insights export",
        .after = "after_user",
    },
    Feed{
        .path = "/svc/v1/facts/changes",
        .header = kFactsHeader,
        .secret = kFacts,
        .what = "facts export",
        .after = "after_id",
    },
    Feed{
        .path = "/svc/v1/facts/deletions",
        .header = kFactsHeader,
        .secret = kFacts,
        .what = "facts export",
        .after = "after_user",
    },
    // Refused, it speaks of the facts secret, which it tries last.
    Feed{
        .path = "/svc/v1/rows/deletions",
        .header = kFactsHeader,
        .secret = kFacts,
        .what = "facts export",
        .after = "after_id",
    },
    Feed{
        .path = "/svc/v1/rows/deletions",
        .header = kInsightsHeader,
        .secret = kInsights,
        .what = "facts export",
        .after = "after_id",
    },
});

// The last two hex digits of a uuid.
std::string tail(const Value& uuid) { return uuid.get<std::string>().substr(34); }

} // namespace

TEST_CASE("svc::a_sub_tree_without_a_key_is_not_there") {
  const auto paths = [](std::shared_ptr<const Env> env) {
    const TestServer server(eros::server::routes::router(test_state({}, std::move(env))));
    std::set<std::string> there;
    for (const Feed& feed : kFeeds) {
      const Reply reply = call(server, "GET", feed.path);
      CHECK((reply.status == 403 || reply.status == 404));
      if (reply.status == 404) {
        CHECK(reply.head == "HTTP/1.1 404 Not Found\r\ncontent-length: 0\r\ndate: <date>\r\n\r\n");
      } else {
        there.emplace(feed.path.substr(8));
      }
    }
    if (call(server, "POST", kErasePath).status == 403) {
      there.emplace("erase");
    }
    return there;
  };
  using Paths = std::set<std::string>;
  CHECK(paths(env_of("", "", "")).empty());
  CHECK(paths(env_of("", "", kErase)) == Paths{"erase"});
  const Paths insights{
      "insights/changes",
      "insights/deletions",
      "memories/changes",
      "rows/deletions",
  };
  CHECK(paths(env_of(kInsights, "", "")) == insights);
  CHECK(paths(env_of("", kFacts, "")) ==
        Paths{"facts/changes", "facts/deletions", "rows/deletions"});
}

TEST_CASE("svc::each_tree_has_its_own_secret") {
  auto env = env_of(kInsights, kFacts, kErase);
  env->super_secret = std::string{kSuper};
  env->admin_secret = std::string{kAdmin};
  const TestServer server(eros::server::routes::router(test_state({}, env)));
  // A query that is refused shows, without a database, that the caller was admitted.
  constexpr std::string_view kQuery = "?limit=abc";
  const std::string admitted =
      bad_request("Failed to deserialize query string: limit: invalid digit found in string");
  for (const Feed& feed : kFeeds) {
    const std::string path = std::string{feed.path} + std::string{kQuery};
    INFO(path << " " << feed.header);
    const auto get = [&](const std::string& headers) { return call(server, "GET", path, headers); };
    for (const std::string_view key : {feed.secret, kSuper, kAdmin}) {
      const Reply reply = get(header(feed.header, key));
      CHECK(reply.status == 400);
      CHECK(reply.body == admitted);
    }
    const std::string_view other = feed.secret == kFacts ? kInsights : kFacts;
    std::string changed{feed.secret};
    changed.back() = changed.back() == '0' ? '1' : '0';
    for (const std::string& headers : {
             std::string{},
             header(feed.header, ""),
             header(feed.header, "wrong"),
             header(feed.header, changed),
             header(feed.header, other),
             header(feed.header, kErase),
             header(kEraseHeader, feed.secret),
         }) {
      const Reply reply = get(headers);
      CHECK(reply.status == 403);
      CHECK(reply.body == forbidden(std::format("{} secret missing or wrong", feed.what)));
    }
  }

  // The erasure admits the super key, not the admin key; then the path is told.
  constexpr std::string_view kBadPath = "/svc/v1/users/not-a-uuid/erase";
  for (const std::string_view key : {kErase, kSuper}) {
    const Reply reply = call(server, "POST", kBadPath, header(kEraseHeader, key));
    CHECK(reply.status == 400);
    CHECK(reply.body ==
          bad_request("Invalid URL: Cannot parse `user_id` with value `not-a-uuid`: UUID parsing "
                      "failed: invalid character: found `n` at 0"));
  }
  for (const std::string& headers : {
           std::string{},
           header(kEraseHeader, kAdmin),
           header(kEraseHeader, kInsights),
           header(kInsightsHeader, kErase),
       }) {
    const Reply reply = call(server, "POST", kBadPath, headers);
    CHECK(reply.status == 403);
    CHECK(reply.body == forbidden("user erase secret missing or wrong"));
  }
}

TEST_CASE("svc::the_other_read_secret_is_not_enabled") {
  const TestServer server(eros::server::routes::router(test_state({}, env_of(kInsights, "", ""))));
  const Reply reply = call(server, "GET", "/svc/v1/rows/deletions", header(kFactsHeader, kFacts));
  CHECK(reply.status == 403);
  CHECK(reply.body == forbidden("facts export is not enabled"));
}

TEST_CASE("svc::a_page_of_each_feed", "[db]") {
  RouteServer server(env_of(kInsights, kFacts, ""), R"(
INSERT INTO engine.human_insights
  (user_id, occupation, mbti_guess, love_values, emotional_needs, life_rhythm, interests,
   personality_traits, deal_breakers, education, education_level, education_status, family,
   relationship_history, social_pattern, future_plans, finance_status, kinks, ideology,
   mental_health, updated_at)
VALUES
  ('00000000-0000-0000-0000-0000000000c1', 'oc', 'mb', 'lo', 'em', 'li', '{i1,i2}', '{t1}',
   '{d1}', 'ed', 'bachelor', 'enrolled', 'fa', 're', 'so', 'fu', 'fi', '{k}', 'id', 'me',
   '2026-10-13T12:00:00.123456Z');
INSERT INTO engine.companion_memories
  (id, session_id, user_id, instance_id, content, embedding, category, metadata, created_at)
SELECT m.id::uuid, '00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
       m.instance_id::uuid, m.content, array_fill(0::real, ARRAY[512])::vector, m.category,
       m.metadata::jsonb, m.created_at::timestamptz
FROM (VALUES
  ('00000000-0000-0000-0000-0000000000e1', NULL, '爵士乐', 'preference', '{"b": 1.5, "a": [null]}',
   '2026-10-13T12:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e2', NULL, 'plain', 'fact', NULL, '2026-10-14T12:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e3', NULL, 'a raw turn', NULL, NULL,
   '2026-10-13T12:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e4', '00000000-0000-0000-0000-0000000000b1',
   'relationship', 'fact', NULL, '2026-10-13T12:00:00Z')
) m (id, instance_id, content, category, metadata, created_at);
INSERT INTO engine.human_facts
  (id, user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   occurrences, session_count, first_seen_at, last_seen_at)
VALUES ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000c1', 'tea',
        'preference', 'hobby', 'explicit_statement', 'current', 'stable', 'high', 3, 1,
        '2026-10-13T12:00:00Z', '2026-10-14T12:00:00.5Z');
INSERT INTO engine.user_erasures (user_id, erased_at)
VALUES ('00000000-0000-0000-0000-0000000000c9', '2026-10-13T12:00:00Z');
INSERT INTO engine.row_deletions (kind, id, deleted_at)
VALUES ('memory', '00000000-0000-0000-0000-0000000000a9', '2026-10-13T12:00:00Z');
)");
  const auto body = [&](std::string_view path) {
    std::string headers = header(kInsightsHeader, kInsights) + header(kFactsHeader, kFacts);
    const Reply reply = server.call("GET", std::format("/svc/v1/{}", path), headers);
    CHECK(reply.status == 200);
    return reply.body;
  };
  CHECK(body("insights/changes") ==
        R"({"profiles":[{"user_id":"00000000-0000-0000-0000-0000000000c1","occupation":"oc",)"
        R"("mbti_guess":"mb","love_values":"lo","emotional_needs":"em","life_rhythm":"li",)"
        R"("interests":["i1","i2"],"personality_traits":["t1"],"deal_breakers":["d1"],)"
        R"("education":"ed","education_level":"bachelor","education_status":"enrolled",)"
        R"("family":"fa","relationship_history":"re","social_pattern":"so","future_plans":"fu",)"
        R"("finance_status":"fi","updated_at":"2026-10-13T12:00:00.123456Z"}],"next":null})");
  CHECK(body("memories/changes") ==
        R"({"memories":[{"id":"00000000-0000-0000-0000-0000000000e1",)"
        R"("user_id":"00000000-0000-0000-0000-0000000000c1","content":"爵士乐",)"
        R"("category":"preference","metadata":{"a":[null],"b":1.5},)"
        R"("created_at":"2026-10-13T12:00:00Z"},{"id":"00000000-0000-0000-0000-0000000000e2",)"
        R"("user_id":"00000000-0000-0000-0000-0000000000c1","content":"plain","category":"fact",)"
        R"("metadata":null,"created_at":"2026-10-14T12:00:00Z"}],"next":null})");
  CHECK(body("facts/changes?limit=1") ==
        R"({"facts":[{"id":"00000000-0000-0000-0000-0000000000f1",)"
        R"("user_id":"00000000-0000-0000-0000-0000000000c1","content":"tea",)"
        R"("category":"preference","domain":"hobby","evidence_type":"explicit_statement",)"
        R"("temporality":"current","persistence":"stable","confidence":"high","occurrences":3,)"
        R"("session_count":1,"recurrence":"repeated_in_session",)"
        R"("first_seen_at":"2026-10-13T12:00:00Z","last_seen_at":"2026-10-14T12:00:00.500Z"}],)"
        R"("next":{"last_seen_at":"2026-10-14T12:00:00.500Z",)"
        R"("id":"00000000-0000-0000-0000-0000000000f1"}})");
  constexpr std::string_view kErasures =
      R"({"erasures":[{"user_id":"00000000-0000-0000-0000-0000000000c9",)"
      R"("erased_at":"2026-10-13T12:00:00Z"}],"next":null})";
  CHECK(body("insights/deletions") == kErasures);
  CHECK(body("facts/deletions") == kErasures);
  CHECK(body("rows/deletions") ==
        R"({"deletions":[{"kind":"memory","id":"00000000-0000-0000-0000-0000000000a9",)"
        R"("deleted_at":"2026-10-13T12:00:00Z"}],"next":null})");
}

// Each feed walked in pages: the rows that share an instant go by id, none twice and none left out.
TEST_CASE("svc::the_feeds_are_walked_by_keyset", "[db]") {
  RouteServer server(env_of(kInsights, kFacts, ""), R"(
CREATE TEMP TABLE feed AS SELECT
  ('00000000-0000-0000-0000-00000000000' || n)::uuid AS id,
  timestamptz '2026-10-13T12:00:00.000001Z' + make_interval(hours => (7 - n) / 3) AS at
FROM generate_series(1, 7) n;
INSERT INTO engine.human_insights (user_id, updated_at) SELECT id, at FROM feed;
INSERT INTO engine.companion_memories (id, session_id, user_id, content, embedding, category,
                                       created_at)
SELECT id, '00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1', 'x',
       array_fill(0::real, ARRAY[512])::vector, 'fact', at FROM feed;
INSERT INTO engine.human_facts
  (id, user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   first_seen_at, last_seen_at)
SELECT id, id, 'tea', 'preference', 'hobby', 'explicit_statement', 'current', 'stable', 'high', at,
       at FROM feed;
INSERT INTO engine.user_erasures (user_id, erased_at) SELECT id, at FROM feed;
INSERT INTO engine.row_deletions (kind, id, deleted_at) SELECT 'fact', id, at FROM feed;
)");
  const std::map<std::string_view, std::array<std::string_view, 3>> names{
      {"/svc/v1/insights/changes", {"profiles", "updated_at", "user_id"}},
      {"/svc/v1/memories/changes", {"memories", "created_at", "id"}},
      {"/svc/v1/insights/deletions", {"erasures", "erased_at", "user_id"}},
      {"/svc/v1/facts/changes", {"facts", "last_seen_at", "id"}},
      {"/svc/v1/facts/deletions", {"erasures", "erased_at", "user_id"}},
      {"/svc/v1/rows/deletions", {"deletions", "deleted_at", "id"}},
  };
  for (const Feed& feed : kFeeds) {
    const auto& [rows, at, key] = names.at(feed.path);
    INFO(feed.path);
    const auto page = [&](const std::string& query) {
      const Reply reply = server.call("GET", std::format("{}?{}", feed.path, query),
                                      header(feed.header, feed.secret));
      CHECK(reply.status == 200);
      return reply.json();
    };
    for (const int limit : {2, 7}) {
      std::string order;
      std::string query = std::format("limit={}", limit);
      int pages = 0;
      for (Value next = true; !next.is_null() && pages < 9; ++pages) {
        const Value body = page(query);
        for (const Value& row : body[rows]) {
          order += tail(row[key]).back();
        }
        next = body["next"];
        if (!next.is_null()) {
          CHECK(next[at] == body[rows].back()[at]);
          query = std::format("limit={}&since={}&{}={}", limit, next[at].get<std::string>(),
                              feed.after, next[key].get<std::string>());
        }
      }
      CHECK(order == "5672341");
      // A page as full as the rows that are left cannot tell that it is the last.
      CHECK(pages == (limit == 2 ? 4 : 2));
    }
    // The limit is held to 1..=1000, and the parameters are read as serde reads them.
    CHECK(page("limit=0")[rows].size() == 1);
    CHECK(page("limit=-5")[rows].size() == 1);
    CHECK(page("limit=5000")["next"].is_null());
    CHECK(page("since=2026-10-13T16:00:00%2B02:00")[rows].size() == 1);
    const auto refused = [&](const std::string& query, std::string_view message) {
      const Reply reply = server.call("GET", std::format("{}?{}", feed.path, query),
                                      header(feed.header, feed.secret));
      CHECK(reply.status == 400);
      CHECK(reply.body ==
            bad_request(std::format("Failed to deserialize query string: {}", message)));
    };
    refused("since=yesterday", "since: input contains invalid characters");
    refused(std::format("{}=x", feed.after),
            std::format("{}: UUID parsing failed: invalid character: found `x` at 0", feed.after));
    refused("limit=1&limit=1", "duplicate field `limit`");
  }
}

namespace {

// The keys and the sum of the counts of one map of an erasure's report.
std::pair<std::size_t, int> counted(const Value& counts) {
  int sum = 0;
  for (const Value& count : counts) {
    sum += count.get<int>();
  }
  return {counts.size(), sum};
}

} // namespace

TEST_CASE("svc::erase_reports_every_table", "[db]") {
  RouteServer server(env_of("", kFacts, kErase), R"(
INSERT INTO engine.human_insights (user_id) VALUES ('00000000-0000-0000-0000-0000000000c1'),
                                                   ('00000000-0000-0000-0000-0000000000c2');
INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, feeling_clause)
VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
        '00000000-0000-0000-0000-0000000000b1', 'warm');
)");
  const auto erase = [&](std::string_view path) {
    const Reply reply = server.call("POST", path, header(kEraseHeader, kErase));
    CHECK(reply.status == 200);
    return reply;
  };
  const Reply first = erase(kErasePath);
  CHECK(first.body.starts_with(
      R"({"user_id":"00000000-0000-0000-0000-0000000000c1","erased_at":"20)"));
  // The tables of either map are in byte order.
  CHECK(first.body.contains(
      R"(Z","deleted":{"character_insights":0,"character_insights_snapshot":0,)"));
  CHECK(first.body.contains(R"("blanked":{"character_insights_events":0,"chat_images_events":0,)"));
  CHECK(counted(first.json()["deleted"]) == std::pair<std::size_t, int>{22, 1});
  CHECK(first.json()["deleted"]["human_insights"] == 1);
  CHECK(counted(first.json()["blanked"]) == std::pair<std::size_t, int>{10, 1});
  CHECK(first.json()["blanked"]["companion_affinity"] == 1);
  CHECK(server.text("SELECT string_agg(user_id::text, ',') FROM engine.human_insights") ==
        "00000000-0000-0000-0000-0000000000c2");

  // A repeat finds nothing, and moves the tombstone the deletion feed tells of.
  const Reply again = erase(kErasePath);
  CHECK(counted(again.json()["deleted"]) == std::pair<std::size_t, int>{22, 0});
  CHECK(counted(again.json()["blanked"]) == std::pair<std::size_t, int>{10, 0});
  CHECK(again.json()["erased_at"] != first.json()["erased_at"]);
  CHECK(server.call("GET", "/svc/v1/facts/deletions", header(kFactsHeader, kFacts)).body ==
        std::format(R"({{"erasures":[{{"user_id":"00000000-0000-0000-0000-0000000000c1",)"
                    R"("erased_at":"{}"}}],"next":null}})",
                    again.json()["erased_at"].get<std::string>()));

  // A user the engine never saw gets a tombstone too.
  const Reply stranger = erase("/svc/v1/users/00000000-0000-0000-0000-0000000000ff/erase");
  CHECK(counted(stranger.json()["deleted"]) == std::pair<std::size_t, int>{22, 0});
  CHECK(server.text("SELECT count(*)::text FROM engine.user_erasures") == "2");
}

// The turn under way ends as any other, since the messages are the caller's; what would be derived
// from it, and from every later turn, is not written.
TEST_CASE("svc::a_user_is_erased_while_a_turn_runs", "[db]") {
  const eros::llm::testing::FakeProvider provider(Value::parse(
      R"~({"rules":[{"match":{"path":"/api/v1/chat/completions"},"times":1,"respond":{"chunks":[
        {"delay_ms":1200,"data":"data: {\"choices\":[{\"delta\":{\"content\":\"late\"}}]}\n\ndata: [DONE]\n\n"}]}}]})~"));
  RouteServer server(
      [&](eros::store::Pool pool) {
        return eros::server::testing::provider_state(
            std::move(pool), provider, eros::server::testing::kOneModel, env_of("", "", kErase));
      },
      R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c2',
        '00000000-0000-0000-0000-0000000000b2', 'text');
INSERT INTO engine.companion_memories (session_id, user_id, instance_id, content, embedding)
VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1', NULL,
        'earlier', array_fill(0::real, ARRAY[512])::vector);
)");
  const auto send = [&](std::string_view who, std::string_view session, int n) {
    auto client = std::make_unique<Client>(server.http().port());
    client->send(post_json(std::format("/comp/chat/{}/message/stream", session), id(who),
                           std::format(R"({{"content":"hello there","client_msg_id":)"
                                       R"("client-message-{:011}"}})",
                                       n)));
    return client;
  };
  constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
  constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";

  const auto turn = send(kUser, kSession, 1);
  turn->read_until(R"("type":"meta")");
  const Reply erased = server.call("POST", kErasePath, header(kEraseHeader, kErase));
  CHECK(erased.status == 200);
  CHECK(erased.json()["deleted"]["companion_memories"] == 1);
  CHECK(turn->read_chunked().contains(R"("type":"final")"));
  CHECK(send(kUser, kSession, 2)->read_until(R"("type":"final")").contains("echo: he"));

  // Another user's turn after those: once its memories are there, those of the erased user's, begun
  // before it, would be too.
  CHECK(send("00000000-0000-0000-0000-0000000000c2", "00000000-0000-0000-0000-0000000000d3", 3)
            ->read_until(R"("type":"final")")
            .contains("echo: he"));
  const auto memories_of = [&](std::string_view who) {
    return server.text(std::format(
        "SELECT count(*)::text FROM engine.companion_memories WHERE user_id = '{}'", who));
  };
  for (int i = 0; i < 400 && memories_of("00000000-0000-0000-0000-0000000000c2") != "2"; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  CHECK(memories_of("00000000-0000-0000-0000-0000000000c2") == "2");
  CHECK(memories_of(kUser) == "0");
  CHECK(server.text(std::format("SELECT string_agg(content, '|' ORDER BY sent_at, role DESC) FROM "
                                "engine.chat_messages WHERE session_id = '{}'",
                                kSession)) == "hello there|late|hello there|echo: hello there");
  // A second erasure finds nothing derived since the first.
  const Reply again = server.call("POST", kErasePath, header(kEraseHeader, kErase));
  CHECK(counted(again.json()["deleted"]) == std::pair<std::size_t, int>{22, 0});
}
