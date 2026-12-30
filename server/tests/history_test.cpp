// SPDX-License-Identifier: MIT
// The views of a stored message, and the routes that read a session: both histories, the image
// request, a user's sessions and the two profiles, marking a session read and archiving a
// relationship.

#include "app_state.hpp"
#include "routes/receipts.hpp"
#include "routes/router.hpp"
#include "routes/views.hpp"
#include "support/app_test.hpp"
#include "support/http_server.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace routes = eros::server::routes;
using eros::core::Uuid;
using eros::core::json::StructWriter;
using eros::server::testing::Answer;
using eros::server::testing::bearer;
using eros::server::testing::Client;
using eros::server::testing::post_json;
using eros::server::testing::read_answer;
using eros::server::testing::run_until_done;
using eros::server::testing::test_state;
using eros::server::testing::TestServer;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::TestDatabase;

// The id that ends in `tail`.
std::string uid(std::string_view tail) {
  return std::format("00000000-0000-0000-0000-{:0>12}", tail);
}

const Uuid& owner() {
  static const Uuid kOwner = id(uid("c1"));
  return kOwner;
}

Answer ask(const TestServer& server, std::string_view method, std::string_view path,
           const Uuid& user = owner()) {
  Client client(server.port());
  client.send(std::format("{} {} HTTP/1.1\r\nhost: localhost\r\nauthorization: Bearer {}\r\n\r\n",
                          method, path, bearer(user)));
  return read_answer(client);
}

unsigned status_of(const Answer& answer) {
  return static_cast<unsigned>(std::stoul(answer.head.substr(9, 3)));
}

// The body of a request that succeeds.
std::string body(const TestServer& server, std::string_view method, std::string_view path,
                 const Uuid& user = owner()) {
  const Answer answer = ask(server, method, path, user);
  INFO(answer.body);
  CHECK(status_of(answer) == 200);
  CHECK(answer.head.contains("\r\ncontent-type: application/json\r\n"));
  return answer.body;
}

void refused(const Answer& answer, unsigned status, std::string_view expected) {
  CHECK(status_of(answer) == status);
  CHECK(answer.body == expected);
}

std::string error_body(std::string_view code, std::string_view message) {
  return std::format(R"({{"error":"{}","message":"{}"}})", code, message);
}

// A server over `database`, seeded with `sql` after the common seed.
eros::server::http::Router seeded_router(asio::io_context& io, const TestDatabase& database,
                                         const std::string& sql) {
  auto pool = run_until_done(io, eros::store::testing::seeded_pool(database.url(), sql));
  return routes::router(test_state(std::move(pool)));
}

std::string replaced(std::string text, std::string_view from, std::string_view to) {
  for (std::size_t p = text.find(from); p != std::string::npos;
       p = text.find(from, p + to.size())) {
    text.replace(p, from.size(), to);
  }
  return text;
}

// The id of each message of a page, by its last two digits, joined.
std::string ids_of(const std::string& page) {
  constexpr std::string_view kStart = R"({"id":")";
  std::string out;
  for (std::size_t p = page.find(kStart); p != std::string::npos; p = page.find(kStart, p + 1)) {
    out += (out.empty() ? "" : " ") + page.substr(p + kStart.size() + 34, 2);
  }
  return out;
}

template <class View> std::string text_of(const View& view) {
  StructWriter w;
  routes::write(w, view);
  return std::move(w).text();
}

// The view of a stored action as text; `dropped` when there is none.
std::string shown(std::string_view stored) {
  const auto view =
      routes::UserActionView::from_metadata_action(eros::core::json::parse_value(stored).value());
  return view ? text_of(*view) : "dropped";
}

} // namespace

TEST_CASE("history::a stored action is shown in field order") {
  // Fields a type does not use are served all the same; unknown ones are not.
  CHECK(shown(R"({"response":"accept","quantity":2,"item":"tea","fkk":true,"zz":1,"name":"x",)"
              R"("type":"give"})") ==
        R"({"type":"give","item":"tea","name":"x","quantity":2,"fkk":true,"response":"accept"})");
  CHECK(shown(R"({"type":"tip","amount_usd":5,"response":null})") ==
        R"({"type":"tip","amount_usd":5.0})");
  CHECK(
      shown(R"({"type":"date","content":"c","place":"p","duration":"mid","response":"refuse"})") ==
      R"({"type":"date","duration":"mid","place":"p","content":"c","response":"refuse"})");
  CHECK(shown(R"({"type":"gift","kind":"clothing","name":"hat"})") ==
        R"({"type":"gift","kind":"clothing","name":"hat"})");
  CHECK(shown(R"({"type":"ask_for_dance","style":"tango"})") ==
        R"({"type":"dance_together","style":"tango"})");
}

