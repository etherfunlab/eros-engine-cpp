// SPDX-License-Identifier: MIT
// The frontend's affinity routes: the latest event of a session and the wait for the next one, the
// affinity as of now, and the pages of a user's affinities.

#include "config/env.hpp"
#include "support/app_test.hpp"
#include "support/http_server.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/json.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace {

using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::Answer;
using eros::server::testing::bearer;
using eros::server::testing::Client;
using eros::server::testing::read_answer;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::store::testing::id;
using std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kEvent =
    "/bff/v1/comp/affinity/00000000-0000-0000-0000-0000000000d1/event";
constexpr std::string_view kValue = "/bff/v1/comp/affinity/00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kList = "/bff/v1/comp/affinities/00000000-0000-0000-0000-0000000000c1";

// The id that ends in `tail`.
std::string uid(std::string_view tail) {
  return std::format("00000000-0000-0000-0000-{:0>12}", tail);
}

std::string token(std::string_view user = "c1") {
  return "authorization: Bearer " + bearer(id(uid(user))) + "\r\n";
}

Reply get(const RouteServer& server, const std::string& path, std::string_view user = "c1") {
  return server.call("GET", path, token(user));
}

void refused(const Reply& reply, unsigned status, std::string_view body) {
  CHECK(reply.status == status);
  CHECK(reply.body == body);
}

// The affinity of session `d1`.
constexpr std::string_view kAffinity = R"(
INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id)
VALUES ('00000000-0000-0000-0000-0000000000aa', '00000000-0000-0000-0000-0000000000d1',
        '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1');
)";

// An event of that affinity, `minute` minutes into the hour.
std::string event(std::string_view tail, std::string_view type, int minute,
                  std::string_view effective = R"('{"warmth": 0, "trust": 0.25}')") {
  return std::format("INSERT INTO engine.companion_affinity_events (id, affinity_id, event_type, "
                     "effective_deltas, created_at) VALUES ('{}', '{}', '{}', {}, "
                     "'2026-12-01T10:{:02}:00Z');\n",
                     uid(tail), uid("aa"), type, effective, minute);
}

// The event a reply shows, by the last two digits of its id; `null` for none.
std::string shown(const Value& body) {
  const Value& event = body.at("event");
  return event.is_null() ? "null" : event.at("event_id").get<std::string>().substr(34);
}

// A request on its way, and when it was sent.
struct Pending {
  explicit Pending(const RouteServer& server, std::string_view path)
      : client(server.http().port()) {
    client.send(std::format("GET {} HTTP/1.1\r\nhost: localhost\r\n{}\r\n", path, token()));
  }
  Client client;
  steady_clock::time_point sent = steady_clock::now();
};

} // namespace

