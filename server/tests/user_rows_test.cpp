// SPDX-License-Identifier: MIT
// A user's own facts, fact groups and memories: their pages, and deleting one of each.

#include "config/env.hpp"
#include "support/app_test.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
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

constexpr std::string_view kUser = "/v2/comp/user/00000000-0000-0000-0000-0000000000c1/";

// The id that ends in `tail`.
std::string uid(std::string_view tail) {
  return std::format("00000000-0000-0000-0000-{:0>12}", tail);
}

Reply ask(const RouteServer& server, std::string_view method, const std::string& path,
          std::string_view user = "c1") {
  return server.call(method, path, "authorization: Bearer " + bearer(id(uid(user))) + "\r\n");
}

void refused(const Reply& reply, unsigned status, std::string_view body) {
  CHECK(reply.status == status);
  CHECK(reply.body == body);
}

// Four facts of `c1`, `f1`, `f2` and `f4` in one group and `f3` on its own, `f2` and `f3` first
// seen at the same instant; one of `c2`; and memories: `e1` and `e2` extracted ones of `c1`, `e3` a
// raw turn, `e4` of the relationship, `e5` one of `c2`.
constexpr std::string_view kRows = R"(
INSERT INTO engine.human_facts
  (id, user_id, content, category, domain, evidence_type, temporality, persistence, confidence,
   occurrences, session_count, first_seen_at, last_seen_at, group_id)
SELECT ('00000000-0000-0000-0000-0000000000' || v.tail)::uuid,
       ('00000000-0000-0000-0000-0000000000' || v.owner)::uuid, v.content, 'preference', 'hobby',
       v.evidence, 'current', 'stable', 'high', v.occurrences, v.sessions, v.seen::timestamptz,
       v.seen::timestamptz + interval '1 hour',
       ('00000000-0000-0000-0000-0000000000' || v.grouped)::uuid
FROM (VALUES
  ('f1', 'c1', '喝茶', 'explicit_statement', 1, 1, '2026-12-01T10:00:00Z', 'a7'),
  ('f2', 'c1', 'likes "tea"', 'explicit_statement', 3, 1, '2026-12-02T10:00:00.5Z', 'a7'),
  ('f3', 'c1', 'a knight', 'roleplay_expression', 2, 2, '2026-12-02T10:00:00.5Z', 'a8'),
  ('f4', 'c1', 'tea lover', 'explicit_statement', 1, 1, '2026-12-03T10:00:00Z', 'a7'),
  ('f5', 'c2', 'tea', 'explicit_statement', 1, 1, '2026-12-01T10:00:00Z', 'a9')
) AS v(tail, owner, content, evidence, occurrences, sessions, seen, grouped);
INSERT INTO engine.companion_memories
  (id, session_id, user_id, instance_id, content, embedding, category, metadata, created_at)
SELECT ('00000000-0000-0000-0000-0000000000' || v.tail)::uuid,
       '00000000-0000-0000-0000-0000000000d1',
       ('00000000-0000-0000-0000-0000000000' || v.owner)::uuid, v.instance::uuid, v.content,
       array_fill(0::real, ARRAY[512])::vector, v.category, v.metadata::jsonb,
       v.at::timestamptz
FROM (VALUES
  ('e1', 'c1', NULL, '爵士乐', 'preference', '{"b": 1.5, "a": [null]}', '2026-12-01T10:00:00Z'),
  ('e2', 'c1', NULL, 'plain', 'fact', NULL, '2026-12-02T10:00:00Z'),
  ('e3', 'c1', NULL, 'raw', NULL, NULL, '2026-12-03T10:00:00Z'),
  ('e4', 'c1', '00000000-0000-0000-0000-0000000000b1', 'ours', 'fact', NULL,
   '2026-12-03T10:00:00Z'),
  ('e5', 'c2', NULL, 'other', 'fact', NULL, '2026-12-03T10:00:00Z')
) AS v(tail, owner, instance, content, category, metadata, at);
)";

// `OwnedFact` as it is written.
std::string fact(std::string_view tail, std::string_view content, std::string_view evidence,
                 int occurrences, int sessions, std::string_view recurrence, std::string_view first,
                 std::string_view last, std::string_view group) {
  return std::format(R"({{"id":"{}","content":"{}","category":"preference","domain":"hobby",)"
                     R"("evidence_type":"{}","temporality":"current","persistence":"stable",)"
                     R"("confidence":"high","occurrences":{},"session_count":{},"recurrence":"{}",)"
                     R"("first_seen_at":"{}","last_seen_at":"{}","group_id":"{}"}})",
                     uid(tail), content, evidence, occurrences, sessions, recurrence, first, last,
                     uid(group));
}