TEST_CASE("history::an act and custom clothing are shown as base64") {
  CHECK(shown(R"({"type":"sex_together","name":"abc","active":"user","remain_clothing":)"
              R"({"active":{"custom":"socks"},"passive":"half_naked"}})") ==
        R"({"type":"sex_together","name_base64":"YWJj","active":"user","remain_clothing":)"
        R"({"active":{"custom_base64":"c29ja3M="},"passive":"half_naked"}})");
  // A name that is no string encodes as the empty one.
  CHECK(shown(R"({"type":"sex_together","name":null,"remain_clothing":true})") ==
        R"({"type":"sex_together","name_base64":"","remain_clothing":true})");
  // Another action's name stays as it is.
  CHECK(shown(R"({"type":"gift","kind":"item","name":"abc"})").contains(R"("name":"abc")"));
}

TEST_CASE("history::an action that does not parse is dropped") {
  for (const std::string_view stored : {
           R"("kiss")",
           "null",
           "[\"kiss\"]",
           "{}",
           R"({"type":"wave"})",
           R"({"type":"give","item":"moon"})",
           R"({"type":"tip","amount_usd":"5"})",
           R"({"type":"kiss","response":"maybe"})",
           R"({"type":"sex_together","remain_clothing":{"other":"full_naked"}})",
       }) {
    INFO(stored);
    CHECK(shown(stored) == "dropped");
  }
}

TEST_CASE("history::occasions by name") {
  for (const std::string_view name : {
           "holiday",
           "birthday",
           "first_meet",
           "returning",
           "just_opened",
           "check_in",
           "event",
           "life_choice",
           "cold_war",
       }) {
    const auto occasion = routes::GreetingOccasion_from_name(name);
    CHECK(occasion.transform(routes::as_str) == name);
  }
  CHECK(routes::GreetingOccasion_from_name("Holiday") == std::nullopt);
  CHECK(routes::GreetingOccasion_from_name("") == std::nullopt);
}

TEST_CASE("history::the affinity snapshot") {
  auto affinity = eros::core::Affinity::unrecorded();
  affinity.warmth = 0.5;
  affinity.trust = -0.5;
  affinity.intrigue = -0.25;
  affinity.intimacy = 0.75;
  affinity.patience = 0.25;
  affinity.tension = 0.25;
  affinity.ghost_streak = 1;
  affinity.total_ghosts = 3;
  affinity.relationship.status = eros::core::RelationshipStatus::Dating;
  affinity.relationship.cold_war_since = at("2026-12-01T00:00:00Z");
  affinity.updated_at = at("2026-12-01T10:00:00.250Z");
  const auto relation = eros::core::relation_name(
      affinity.relationship.status, affinity.bond_tier_signed(), affinity.chem_tier_signed());
  REQUIRE(relation.has_value());
  StructWriter w;
  routes::write_affinity_snapshot(w, affinity);
  CHECK(w.text() ==
        std::format(R"({{"warmth":0.5,"trust":-0.5,"intrigue":-0.25,"intimacy":0.75,)"
                    R"("patience":0.25,"tension":0.25,"ghost_streak":1,"total_ghosts":3,)"
                    R"("updated_at":"2026-12-01T10:00:00.250+00:00","bond":-0.375,"chemistry":0.5,)"
                    R"("bond_tier":-3,"chem_tier":{},"bond_label":"hatred","chemistry_label":"{}",)"
                    R"("relationship_status":"dating","cold_war":true,"composed_relation":"{}"}})",
                    affinity.chem_tier_signed(), as_key(affinity.chemistry_label()),
                    relation ? relation->key : ""));
}