TEST_CASE("bff_affinity::an event shows what its row holds", "[db]") {
  RouteServer server(std::make_shared<Env>(), kAffinity);
  const std::string start = std::format(R"({{"session_id":"{}","event":)", kSession);
  refused(get(server, std::string(kEvent)), 200, start + "null}");

  server.run(event("01", "message", 1) + event("02", "time_decay", 2) + event("03", "activity", 3));
  // An axis that is missing is zero, and drift is no turn.
  const std::string zeros = R"("effective_deltas":{"warmth":0.0,"trust":0.25,"intrigue":0.0,)"
                            R"("intimacy":0.0,"patience":0.0,"tension":0.0})";
  refused(get(server, std::string(kEvent)), 200,
          start + std::format(R"({{"event_id":"{}","event_type":"message",{},)"
                              R"("created_at":"2026-12-01T10:01:00Z"}}}})",
                              uid("01"), zeros));

  server.run(std::format(R"(
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES ('{0}', '{1}', 'user', 'x');
INSERT INTO engine.companion_affinity_events
  (id, affinity_id, event_type, effective_deltas, effective_line_deltas, label_changes, state_after,
   user_message_id, created_at)
VALUES ('{2}', '{3}', 'gift', '{{"tension": -0.5, "trust": 1, "other": "x"}}',
  '{{"bond": 0.125, "chemistry": 0}}',
  '{{"chemistry": {{"from": "stranger", "to": "spark"}}, "bond": null}}',
  '{{"warmth": 0.5, "bond": 1, "a": [null]}}', '{0}', '2026-12-01T10:04:00.5Z');
INSERT INTO engine.life_choices (id, session_id, kind, status, asked_at, message_id) VALUES
  ('{4}', '{1}', 'confess', 'pending', now() - interval '25 hours', NULL),
  ('{5}', '{1}', 'propose', 'accepted', now() - interval '3 hours', NULL),
  ('{6}', '{1}', 'eat_together', 'pending', '2126-12-01T10:00:00Z', '{0}');
)",
                         uid("71"), kSession, uid("04"), uid("aa"), uid("e1"), uid("e2"),
                         uid("e3")));
  refused(get(server, std::string(kEvent)), 200,
          start +
              std::format(
                  R"({{"event_id":"{}","event_type":"gift","effective_deltas":{{"warmth":0.0,)"
                  R"("trust":1.0,"intrigue":0.0,"intimacy":0.0,"patience":0.0,"tension":-0.5}},)"
                  R"("effective_deltas_computed":{{"bond":0.125,"chemistry":0.0}},)"
                  R"("label_changes":{{"chemistry":{{"from":"stranger","to":"spark"}}}},)"
                  R"("state_after":{{"a":[null],"bond":1,"warmth":0.5}},)"
                  R"("user_message_id":"{}","life_choice":{{"id":"{}","kind":"eat_together",)"
                  R"("options":["accept","decline"],"asked_at":"2126-12-01T10:00:00Z",)"
                  R"("expires_at":"2126-12-02T10:00:00Z","message_id":"{}"}},)"
                  R"("created_at":"2026-12-01T10:04:00.500Z"}}}})",
                  uid("04"), uid("71"), uid("e3"), uid("71")));

  // Of an optional part that cannot be read, nothing is said.
  server.run(std::format(R"(
UPDATE engine.life_choices SET status = 'declined' WHERE id = '{}';
UPDATE engine.companion_affinity_events SET effective_line_deltas = '{{"bond": 1}}',
  label_changes = '{{"bond": {{"from": "x"}}}}', state_after = NULL, user_message_id = NULL
WHERE id = '{}';
)",
                         uid("e3"), uid("04")));
  const Value event_now = get(server, std::string(kEvent)).json().at("event");
  CHECK(event_now.size() == 4);
  // Without its deltas there is no event, not even the one before it.
  for (const std::string_view deltas : {
           "NULL",
           "'null'",
           R"('{"trust": "1"}')",
           "'5'",
       }) {
    INFO(deltas);
    server.run(std::format("UPDATE engine.companion_affinity_events SET effective_deltas = {} "
                           "WHERE id = '{}'",
                           deltas, uid("04")));
    refused(get(server, std::string(kEvent)), 200, start + "null}");
  }
}

// A date's turns are on its parent's affinity; its choices are its own session's.
TEST_CASE("bff_affinity::a date shows its parent's event", "[db]") {
  RouteServer server(std::make_shared<Env>(),
                     std::string(kAffinity) + event("01", "message", 1) + R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel)
VALUES ('00000000-0000-0000-0000-0000000000d5', '00000000-0000-0000-0000-0000000000c1',
        '00000000-0000-0000-0000-0000000000b1', 'activity');
INSERT INTO engine.activities (session_id, sub_session_id, duration, place, content)
VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000d5', 'short',
        'pier', 'walk');
INSERT INTO engine.life_choices (session_id, kind, status, asked_at)
VALUES ('00000000-0000-0000-0000-0000000000d1', 'confess', 'pending', now());
)");
  const Value date = get(server, "/bff/v1/comp/affinity/" + uid("d5") + "/event").json();
  CHECK(date.at("session_id") == uid("d5"));
  CHECK(shown(date) == "01");
  CHECK_FALSE(date.at("event").contains("life_choice"));
  CHECK(get(server, std::string(kEvent)).json().at("event").contains("life_choice"));
  // The value is not looked for there.
  refused(get(server, "/bff/v1/comp/affinity/" + uid("d5")), 200,
          std::format(R"({{"session_id":"{}","affinity":null}})", uid("d5")));
}