const std::string& f1() {
  static const std::string kText = fact("f1", "喝茶", "explicit_statement", 1, 1, "once",
                                        "2026-12-01T10:00:00Z", "2026-12-01T11:00:00Z", "a7");
  return kText;
}
const std::string& f2() {
  static const std::string kText =
      fact("f2", R"(likes \"tea\")", "explicit_statement", 3, 1, "repeated_in_session",
           "2026-12-02T10:00:00.500Z", "2026-12-02T11:00:00.500Z", "a7");
  return kText;
}
const std::string& f3() {
  static const std::string kText =
      fact("f3", "a knight", "roleplay_expression", 2, 2, "repeated_across_sessions",
           "2026-12-02T10:00:00.500Z", "2026-12-02T11:00:00.500Z", "a8");
  return kText;
}
const std::string& f4() {
  static const std::string kText = fact("f4", "tea lover", "explicit_statement", 1, 1, "once",
                                        "2026-12-03T10:00:00Z", "2026-12-03T11:00:00Z", "a7");
  return kText;
}

} // namespace

TEST_CASE("user_rows::the lists", "[db]") {
  RouteServer server(std::make_shared<Env>());
  const std::string user(kUser);
  refused(ask(server, "GET", user + "facts"), 200, R"({"facts":[],"next":null})");
  refused(ask(server, "GET", user + "fact-groups"), 200, R"({"groups":[],"next":null})");
  refused(ask(server, "GET", user + "memories"), 200, R"({"memories":[],"next":null})");
  server.run(std::string(kRows));

  refused(ask(server, "GET", user + "facts"), 200,
          std::format(R"({{"facts":[{},{},{},{}],"next":null}})", f4(), f3(), f2(), f1()));
  // A group speaks through its most seen member and adds the others up.
  const std::string tea =
      std::format(R"({{"group_id":"{}","content":"likes \"tea\"","roleplay":false,)"
                  R"("occurrences":5,"session_count":3,"recurrence":"repeated_across_sessions",)"
                  R"("first_seen_at":"2026-12-01T10:00:00Z","last_seen_at":"2026-12-03T11:00:00Z",)"
                  R"("facts":[{},{},{}]}})",
                  uid("a7"), f2(), f1(), f4());
  const std::string knight =
      std::format(R"({{"group_id":"{}","content":"a knight","roleplay":true,"occurrences":2,)"
                  R"("session_count":2,"recurrence":"repeated_across_sessions",)"
                  R"("first_seen_at":"2026-12-02T10:00:00.500Z",)"
                  R"("last_seen_at":"2026-12-02T11:00:00.500Z","facts":[{}]}})",
                  uid("a8"), f3());
  refused(ask(server, "GET", user + "fact-groups"), 200,
          std::format(R"({{"groups":[{},{}],"next":null}})", knight, tea));
  refused(ask(server, "GET", user + "memories"), 200,
          std::format(R"({{"memories":[{{"id":"{}","content":"plain","category":"fact",)"
                      R"("metadata":null,"created_at":"2026-12-02T10:00:00Z"}},)"
                      R"({{"id":"{}","content":"爵士乐","category":"preference",)"
                      R"("metadata":{{"a":[null],"b":1.5}},"created_at":"2026-12-01T10:00:00Z"}}],)"
                      R"("next":null}})",
                      uid("e2"), uid("e1")));
}

TEST_CASE("user_rows::pages", "[db]") {
  RouteServer server(std::make_shared<Env>(), kRows);
  const std::string user(kUser);
  // The ids of all pages, a `/` after each; a full last page is followed by an empty one.
  const auto walk = [&](const std::string& rows, std::string_view list, std::string_view at,
                        std::string_view key, int limit) {
    std::string out;
    std::string cursor;
    for (int pages = 0; pages < 6; ++pages) {
      const Value page =
          ask(server, "GET", std::format("{}{}?limit={}{}", user, rows, limit, cursor)).json();
      for (const Value& row : page.at(list)) {
        out += row.at(key).get<std::string>().substr(34);
      }
      out += '/';
      const Value& next = page.at("next");
      if (next.is_null()) {
        break;
      }
      CHECK(next.size() == 2);
      cursor = std::format("&before={}&before_id={}", next.at(at).get<std::string>(),
                           next.at(key).get<std::string>());
    }
    return out;
  };
  CHECK(walk("facts", "facts", "first_seen_at", "id", 1) == "f4/f3/f2/f1//");
  CHECK(walk("facts", "facts", "first_seen_at", "id", 2) == "f4f3/f2f1//");
  CHECK(walk("facts", "facts", "first_seen_at", "id", 3) == "f4f3f2/f1/");
  CHECK(walk("fact-groups", "groups", "first_seen_at", "group_id", 1) == "a8/a7//");
  CHECK(walk("memories", "memories", "created_at", "id", 1) == "e2/e1//");
  CHECK(walk("memories", "memories", "created_at", "id", 0) == "e2/e1//");
  CHECK(walk("memories", "memories", "created_at", "id", 501) == "e2e1/");
}