namespace {

// Session `d1` with one row of each kind an entry shows, `d5` a date's sub-session, `d7` a group.
const std::string& entries_sql() {
  static const std::string kSql = R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  (:d5, :c1, :b1, 'activity'), (:d6, :c1, :b1, 'activity'), (:d7, :c1, NULL, 'group');
INSERT INTO engine.chat_messages
  (id, session_id, role, content, sent_at, client_msg_id, channel, read_at, user_message_id,
   metadata, reaction, reacted_at) VALUES
  (:01, :d1, 'user', '你好 "x"', '2026-12-01T10:00:01Z', 'm-1', NULL, '2026-12-01T10:00:02Z', NULL,
   '{"action": {"type": "kiss", "response": "accept"}}', NULL, NULL),
  (:02, :d1, 'assistant', 'hi', '2026-12-01T10:00:02.123456Z', NULL, 'product_qa', NULL, :01,
   '{"image": null}', '👍', '2026-12-01T11:00:00Z'),
  (:03, :d1, 'user', 'q', '2026-12-01T10:00:03Z', NULL, NULL, NULL, NULL,
   '{"reply_to_message_id": "00000000-0000-0000-0000-000000000002", "action": "bad"}', NULL, NULL),
  (:04, :d1, 'user', 'r', '2026-12-01T10:00:04Z', NULL, NULL, NULL, NULL,
   '{"reply_to_message_id": 5, "proactive": "unheard_of"}', NULL, NULL),
  (:05, :d1, 'assistant', 'ask', '2026-12-01T10:00:05Z', NULL, NULL, NULL, NULL,
   '{"proactive": "life_choice"}', NULL, NULL),
  (:06, :d1, 'assistant', 'old ask', '2026-12-01T10:00:06Z', NULL, NULL, NULL, NULL,
   '{"proactive": "life_choice"}', NULL, NULL),
  (:07, :d1, 'assistant', 'answered', '2026-12-01T10:00:07Z', NULL, NULL, NULL, NULL, NULL, NULL,
   NULL),
  (:08, :d1, 'user', 'date', '2026-12-01T10:00:08Z', NULL, NULL, NULL, NULL, NULL, NULL, NULL),
  (:09, :d1, 'user', 'past date', '2026-12-01T10:00:09Z', NULL, NULL, NULL, NULL, NULL, NULL,
   NULL),
  (:71, :d7, 'user', 'all', '2026-12-01T10:00:01Z', NULL, NULL, NULL, NULL, NULL, NULL, NULL),
  (:72, :d7, 'user', 'quiet', '2026-12-01T10:00:02Z', NULL, NULL, NULL, NULL, NULL, NULL, NULL);
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, speaker_session_id)
VALUES (:73, :d7, 'assistant', 'me', '2026-12-01T10:00:03Z', :d1);
INSERT INTO engine.chat_message_reactions (message_id, member_session_id, emoji, reacted_at)
VALUES (:71, NULL, '🎉', '2026-12-01T10:00:05Z'), (:71, :d1, '👍', '2026-12-01T10:00:04Z');
INSERT INTO engine.life_choices (id, session_id, kind, status, asked_at, resolved_at, message_id)
VALUES
  (:e1, :d1, 'confess', 'pending', now() - interval '2 hours', NULL, :05),
  (:e2, :d1, 'propose', 'pending', now() - interval '26 hours', NULL, :06),
  (:e3, :d1, 'eat_together', 'accepted', now(), '2026-12-01T12:00:00Z', :07);
INSERT INTO engine.persona_events
  (id, instance_id, session_id, event_key, kind, started_at, ends_at) VALUES
  (:ea, :b1, :d1, 'activity:1', 'on_a_date', '2026-12-01T10:00:08Z', '2126-12-01T10:00:08Z');
INSERT INTO engine.activities
  (id, session_id, sub_session_id, message_id, event_id, duration, place, content, settled_at)
VALUES
  (:a5, :d1, :d5, :08, :ea, 'short', 'pier', 'walk', NULL),
  (:a6, :d1, :d6, :09, NULL, 'mid', 'cafe', 'tea', '2026-12-02T00:00:00Z');
INSERT INTO engine.companion_affinity (id, session_id, user_id, instance_id)
VALUES (:aa, :d1, :c1, :b1);
INSERT INTO engine.companion_affinity_events
  (affinity_id, event_type, context, effective_deltas, effective_line_deltas, label_changes)
VALUES
  (:aa, 'activity', '{"activity_id": "00000000-0000-0000-0000-0000000000a6"}',
   '{"warmth": 0, "trust": 0.25, "intrigue": 0, "intimacy": 0, "patience": 0, "tension": 0}',
   '{"bond": 0.125, "chemistry": 0}', '{"bond": {"from": "acquaintance", "to": "friend"}}');
)";
  static const std::string kExpanded = [] {
    std::string sql = kSql;
    for (const std::string_view tail : {
             "d1", "d5", "d6", "d7", "c1", "b1", "01", "02", "03", "04", "05", "06", "07",
             "08", "09", "71", "72", "73", "e1", "e2", "e3", "ea", "a5", "a6", "aa",
         }) {
      // An id is named after a `(` or a space, where no time has a colon.
      for (const char before : {'(', ' '}) {
        sql = replaced(std::move(sql), std::format("{}:{}", before, tail),
                       std::format("{}'{}'", before, uid(tail)));
      }
    }
    return sql;
  }();
  return kExpanded;
}