TEST_CASE("bff_affinity::a long poll wakes on an insert", "[db]") {
  RouteServer server(std::make_shared<Env>(), kAffinity);
  // Before the first event, then with the first as the baseline.
  for (const std::string_view next : {"01", "02"}) {
    Pending poll(server, std::format("{}?after={}&wait=8000", kEvent, uid("01")));
    CHECK(poll.client.quiet_for(600ms));
    if (next == "01") {
      // The caller's own baseline, and drift, are nothing new.
      server.run(event("01", "message", 1) + event("09", "time_decay", 9));
      CHECK(poll.client.quiet_for(600ms));
    }
    server.run(event(next == "01" ? "02" : "03", "ghost", next == "01" ? 2 : 3));
    const Answer answer = read_answer(poll.client);
    CHECK(steady_clock::now() - poll.sent < 6s);
    CHECK(shown(Value::parse(answer.body)) == (next == "01" ? "02" : "03"));
    server.run(std::format("DELETE FROM engine.companion_affinity_events WHERE id IN ('{}', '{}')",
                           uid("02"), uid("03")));
  }
}

TEST_CASE("bff_affinity::a long poll answers what there is at its limit", "[db]") {
  RouteServer server(std::make_shared<Env>(), kAffinity);
  const auto timed = [&](const std::string& query) {
    const auto start = steady_clock::now();
    const std::string found = shown(get(server, std::string(kEvent) + query).json());
    return std::pair(found, steady_clock::now() - start);
  };
  const auto none = timed("?wait=400&after=" + uid("01"));
  CHECK(none.first == "null");
  CHECK(none.second >= 400ms);
  CHECK(none.second < 5s);

  server.run(event("01", "message", 1));
  const auto same = timed("?wait=400&after=" + uid("01"));
  CHECK(same.first == "01");
  CHECK(same.second >= 400ms);
  CHECK(same.second < 5s);
  // Nothing to wait for: an older baseline, no time, or no baseline at all.
  for (const std::string& query : {
           "?after=" + uid("99"),
           "?wait=0&after=" + uid("01"),
           std::string("?wait=20000"),
           std::string(),
       }) {
    INFO(query);
    const auto at_once = timed(query);
    CHECK(at_once.first == "01");
    CHECK(at_once.second < 5s);
  }
  // An event that cannot be shown is still a new one, and ends the wait.
  server.run(event("02", "message", 2, "NULL"));
  const auto unreadable = timed("?wait=20000&after=" + uid("01"));
  CHECK(unreadable.first == "null");
  CHECK(unreadable.second < 5s);
}

TEST_CASE("bff_affinity::a long poll ends when its client goes", "[db]") {
  RouteServer server(std::make_shared<Env>(), std::string(kAffinity) + event("01", "message", 1));
  // When a server connection last asked for the latest event, the one query of the hold. The test's
  // own connections are told apart by theirs.
  const auto last_poll = [&] {
    return server.text("SELECT coalesce(max(query_start)::text, 'never') FROM pg_stat_activity "
                       "WHERE datname = current_database() AND pid <> pg_backend_pid() "
                       "AND query LIKE 'SELECT e.id, e.event_type, %'");
  };
  const auto polls_on = [&] {
    const std::string before = last_poll();
    std::this_thread::sleep_for(700ms);
    return last_poll() != before;
  };
  for (const bool half : {false, true}) {
    Pending poll(server, std::format("{}?after={}&wait=25000", kEvent, uid("01")));
    std::this_thread::sleep_for(300ms);
    CHECK(polls_on());
    if (half) {
      poll.client.finish();
      CHECK(poll.client.read_to_end().empty());
    } else {
      poll.client.close();
    }
    // A read that was under way may still end.
    std::this_thread::sleep_for(300ms);
    CHECK_FALSE(polls_on());
    // Nor does it keep a query or a transaction open.
    CHECK(server.text("SELECT count(*)::text FROM pg_stat_activity "
                      "WHERE datname = current_database() AND pid <> pg_backend_pid() "
                      "AND backend_type = 'client backend' AND state <> 'idle'") == "0");
  }
  CHECK(shown(get(server, std::string(kEvent)).json()) == "01");
}