TEST_CASE("user_rows::a row is deleted once", "[db]") {
  RouteServer server(std::make_shared<Env>(), kRows);
  const std::string user(kUser);
  const auto deletions = [&] {
    return server.text("SELECT coalesce(string_agg(kind || right(id::text, 2), ' ' ORDER BY kind, "
                       "id), '') FROM engine.row_deletions");
  };
  const std::string no_fact = R"({"error":"not_found","message":"not found: fact not found"})";
  const std::string no_group =
      R"({"error":"not_found","message":"not found: fact group not found"})";
  const std::string no_memory = R"({"error":"not_found","message":"not found: memory not found"})";

  // Another user's row, an id that is none, and a memory that is no extracted profile one.
  refused(ask(server, "DELETE", user + "facts/" + uid("f5")), 404, no_fact);
  refused(ask(server, "DELETE", user + "facts/" + uid("e1")), 404, no_fact);
  refused(ask(server, "DELETE", user + "fact-groups/" + uid("a9")), 404, no_group);
  for (const std::string_view tail : {"e3", "e4", "e5"}) {
    refused(ask(server, "DELETE", user + "memories/" + uid(tail)), 404, no_memory);
  }
  CHECK(deletions().empty());
  CHECK(server.text("SELECT count(*)::text FROM engine.human_profile_state") == "0");

  const Reply memory = ask(server, "DELETE", user + "memories/" + uid("e1"));
  refused(memory, 204, "");
  CHECK_FALSE(memory.head.contains("content-"));
  refused(ask(server, "DELETE", user + "memories/" + uid("e1")), 404, no_memory);
  // A memory is no part of the profile's ledger.
  CHECK(server.text("SELECT count(*)::text FROM engine.human_profile_state") == "0");

  refused(ask(server, "DELETE", user + "facts/" + uid("f3")), 204, "");
  refused(ask(server, "DELETE", user + "facts/" + uid("f3")), 404, no_fact);
  CHECK(deletions() == "factf3 memorye1");
  CHECK(server.text("SELECT user_id::text || rebuild_due::text FROM engine.human_profile_state") ==
        uid("c1") + "true");
  refused(ask(server, "DELETE", user + "fact-groups/" + uid("a7")), 204, "");
  refused(ask(server, "DELETE", user + "fact-groups/" + uid("a7")), 404, no_group);
  CHECK(deletions() == "factf1 factf2 factf3 factf4 memorye1");
  CHECK(server.text("SELECT string_agg(right(id::text, 2), '') FROM engine.human_facts") == "f5");
}

TEST_CASE("user_rows::what is refused, in order", "[db]") {
  RouteServer server(std::make_shared<Env>(), kRows);
  const std::string user(kUser);
  const std::string forbidden = R"({"error":"forbidden","message":"forbidden: not your data"})";
  const std::string half =
      R"({"error":"bad_request","message":"bad request: before and before_id come together"})";
  for (const std::string rows : {"facts", "fact-groups", "memories"}) {
    INFO(rows);
    const std::string list = user + rows;
    CHECK(ask(server, "GET", "/v2/comp/user/x/" + rows + "?limit=x")
              .body.starts_with("Invalid URL: "));
    refused(ask(server, "GET", list + "?limit=x&before=x", "c2"), 400,
            "Failed to deserialize query string: limit: invalid digit found in string");
    CHECK(ask(server, "GET", list + "?before=yesterday").status == 400);
    refused(ask(server, "GET", list + "?before=2026-12-01T10:00:00Z", "c2"), 403, forbidden);
    refused(ask(server, "GET", list + "?before=2026-12-01T10:00:00Z"), 400, half);
    refused(ask(server, "GET", list + "?before_id=" + uid("1")), 400, half);
    CHECK(server.call("GET", list).status == 401);

    CHECK(ask(server, "DELETE", list + "/x", "c2").body.starts_with("Invalid URL: "));
    refused(ask(server, "DELETE", list + "/" + uid("1"), "c2"), 403, forbidden);
    CHECK(server.call("DELETE", list + "/" + uid("1")).status == 401);
  }
}