// What both histories say of `entries_sql`'s rows after their own fields, by row.
std::vector<std::string> expected_marks() {
  const std::string id_of = "00000000-0000-0000-0000-0000000000";
  return {
      R"(,"action":{"type":"kiss","response":"accept"}})",
      R"(,"image":true,"user_message_id":")" + id_of +
          R"(01","reaction":{"emoji":"👍","reacted_at":"2026-12-01T11:00:00Z"}})",
      R"(,"reply_to_message_id":")" + id_of + R"(02"})",
      "}",
      R"(,"occasion":"life_choice","life_choice":{"id":")" + id_of +
          R"(e1","kind":"confess","status":"pending","resolved_at":null}})",
      R"(,"occasion":"life_choice","life_choice":{"id":")" + id_of +
          R"(e2","kind":"propose","status":"expired","resolved_at":null}})",
      R"(,"life_choice":{"id":")" + id_of +
          R"(e3","kind":"eat_together","status":"accepted","resolved_at":"2026-12-01T12:00:00Z"}})",
      R"(,"activity":{"id":")" + id_of + R"(a5","sub_session_id":")" + id_of +
          R"(d5","duration":"short","place":"pier","content":"walk","status":"ongoing",)"
          R"("started_at":"2026-12-01T10:00:08Z","ends_at":"2126-12-01T10:00:08Z"}})",
      R"(,"activity":{"id":")" + id_of + R"(a6","sub_session_id":")" + id_of +
          R"(d6","duration":"mid","place":"cafe","content":"tea","status":"settled",)"
          R"("started_at":null,"ends_at":null,)"
          R"("effective_deltas_computed":{"bond":0.125,"chemistry":0.0},)"
          R"("label_changes":{"bond":{"from":"acquaintance","to":"friend"}}}})",
  };
}

std::string joined(const std::vector<std::string>& heads, const std::vector<std::string>& marks) {
  std::string out;
  for (std::size_t i = 0; i < heads.size(); ++i) {
    out += (i == 0 ? "" : ",") + heads[i] + marks.at(i);
  }
  return out;
}

} // namespace