TEST_CASE("bff_affinity::the affinity as of now", "[db]") {
  RouteServer server(std::make_shared<Env>());
  refused(get(server, std::string(kValue)), 200,
          std::format(R"({{"session_id":"{}","affinity":null}})", kSession));
  // Two days of absence: intrigue cools, tension softens, what is below zero stays, and the two
  // endpoints are derived anew from what is stored.
  server.run(R"(
INSERT INTO engine.companion_affinity
  (session_id, user_id, instance_id, warmth, trust, intrigue, intimacy, patience, tension,
   ghost_streak, total_ghosts, relationship_status, cold_war_since, updated_at)
VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
        '00000000-0000-0000-0000-0000000000b1', 0.9, 0.5, 0.5, -0.25, 0.9, 0.5, 1, 4, 'dating',
        now(), now() - interval '2 days');
)");
  const std::string body = get(server, std::string(kValue)).body;
  const Value affinity = Value::parse(body).at("affinity");
  CHECK(affinity.at("trust") == 0.5);
  CHECK(affinity.at("intimacy") == -0.25);
  CHECK(affinity.at("intrigue").get<double>() < 0.5);
  CHECK(affinity.at("tension").get<double>() < 0.5);
  CHECK(affinity.at("warmth").get<double>() < 0.9);
  CHECK(affinity.at("ghost_streak") == 1);
  CHECK(affinity.at("total_ghosts") == 4);
  CHECK(affinity.at("relationship_status") == "dating");
  CHECK(affinity.at("cold_war") == true);
  CHECK(affinity.at("updated_at").get<std::string>().ends_with("+00:00"));
  CHECK(body.starts_with(std::format(R"({{"session_id":"{}","affinity":{{"warmth":)", kSession)));
  // Nothing is written.
  CHECK(server.text("SELECT intrigue::text FROM engine.companion_affinity") == "0.5");
}

namespace {

// Five sessions of `c1`, one of a BYOC instance, the affinities of three of them updated at the
// same instant, and one of `c2`.
constexpr std::string_view kAffinities = R"(
INSERT INTO engine.persona_instances (id, owner_uid, byoc_key)
VALUES ('00000000-0000-0000-0000-0000000000b9', '00000000-0000-0000-0000-0000000000c1',
        decode(repeat('ab', 32), 'hex'));
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d3', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text'),
  ('00000000-0000-0000-0000-0000000000d4', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'text'),
  ('00000000-0000-0000-0000-0000000000d6', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b9', 'text'),
  ('00000000-0000-0000-0000-0000000000d7', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2', 'text');
INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, updated_at)
SELECT id, user_id, instance_id, CASE right(id::text, 2)
  WHEN 'd1' THEN '2026-12-01T10:00:00.000001Z'::timestamptz
  WHEN 'd6' THEN '2026-12-03T10:00:00Z'::timestamptz
  ELSE '2026-12-02T10:00:00.5Z'::timestamptz END
FROM engine.chat_sessions;
)";

std::string cursor_of(std::string_view text) {
  return eros::core::base64::encode(text, eros::core::base64::URL_SAFE_NO_PAD);
}

} // namespace