TEST_CASE("history::both routes show what a row carries", "[db]") {
  const TestDatabase database;
  const TestServer server(
      [&](asio::io_context& io) { return seeded_router(io, database, entries_sql()); });
  const std::string id_of = R"({"id":"00000000-0000-0000-0000-0000000000)";
  const std::string session = uid("d1");

  const std::string facts = R"(","extracted_facts":null)";
  const std::vector<std::string> canonical{
      id_of + R"(01","role":"user","content":"你好 \"x\"","sent_at":"2026-12-01T10:00:01Z)" +
          facts + R"(,"read_at":"2026-12-01T10:00:02Z")",
      id_of + R"(02","role":"assistant","content":"hi","sent_at":"2026-12-01T10:00:02.123456Z)" +
          facts + R"(,"channel":"product_qa")",
      id_of + R"(03","role":"user","content":"q","sent_at":"2026-12-01T10:00:03Z)" + facts,
      id_of + R"(04","role":"user","content":"r","sent_at":"2026-12-01T10:00:04Z)" + facts,
      id_of + R"(05","role":"assistant","content":"ask","sent_at":"2026-12-01T10:00:05Z)" + facts,
      id_of + R"(06","role":"assistant","content":"old ask","sent_at":"2026-12-01T10:00:06Z)" +
          facts,
      id_of + R"(07","role":"assistant","content":"answered","sent_at":"2026-12-01T10:00:07Z)" +
          facts,
      id_of + R"(08","role":"user","content":"date","sent_at":"2026-12-01T10:00:08Z)" + facts,
      id_of + R"(09","role":"user","content":"past date","sent_at":"2026-12-01T10:00:09Z)" + facts,
  };
  CHECK(body(server, "GET", "/comp/chat/" + session + "/history") ==
        R"({"session_id":")" + session + R"(","messages":[)" + joined(canonical, expected_marks()) +
            R"(],"total":9})");

  const std::string none = R"(","client_msg_id":null,"role":")";
  const std::vector<std::string> slim{
      id_of + R"(01","client_msg_id":"m-1","role":"user","content":"你好 \"x\"","sent_at":)" +
          R"("2026-12-01T10:00:01Z","read_at":"2026-12-01T10:00:02Z")",
      id_of + "02" + none +
          R"(assistant","content":"hi","sent_at":"2026-12-01T10:00:02.123456Z",)" +
          R"("channel":"product_qa")",
      id_of + "03" + none + R"(user","content":"q","sent_at":"2026-12-01T10:00:03Z")",
      id_of + "04" + none + R"(user","content":"r","sent_at":"2026-12-01T10:00:04Z")",
      id_of + "05" + none + R"(assistant","content":"ask","sent_at":"2026-12-01T10:00:05Z")",
      id_of + "06" + none + R"(assistant","content":"old ask","sent_at":"2026-12-01T10:00:06Z")",
      id_of + "07" + none + R"(assistant","content":"answered","sent_at":"2026-12-01T10:00:07Z")",
      id_of + "08" + none + R"(user","content":"date","sent_at":"2026-12-01T10:00:08Z")",
      id_of + "09" + none + R"(user","content":"past date","sent_at":"2026-12-01T10:00:09Z")",
  };
  const std::string entries = "[" + joined(slim, expected_marks()) + "]";
  CHECK(body(server, "GET", "/bff/v1/comp/chat/" + session + "/history") ==
        std::format(R"({{"session_id":"{}","messages":{},"total":9}})", session, entries));

  // The bundled start resumes with the same entries.
  Client client(server.port());
  client.send(post_json("/bff/v1/comp/chat/start", owner(),
                        std::format(R"({{"instance_id":"{}"}})", uid("b1"))));
  CHECK(read_answer(client).body ==
        std::format(R"({{"session_id":"{}","instance_id":"{}","persona_name":"Aria",)"
                    R"("is_new":false,"history":{}}})",
                    session, uid("b1"), entries));

  // A group's rows show its members' reactions, the oldest first, and who spoke.
  for (const std::string_view path : {"/comp/chat/", "/bff/v1/comp/chat/"}) {
    const std::string page = body(server, "GET", std::string{path} + uid("d7") + "/history");
    CHECK(page.contains(R"("reactions":[{"member_session_id":")" + session +
                        R"(","emoji":"👍","reacted_at":"2026-12-01T10:00:04Z"},)" +
                        R"({"emoji":"🎉","reacted_at":"2026-12-01T10:00:05Z"}]})"));
    CHECK(page.find(R"("reactions")") == page.rfind(R"("reactions")"));
    CHECK(page.contains(R"(,"speaker_session_id":")" + session + R"("}],"total":3})"));
  }
}

TEST_CASE("history::pages and cursors", "[db]") {
  const TestDatabase database;
  // Twelve rows; 04, 05 and 06 were sent at the same instant.
  std::string sql;
  for (int i = 1; i <= 12; ++i) {
    sql += std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) "
                       "VALUES ('{}', '{}', 'user', 'x', '2026-12-01T10:00:{:02}Z');\n",
                       uid(std::format("{:02}", i)), uid("d1"), i == 5 || i == 6 ? 4 : i);
  }
  sql += std::format("INSERT INTO engine.chat_messages (id, session_id, role, content) "
                     "VALUES ('{}', '{}', 'user', 'x');\n",
                     uid("99"), uid("d2"));
  const TestServer server([&](asio::io_context& io) { return seeded_router(io, database, sql); });
  const std::string canonical = "/comp/chat/" + uid("d1") + "/history";
  const std::string slim = "/bff/v1" + canonical;

  CHECK(ids_of(body(server, "GET", canonical + "?limit=0")) == "12");
  CHECK(ids_of(body(server, "GET", canonical + "?limit=2&offset=-3")) == "11 12");
  CHECK(ids_of(body(server, "GET", canonical + "?limit=3&offset=9")) == "01 02 03");
  CHECK(body(server, "GET", canonical + "?offset=12") ==
        R"({"session_id":")" + uid("d1") + R"(","messages":[],"total":0})");
  CHECK(ids_of(body(server, "GET", slim + "?limit=2&offset=1")) == "10 11");

  const auto cursor = [&](std::string_view name, std::string_view tail, int limit) {
    return ids_of(
        body(server, "GET", std::format("{}?{}={}&limit={}", slim, name, uid(tail), limit)));
  };
  CHECK(cursor("before", "05", 2) == "03 04");
  CHECK(cursor("before", "01", 5).empty());
  CHECK(cursor("after", "05", 2) == "06 07");
  CHECK(cursor("after", "12", 5).empty());
  CHECK(cursor("around", "05", 5) == "03 04 05 06 07");
  CHECK(cursor("around", "05", 1) == "05");
  CHECK(cursor("around", "05", 2) == "05 06");
  // The short side is not made up.
  CHECK(cursor("around", "01", 5) == "01 02 03");
  CHECK(cursor("around", "12", 5) == "10 11 12");

  refused(ask(server, "GET", slim + "?before=" + uid("99")), 404,
          error_body("not_found", "not found: no such message"));
  refused(ask(server, "GET", slim + "?before=" + uid("01") + "&after=" + uid("02")), 400,
          error_body("bad_request", "bad request: at most one of before / after / around"));

  // The query is read before the session is looked up, the cursors are counted after.
  const std::string unknown = "/bff/v1/comp/chat/" + uid("ff") + "/history";
  refused(ask(server, "GET", unknown + "?limit=x"), 400,
          "Failed to deserialize query string: limit: invalid digit found in string");
  refused(ask(server, "GET", unknown + "?before=" + uid("01") + "&after=" + uid("02")), 404,
          error_body("not_found", "not found: session not found"));
  for (const std::string& path : {canonical, slim}) {
    refused(ask(server, "GET", path, id(uid("c2"))), 403,
            error_body("forbidden", "forbidden: not your session"));
  }

  // The size of the bundled history is held to 1..=50; a new session has none.
  const auto start = [&](std::string_view more) {
    Client client(server.port());
    client.send(post_json("/bff/v1/comp/chat/start", owner(),
                          std::format(R"({{"instance_id":"{}"{}}})", uid("b1"), more)));
    return read_answer(client).body;
  };
  CHECK(ids_of(start(R"(,"history_limit":0)")) == "12");
  CHECK(ids_of(start(R"(,"history_limit":-9223372036854775808)")) == "12");
  CHECK(ids_of(start(R"(,"history_limit":99)")).size() == (12 * 3) - 1);
  CHECK(start(R"(,"force_new":true)").ends_with(R"("is_new":true,"history":[]})"));
  CHECK(start(R"(,"history_limit":"1")") ==
        "Failed to deserialize the JSON body into the target type: history_limit: invalid type: "
        "string \"1\", expected i64 at line 1 column 73");
}