TEST_CASE("bff_affinity::a user's affinities by pages", "[db]") {
  RouteServer server(std::make_shared<Env>());
  refused(get(server, std::string(kList)), 200,
          std::format(R"({{"user_id":"{}","items":[],"next_cursor":null}})", uid("c1")));
  server.run(std::string(kAffinities));

  const auto sessions = [](const Value& page) {
    std::string out;
    for (const Value& item : page.at("items")) {
      out += item.at("session_id").get<std::string>().substr(34);
    }
    return out;
  };
  const Value all = get(server, std::string(kList)).json();
  CHECK(sessions(all) == "d6d4d3d2d1");
  CHECK(all.at("next_cursor").is_null());
  CHECK(all.at("items")[0].at("genome_id").is_null());
  CHECK(all.at("items")[0].at("instance_id") == uid("b9"));
  CHECK(all.at("items")[1].at("genome_id") == uid("a1"));
  CHECK(all.at("items")[4].at("affinity").at("updated_at") == "2026-12-01T10:00:00.000001+00:00");
  CHECK(get(server, std::string(kList))
            .body.starts_with(std::format(R"({{"user_id":"{}","items":[{{"session_id":"{}",)"
                                          R"("genome_id":null,"instance_id":"{}","affinity":{{)",
                                          uid("c1"), uid("d6"), uid("b9"))));

  // A page that ends between rows of one instant goes on with the next of them.
  for (const int limit : {1, 2, 3, 5}) {
    INFO(limit);
    std::string found;
    std::string query = std::format("?limit={}", limit);
    for (int pages = 0; pages < 6; ++pages) {
      const Value page = get(server, std::string(kList) + query).json();
      CHECK(page.at("items").size() <= static_cast<std::size_t>(limit));
      found += sessions(page);
      if (page.at("next_cursor").is_null()) {
        break;
      }
      query = std::format("?limit={}&cursor={}", limit, page.at("next_cursor").get<std::string>());
    }
    CHECK(found == "d6d4d3d2d1");
  }
  CHECK(get(server, std::string(kList) + "?limit=2").json().at("next_cursor") ==
        cursor_of("2026-12-02T10:00:00.500+00:00|" + uid("d4")));
  CHECK(sessions(get(server, std::string(kList) + "?limit=-5").json()) == "d6");
  CHECK(sessions(get(server, std::string(kList) + "?limit=9999").json()) == "d6d4d3d2d1");
  CHECK(sessions(get(server, "/bff/v1/comp/affinities/" + uid("c2"), "c2").json()) == "d7");
}

TEST_CASE("bff_affinity::what is refused, in order", "[db]") {
  RouteServer server(std::make_shared<Env>(), kAffinity);
  const std::string malformed =
      R"({"error":"bad_request","message":"bad request: malformed cursor"})";
  const std::string time = "2026-12-02T10:00:00+00:00|";
  for (const std::string& cursor : {
           std::string(),
           std::string("!"),
           cursor_of(time + uid("d1")) + "=",
           cursor_of("2026-12-02T10:00:00+00:00"),
           cursor_of(time),
           cursor_of(time + "x"),
           cursor_of("|" + uid("d1")),
           // chrono's relaxed form only.
           cursor_of("2026-12-2T10:00:00Z|" + uid("d1")),
           cursor_of("\xff" + time + uid("d1")),
           cursor_of(time + uid("d1") + "|"),
       }) {
    INFO(cursor);
    refused(get(server, std::string(kList) + "?cursor=" + cursor), 400, malformed);
  }
  CHECK(
      get(server, std::string(kList) + "?cursor=" + cursor_of("2026-12-02 10:00:00Z|" + uid("d1")))
          .status == 200);

  // The path, then the query, then whose it is, then the cursor.
  const std::string forbidden = R"({"error":"forbidden","message":"forbidden: not your data"})";
  const std::string not_yours = R"({"error":"forbidden","message":"forbidden: not your session"})";
  const std::string not_found = R"({"error":"not_found","message":"not found: session not found"})";
  CHECK(get(server, "/bff/v1/comp/affinities/x?limit=x").body.starts_with("Invalid URL: "));
  refused(get(server, std::string(kList) + "?limit=x&cursor=!", "c2"), 400,
          "Failed to deserialize query string: limit: invalid digit found in string");
  refused(get(server, std::string(kList) + "?cursor=!", "c2"), 403, forbidden);

  CHECK(get(server, "/bff/v1/comp/affinity/x/event?wait=x").body.starts_with("Invalid URL: "));
  refused(get(server, std::string(kEvent) + "?wait=-1", "c2"), 400,
          "Failed to deserialize query string: wait: invalid digit found in string");
  CHECK(get(server, std::string(kEvent) + "?after=x").status == 400);
  // A session that is not the caller's is not waited for.
  for (const std::string& path :
       {std::string(kValue), std::string(kEvent) + "?after=" + uid("1")}) {
    refused(get(server, path, "c2"), 403, not_yours);
    CHECK(server.call("GET", path).status == 401);
  }
  refused(get(server, "/bff/v1/comp/affinity/" + uid("99")), 404, not_found);
  refused(get(server, "/bff/v1/comp/affinity/" + uid("99") + "/event?after=" + uid("1")), 404,
          not_found);
}