TEST_CASE("history::the image request of a stored turn", "[db]") {
  const TestDatabase database;
  std::string sql;
  const auto message = [&](std::string_view tail, std::string_view metadata) {
    sql += std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, metadata) "
                       "VALUES ('{}', '{}', 'assistant', 'x', {});\n",
                       uid(tail), uid("d1"), metadata);
  };
  const auto event = [&](std::string_view tail, std::string_view session, std::string_view prompt) {
    sql += std::format("INSERT INTO engine.chat_images_events (id, source, user_id, session_id, "
                       "status, inputs, composed_prompt, attempts) VALUES ('{}', "
                       "'chat_reply_image', '{}', '{}', 'ok', '{{}}', {}, 1);\n",
                       uid(tail), uid("c1"), uid(session), prompt);
  };
  event("e1", "d1", "'a cat 猫'");
  event("e2", "d1", "NULL");
  event("e3", "d2", "'another session'");
  message("01", std::format(R"('{{"image": {{"compose_event_id": "{0}", "image_ref": "previous", )"
                            R"("aspect_ratio": "3:4", "companion": {{"instance_id": "{1}", )"
                            R"("member_session_id": "{2}"}}}}}}')",
                            uid("e1"), uid("b2"), uid("d2")));
  message("02", std::format(R"('{{"image": {{"compose_event_id": "{}", "image_ref": 1, )"
                            R"("companion": {{"instance_id": "x"}}}}}}')",
                            uid("e1")));
  message("03", "NULL");
  message("04", R"('{"image": null}')");
  message("05", R"('{"image": {"compose_event_id": "x"}}')");
  message("06", std::format(R"('{{"image": {{"compose_event_id": "{}"}}}}')", uid("e2")));
  message("07", std::format(R"('{{"image": {{"compose_event_id": "{}"}}}}')", uid("e3")));
  const TestServer server([&](asio::io_context& io) { return seeded_router(io, database, sql); });
  const auto path = [](std::string_view tail) {
    return std::format("/comp/chat/{}/messages/{}/image-request", uid("d1"), uid(tail));
  };

  CHECK(
      body(server, "GET", path("01")) ==
      std::format(R"({{"message_id":"{}","composed_prompt":"YSBjYXQg54yr","image_ref":"previous",)"
                  R"("aspect_ratio":"3:4","companion":{{"member_session_id":"{}",)"
                  R"("instance_id":"{}"}}}})",
                  uid("01"), uid("d2"), uid("b2")));
  CHECK(body(server, "GET", path("02")) ==
        std::format(R"({{"message_id":"{}","composed_prompt":"YSBjYXQg54yr"}})", uid("02")));
  const auto missing = [&](std::string_view tail, std::string_view why) {
    refused(ask(server, "GET", path(tail)), 404,
            error_body("not_found", std::format("not found: {}", why)));
  };
  missing("99", "no such message");
  missing("03", "not an image turn");
  missing("04", "prompt unavailable (compose event was never recorded)");
  missing("05", "prompt unavailable (compose event was never recorded)");
  missing("06", "prompt unavailable");
  missing("07", "prompt unavailable");
  refused(ask(server, "GET", path("01"), id(uid("c2"))), 403,
          error_body("forbidden", "forbidden: not your session"));
}

TEST_CASE("history::sessions, profiles, reading and archiving", "[db]") {
  const TestDatabase database;
  const std::string sql = std::format(
      R"(
UPDATE engine.chat_sessions SET last_active_at = '2026-12-01T10:00:00Z' WHERE id = '{0}';
UPDATE engine.chat_sessions SET last_active_at = '2026-12-01T11:00:00Z', is_converted = true
 WHERE id = '{1}';
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('{2}', '{4}', NULL, 'group'), ('{3}', '{4}', '{5}', 'activity');
INSERT INTO engine.chat_messages (session_id, role, content) VALUES
  ('{0}', 'user', 'a'), ('{0}', 'assistant', 'b'), ('{0}', 'system_error', 'c');
INSERT INTO engine.human_insights (user_id, occupation, interests, updated_at)
VALUES ('{4}', 'baker', '{{tea,chess}}', '2026-12-01T10:00:00.5Z');
INSERT INTO engine.character_insights (instance_id, location, likes, updated_at)
VALUES ('{5}', 'Oslo', '{{rain}}', '2026-12-01T10:00:00Z');
)",
      uid("d1"), uid("d2"), uid("d7"), uid("d5"), uid("c1"), uid("b1"));
  const TestServer server([&](asio::io_context& io) { return seeded_router(io, database, sql); });
  const std::string others = error_body("forbidden", "forbidden: not your data");
  const Uuid other = id(uid("c2"));

  const std::string sessions = "/comp/chat/" + uid("c1") + "/sessions";
  CHECK(body(server, "GET", sessions) ==
        std::format(R"({{"user_id":"{}","sessions":[{{"session_id":"{}","instance_id":"{}",)"
                    R"("is_converted":true,"last_active_at":"2026-12-01T11:00:00Z",)"
                    R"("channel":"voice"}},{{"session_id":"{}","instance_id":"{}",)"
                    R"("is_converted":false,"last_active_at":"2026-12-01T10:00:00Z",)"
                    R"("channel":"text"}}]}})",
                    uid("c1"), uid("d2"), uid("b1"), uid("d1"), uid("b1")));
  refused(ask(server, "GET", sessions, other), 403, others);

  CHECK(body(server, "GET", "/comp/user/" + uid("c1") + "/profile") ==
        R"({"user_id":")" + uid("c1") +
            R"(","occupation":"baker","mbti_guess":null,"love_values":null,"emotional_needs":null,)"
            R"("life_rhythm":null,"interests":["tea","chess"],"personality_traits":[],)"
            R"("deal_breakers":[],"education":null,"education_level":null,"education_status":null,)"
            R"("family":null,"relationship_history":null,"social_pattern":null,)"
            R"("future_plans":null,"finance_status":null,"kinks":[],"ideology":null,)"
            R"("mental_health":null,"updated_at":"2026-12-01T10:00:00.500Z"})");
  CHECK(body(server, "GET", "/comp/user/" + uid("c2") + "/profile", other)
            .ends_with(R"("mental_health":null,"updated_at":null})"));
  refused(ask(server, "GET", "/comp/user/" + uid("c1") + "/profile", other), 403, others);

  const std::string character = "/comp/instance/" + uid("b1") + "/profile";
  CHECK(body(server, "GET", character) ==
        R"({"instance_id":")" + uid("b1") +
            R"(","location":"Oslo","occupation":null,"current_situation":null,"desires":null,)"
            R"("vulnerabilities":null,"habits":null,"personal_values":null,"likes":["rain"],)"
            R"("dislikes":[],"relationships":[],"updated_at":"2026-12-01T10:00:00Z"})");
  CHECK(body(server, "GET", "/comp/instance/" + uid("b2") + "/profile", other)
            .ends_with(R"("relationships":[],"updated_at":null})"));
  refused(ask(server, "GET", character, other), 403, others);
  const std::string no_instance = error_body("not_found", "not found: no such instance");
  refused(ask(server, "GET", "/comp/instance/" + uid("ff") + "/profile"), 404, no_instance);

  // Every row the user did not write, once.
  const std::string read = "/comp/chat/" + uid("d1") + "/read";
  CHECK(body(server, "POST", read) == R"({"session_id":")" + uid("d1") + R"(","marked":2})");
  CHECK(body(server, "POST", read) == R"({"session_id":")" + uid("d1") + R"(","marked":0})");
  refused(ask(server, "POST", read, other), 403,
          error_body("forbidden", "forbidden: not your session"));

  const std::string archive = "/comp/instance/" + uid("b1") + "/sessions";
  refused(ask(server, "DELETE", archive, other), 403, others);
  refused(ask(server, "DELETE", "/comp/instance/" + uid("ff") + "/sessions"), 404, no_instance);
  CHECK(body(server, "DELETE", archive) ==
        R"({"instance_id":")" + uid("b1") + R"(","archived_sessions":3})");
  CHECK(body(server, "DELETE", archive) ==
        R"({"instance_id":")" + uid("b1") + R"(","archived_sessions":0})");
  CHECK(body(server, "GET", sessions) == R"({"user_id":")" + uid("c1") + R"(","sessions":[]})");
  // An archived session is gone from every route that asks for one.
  const std::string gone = error_body("not_found", "not found: session not found");
  refused(ask(server, "GET", "/comp/chat/" + uid("d1") + "/history"), 404, gone);
  refused(ask(server, "POST", read), 404, gone);
  CHECK(body(server, "GET", character).contains(R"("location":null)"));
}

TEST_CASE("history::paths are read before anything else") {
  const TestServer server(routes::router(test_state({})));
  const std::string good = uid("d1");
  const auto path_of = [](std::string_view session, std::string_view message) {
    return std::format("/comp/chat/{}/messages/{}/image-request", session, message);
  };
  // Both segments must be UTF-8 before the first is parsed.
  refused(ask(server, "GET", path_of("x", "%ff")), 400,
          "Invalid URL: Invalid UTF-8 in `message_id`");
  refused(ask(server, "GET", path_of("x", "y")), 400,
          "Invalid URL: Cannot parse `session_id` with value `x`: UUID parsing failed: invalid "
          "character: found `x` at 0");
  refused(ask(server, "GET", path_of(good, "y")), 400,
          "Invalid URL: Cannot parse `message_id` with value `y`: UUID parsing failed: invalid "
          "character: found `y` at 0");
  // The two routes at one position name their own parameter, and the path comes before the query.
  CHECK(ask(server, "GET", "/comp/chat/x/history?limit=x").body.contains("`session_id`"));
  CHECK(ask(server, "GET", "/comp/chat/x/sessions").body.contains("`user_id`"));
  refused(ask(server, "GET", "/comp/chat/" + good + "/history?offset=1&limit=1&limit=2"), 400,
          "Failed to deserialize query string: duplicate field `limit`");
}
