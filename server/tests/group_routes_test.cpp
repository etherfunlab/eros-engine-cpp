// SPDX-License-Identifier: MIT
// The management routes of groups over a migrated database: their bodies, their refusals and the
// order those come in, and what two requests on one group do to each other.
#include "support/app_test.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::bearer;
using eros::server::testing::Reply;
using eros::server::testing::RouteServer;
using eros::server::testing::run_until_done;
using eros::store::testing::id;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kStranger = "00000000-0000-0000-0000-0000000000c2";
constexpr std::string_view kNobody = "00000000-0000-0000-0000-0000000000ff";
constexpr std::string_view kSeededGroup = "00000000-0000-0000-0004-000000000001";

// Sessions `...001` to `...009` are text sessions of `kUser`, each with an instance and a genome of
// its own; `...010` is a second session of the first one's instance, `...011` one of a BYOC
// instance, `...012` one without an instance, `...013` a voice session, `...014` an archived one,
// and `...020` the stranger's.
constexpr std::string_view SEED = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt)
  SELECT format('00000000-0000-0000-0001-%s', lpad(n::text, 12, '0'))::uuid, 'seed-' || n, 'p'
    FROM generate_series(1, 9) n;
INSERT INTO engine.persona_instances (id, genome_id, owner_uid)
  SELECT format('00000000-0000-0000-0002-%s', lpad(n::text, 12, '0'))::uuid,
         format('00000000-0000-0000-0001-%s', lpad(n::text, 12, '0'))::uuid,
         '00000000-0000-0000-0000-0000000000c1'
    FROM generate_series(1, 9) n;
INSERT INTO engine.persona_instances (id, byoc_key, owner_uid) VALUES
  ('00000000-0000-0000-0002-000000000011', decode(repeat('ab', 32), 'hex'),
   '00000000-0000-0000-0000-0000000000c1');
INSERT INTO engine.chat_sessions (id, user_id, instance_id)
  SELECT format('00000000-0000-0000-0003-%s', lpad(n::text, 12, '0'))::uuid,
         '00000000-0000-0000-0000-0000000000c1',
         format('00000000-0000-0000-0002-%s', lpad(n::text, 12, '0'))::uuid
    FROM generate_series(1, 9) n;
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel, archived) VALUES
  ('00000000-0000-0000-0003-000000000010', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0002-000000000001', 'text', false),
  ('00000000-0000-0000-0003-000000000011', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0002-000000000011', 'text', false),
  ('00000000-0000-0000-0003-000000000012', '00000000-0000-0000-0000-0000000000c1', NULL, 'text',
   false),
  ('00000000-0000-0000-0003-000000000013', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0002-000000000009', 'voice', false),
  ('00000000-0000-0000-0003-000000000014', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0002-000000000009', 'text', true),
  ('00000000-0000-0000-0003-000000000020', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2', 'text', false);
)";

std::string session(int n) { return std::format("00000000-0000-0000-0003-{:012}", n); }

std::string creation(const std::vector<int>& members, std::string_view title = "null") {
  std::string ids;
  for (const int n : members) {
    ids += std::format("{}\"{}\"", ids.empty() ? "" : ",", session(n));
  }
  return std::format(R"({{"title":{},"member_session_ids":[{}]}})", title, ids);
}
std::string member(int n) { return std::format(R"({{"member_session_id":"{}"}})", session(n)); }

std::string headers(std::string_view user, bool json) {
  return std::format("authorization: Bearer {}\r\n{}", bearer(id(user)),
                     json ? "content-type: application/json\r\n" : "");
}

class Groups {
public:
  Groups() : server_(std::make_shared<const Env>(), SEED) {}

  [[nodiscard]] Reply send(std::string_view method, std::string_view path,
                           std::string_view body = "", std::string_view user = kUser) const {
    return server_.call(method, path, headers(user, !body.empty()), body);
  }
  [[nodiscard]] Reply create(const std::vector<int>& members,
                             std::string_view title = "null") const {
    return send("POST", "/v2/comp/group", creation(members, title));
  }
  // The path of a new group with these members.
  [[nodiscard]] std::string made(const std::vector<int>& members) const {
    const Reply reply = create(members);
    if (reply.status != 200) {
      throw std::runtime_error("no group: " + reply.body);
    }
    return "/v2/comp/group/" + reply.json()["group_id"].get<std::string>();
  }
  [[nodiscard]] Reply add(const std::string& group, int n) const {
    return send("POST", group + "/members", member(n));
  }

  std::string text(std::string sql) { return server_.text(std::move(sql)); }
  void run(std::string sql) { server_.run(std::move(sql)); }
  [[nodiscard]] std::string url() const { return server_.url(); }

private:
  RouteServer server_;
};

// A transaction of another connection that has run `sql`, until `commit`.
class OpenTransaction {
public:
  OpenTransaction(const std::string& url, const std::string& sql)
      : pool_(run_until_done(io_, eros::store::build(io_.get_executor(), url)).value()),
        connection_(run_until_done(io_, pool_.acquire()).value()) {
    execute("BEGIN;" + sql);
  }
  void commit() { execute("COMMIT;"); }

private:
  void execute(std::string sql) {
    if (!run_until_done(io_, eros::store::execute_script(*connection_, std::move(sql)))) {
      throw std::runtime_error("the open transaction failed");
    }
  }

  boost::asio::io_context io_;
  eros::store::Pool pool_;
  eros::store::PoolConnection connection_;
};

// The answer to a request that came while a transaction that ran `sql` was open, and had to wait
// for its commit.
Reply blocked_by(Groups& groups, const std::string& sql, std::string_view method,
                 const std::string& path, const std::string& body) {
  OpenTransaction other(groups.url(), sql);
  auto reply = std::async(std::launch::async, [&] { return groups.send(method, path, body); });
  bool waits = false;
  for (int i = 0; i < 1000 && !waits; ++i) {
    waits = groups.text("SELECT (count(*) > 0)::text FROM pg_stat_activity WHERE datname = "
                        "current_database() AND wait_event_type = 'Lock'") == "true";
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  other.commit();
  CHECK(waits);
  return reply.get();
}

std::string members_of(const Reply& reply) {
  std::string out;
  const Value group = reply.json();
  for (const Value& one : group["members"]) {
    out += (out.empty() ? "" : ",") + one["member_session_id"].get<std::string>().substr(33);
  }
  return out;
}

// A refusal: its status and its whole body.
struct Refusal {
  unsigned status;
  std::string_view body;
};

bool refuses(const Reply& reply, const Refusal& want) {
  CHECK(reply.status == want.status);
  CHECK(reply.body == want.body);
  return reply.status == want.status && reply.body == want.body;
}

constexpr Refusal kGroupNotFound{
    .status = 404,
    .body = R"({"code":"group_not_found",)"
            R"("message":"group not found",)"
            R"("user_message":"群聊不存在"})",
};
constexpr Refusal kSessionNotFound{
    .status = 404,
    .body = R"({"code":"session_not_found",)"
            R"("message":"member session not found",)"
            R"("user_message":"会话不存在"})",
};
constexpr Refusal kMemberNotFound{
    .status = 404,
    .body = R"({"code":"member_not_found",)"
            R"("message":"the session is not a member of this group",)"
            R"("user_message":"这个角色不在群里"})",
};
constexpr Refusal kWrongChannel{
    .status = 409,
    .body = R"({"code":"wrong_channel",)"
            R"("message":"member session is not a text session",)"
            R"("user_message":"会话类型不匹配"})",
};
constexpr Refusal kArchived{
    .status = 409,
    .body = R"({"code":"session_archived",)"
            R"("message":"member session is archived",)"
            R"("user_message":"这段关系已归档"})",
};
constexpr Refusal kByoc{
    .status = 400,
    .body = R"({"code":"byoc_unsupported",)"
            R"("message":"group chat does not serve a BYOC instance",)"
            R"("user_message":"请求无效"})",
};
constexpr Refusal kAlreadyMember{
    .status = 409,
    .body = R"({"code":"instance_already_member",)"
            R"("message":"the persona is already in the group",)"
            R"("user_message":"这个角色已经在群里了"})",
};
constexpr Refusal kFull{
    .status = 409,
    .body = R"({"code":"group_full",)"
            R"("message":"the group already has 7 members",)"
            R"("user_message":"群里最多 7 位角色"})",
};
constexpr Refusal kInvalidTitle{
    .status = 422,
    .body =
        R"({"code":"invalid_title",)"
        R"("message":"title must be 1 to 64 characters after trimming, with no control character",)"
        R"("user_message":"群名称无效"})",
};
constexpr Refusal kNoMembers{
    .status = 422,
    .body = R"({"code":"unprocessable",)"
            R"("message":"member_session_ids must not be empty",)"
            R"("user_message":"请至少选择一位角色"})",
};

} // namespace

TEST_CASE("group_routes::a_group_as_the_client_reads_it", "[db]") {
  Groups groups;
  groups.run(R"(
INSERT INTO engine.chat_sessions (id, user_id, channel, title, created_at, last_active_at) VALUES
  ('00000000-0000-0000-0004-000000000001', '00000000-0000-0000-0000-0000000000c1', 'group',
   '周末 "爬山"', '2026-12-01T10:00:00Z', '2026-12-01T10:00:00.5Z');
INSERT INTO engine.chat_session_members (group_session_id, member_session_id, joined_at) VALUES
  ('00000000-0000-0000-0004-000000000001', '00000000-0000-0000-0003-000000000002',
   '2026-12-01T10:00:00.000001Z'),
  ('00000000-0000-0000-0004-000000000001', '00000000-0000-0000-0003-000000000001',
   '2026-12-01T10:00:01Z');
)");
  const std::string path = "/v2/comp/group/" + std::string(kSeededGroup);
  const std::string head =
      R"({"group_id":"00000000-0000-0000-0004-000000000001","title":"周末 \"爬山\"","members":[)"
      R"({"member_session_id":"00000000-0000-0000-0003-000000000002",)"
      R"("instance_id":"00000000-0000-0000-0002-000000000002",)"
      R"("joined_at":"2026-12-01T10:00:00.000001Z"},)"
      R"({"member_session_id":"00000000-0000-0000-0003-000000000001",)"
      R"("instance_id":"00000000-0000-0000-0002-000000000001",)"
      R"("joined_at":"2026-12-01T10:00:01Z"}],"created_at":"2026-12-01T10:00:00Z",)"
      R"("last_active_at":"2026-12-01T10:00:00.500Z","last_message":)";
  const std::string empty = head + R"(null,"unread_count":0})";
  CHECK(groups.send("GET", path).body == empty);
  CHECK(groups.send("GET", "/v2/comp/groups").body == R"({"groups":[)" + empty + "]}");
  CHECK(groups.send("GET", "/v2/comp/groups", "", kStranger).body == R"({"groups":[]})");

  groups.run(R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES
  ('00000000-0000-0000-0005-000000000001', '00000000-0000-0000-0004-000000000001', 'user',
   ' 早 ', '2026-12-01T10:00:02Z');
)");
  CHECK(groups.send("GET", path).body ==
        head + R"({"message_id":"00000000-0000-0000-0005-000000000001","role":"user",)"
               R"("speaker_session_id":null,"preview":"早","is_image":false,)"
               R"("sent_at":"2026-12-01T10:00:02Z"},"unread_count":0})");
  groups.run(R"(
INSERT INTO engine.chat_messages
  (id, session_id, role, content, metadata, speaker_session_id, sent_at) VALUES
  ('00000000-0000-0000-0005-000000000002', '00000000-0000-0000-0004-000000000001', 'assistant',
   '', '{"image":{}}', '00000000-0000-0000-0003-000000000002', '2026-12-01T10:00:03Z');
)");
  CHECK(groups.send("GET", path).body ==
        head + R"({"message_id":"00000000-0000-0000-0005-000000000002","role":"assistant",)"
               R"("speaker_session_id":"00000000-0000-0000-0003-000000000002","preview":"",)"
               R"("is_image":true,"sent_at":"2026-12-01T10:00:03Z"},"unread_count":1})");
}

TEST_CASE("group_routes::create_patch_add_kick_archive", "[db]") {
  Groups groups;
  const Reply made = groups.create({2, 1}, R"(" 周末爬山 ")");
  REQUIRE(made.status == 200);
  CHECK(made.json()["title"] == "周末爬山");
  CHECK(members_of(made) == "002,001");
  const std::string path = "/v2/comp/group/" + made.json()["group_id"].get<std::string>();

  const Reply added = groups.add(path, 3);
  CHECK(added.status == 200);
  CHECK(members_of(added) == "002,001,003");

  CHECK(groups.send("PATCH", path, R"({"title":"b"})").json()["title"] == "b");
  // Both `null` and no title at all clear it.
  CHECK(groups.send("PATCH", path, R"({"title":null})").json()["title"].is_null());
  CHECK(groups.send("PATCH", path, R"({"title":"c"})").json()["title"] == "c");
  const Reply cleared = groups.send("PATCH", path, "{}");
  CHECK(cleared.status == 200);
  CHECK(cleared.json()["title"].is_null());

  const Reply kicked = groups.send("DELETE", path + "/members/" + session(1));
  CHECK(kicked.status == 204);
  CHECK(kicked.body.empty());
  CHECK(members_of(groups.send("GET", path)) == "002,003");
  CHECK(refuses(groups.send("DELETE", path + "/members/" + session(1)), kMemberNotFound));

  // The last active group comes first.
  const std::string second = groups.made({4});
  groups.run("UPDATE engine.chat_sessions SET last_active_at = now() + interval '1 hour' "
             "WHERE id = '" +
             path.substr(15) + "'");
  const Value listed = groups.send("GET", "/v2/comp/groups").json()["groups"];
  REQUIRE(listed.size() == 2);
  CHECK(listed[0]["group_id"] == path.substr(15));
  CHECK(listed[1]["group_id"] == second.substr(15));

  CHECK(groups.send("DELETE", path).status == 204);
  CHECK(refuses(groups.send("DELETE", path), kGroupNotFound));
  CHECK(refuses(groups.send("GET", path), kGroupNotFound));
  CHECK(refuses(groups.send("PATCH", path, "{}"), kGroupNotFound));
  CHECK(refuses(groups.add(path, 1), kGroupNotFound));
  CHECK(refuses(groups.send("DELETE", path + "/members/" + session(2)), kGroupNotFound));
  CHECK(groups.send("GET", "/v2/comp/groups").json()["groups"].size() == 1);
}

TEST_CASE("group_routes::a_session_that_cannot_join", "[db]") {
  Groups groups;
  const std::string group = groups.made({1});
  const std::vector<std::pair<int, Refusal>> cases{
      {99, kSessionNotFound}, // Unknown.
      {20, kSessionNotFound}, // Another user's.
      {12, kSessionNotFound}, // Without an instance.
      {13, kWrongChannel},    // A voice session.
      {14, kArchived},        // An archived one.
      {11, kByoc},            // Of a BYOC instance.
      {1, kAlreadyMember},    // A member.
      {10, kAlreadyMember},   // Another session of a member's persona.
  };
  for (const auto& [n, want] : cases) {
    CAPTURE(n);
    CHECK(refuses(groups.add(group, n), want));
    // A creation that meets it after a good member leaves nothing behind.
    CHECK(refuses(groups.create({1, n}), want));
  }
  // A group is no member either.
  const std::string other = groups.made({2}).substr(15);
  CHECK(refuses(groups.send("POST", group + "/members",
                            std::format(R"({{"member_session_id":"{}"}})", other)),
                kWrongChannel));
  // The channel is looked at before the archive, the archive before the BYOC instance, and all of
  // them before the seats.
  groups.run("UPDATE engine.chat_sessions SET archived = true WHERE id IN ('" + session(13) +
             "', '" + session(11) + "', '" + session(1) + "')");
  CHECK(refuses(groups.add(group, 13), kWrongChannel));
  CHECK(refuses(groups.add(group, 11), kArchived));
  CHECK(refuses(groups.add(group, 1), kArchived));
  CHECK(members_of(groups.send("GET", group)).empty());
  CHECK(groups.text("SELECT count(*)::text FROM engine.chat_sessions WHERE channel = 'group'") ==
        "2");
}

TEST_CASE("group_routes::seven_members_and_no_more", "[db]") {
  Groups groups;
  CHECK(refuses(groups.create({1, 2, 3, 4, 5, 6, 7, 8}), kFull));
  const std::string group = groups.made({1, 2, 3, 4, 5, 6, 7});
  CHECK(members_of(groups.send("GET", group)) == "001,002,003,004,005,006,007");
  CHECK(refuses(groups.add(group, 8), kFull));
  // A member of the full group is told that, not that it is full.
  CHECK(refuses(groups.add(group, 10), kAlreadyMember));
  // The seat of an archived session is free.
  groups.run("UPDATE engine.chat_sessions SET archived = true WHERE id = '" + session(3) + "'");
  CHECK(members_of(groups.add(group, 8)) == "001,002,004,005,006,007,008");
}

TEST_CASE("group_routes::what_is_checked_first", "[db]") {
  Groups groups;
  const std::string group = groups.made({1});
  // The members, then the title, then the sessions.
  CHECK(refuses(groups.create({}, R"("")"), kNoMembers));
  CHECK(refuses(groups.create({99}, R"("")"), kInvalidTitle));
  // The title before the group; the group before the member.
  const std::string nowhere = "/v2/comp/group/" + std::string(kNobody);
  for (const std::string_view title : {"　　", "a\\u0007b", ""}) {
    CHECK(refuses(groups.send("PATCH", nowhere, std::format(R"({{"title":"{}"}})", title)),
                  kInvalidTitle));
  }
  CHECK(refuses(groups.send("PATCH", nowhere, R"({"title":"a"})"), kGroupNotFound));
  CHECK(refuses(groups.add(nowhere, 99), kGroupNotFound));
  // The path before the body, the body before the group.
  CHECK(groups.send("PATCH", "/v2/comp/group/x", "{").status == 400);
  CHECK(groups.send("PATCH", nowhere, "{").status == 400);
  CHECK(groups.send("POST", nowhere + "/members", "{}").status == 422);
  CHECK(groups.send("DELETE", group + "/members/x").status == 400);
  // A 1:1 session is no group.
  CHECK(refuses(groups.send("GET", "/v2/comp/group/" + session(1)), kGroupNotFound));
  CHECK(refuses(groups.send("DELETE", "/v2/comp/group/" + session(1)), kGroupNotFound));
}

TEST_CASE("group_routes::bodies_as_serde_reads_them", "[db]") {
  Groups groups;
  const std::string group = groups.made({1});
  const auto post = [&](std::string_view body) {
    return groups.send("POST", "/v2/comp/group", body);
  };
  CHECK(post("{}").body.contains("missing field `member_session_ids`"));
  CHECK(post(R"({"member_session_ids":null})").status == 422);
  CHECK(post(R"({"member_session_ids":["x"]})").body.contains("member_session_ids[0]"));
  CHECK(post(std::format(R"({{"member_session_ids":["{}"],"more":1}})", session(2))).status == 200);
  CHECK(post(std::format(R"(["t",["{}"]])", session(2))).json()["title"] == "t");
  CHECK(post("[null]").body.contains("struct CreateGroupRequest with 2 elements"));
  // A title left out of an array is refused, where one left out of an object is none.
  CHECK(
      groups.send("PATCH", group, "[]").body.contains("struct RenameGroupRequest with 1 element"));
  CHECK(groups.send("PATCH", group, R"(["t"])").json()["title"] == "t");
  CHECK(groups.send("PATCH", group, R"({"title":1})").status == 422);
  CHECK(groups.send("POST", group + "/members", "{}")
            .body.contains("missing field `member_session_id`"));
}

TEST_CASE("group_routes::a_stranger_gets_404_and_changes_nothing", "[db]") {
  Groups groups;
  const std::string group = groups.made({1});
  REQUIRE(groups.send("PATCH", group, R"({"title":"keep"})").status == 200);
  const std::string member_path = group + "/members/" + session(1);
  CHECK(refuses(groups.send("GET", group, "", kStranger), kGroupNotFound));
  CHECK(refuses(groups.send("PATCH", group, R"({"title":"x"})", kStranger), kGroupNotFound));
  CHECK(refuses(groups.send("POST", group + "/members", member(20), kStranger), kGroupNotFound));
  CHECK(refuses(groups.send("DELETE", member_path, "", kStranger), kGroupNotFound));
  CHECK(refuses(groups.send("DELETE", group, "", kStranger), kGroupNotFound));
  const Reply kept = groups.send("GET", group);
  CHECK(kept.json()["title"] == "keep");
  CHECK(members_of(kept) == "001");
}

TEST_CASE("group_routes::adds_at_the_same_time", "[db]") {
  Groups groups;
  // How often each status came of adding all of `sessions` at once.
  const auto race = [&](const std::string& group, const std::vector<int>& sessions) {
    std::vector<std::future<Reply>> replies;
    replies.reserve(sessions.size());
    for (const int n : sessions) {
      replies.push_back(std::async(std::launch::async, [&, n] { return groups.add(group, n); }));
    }
    std::vector<std::string> codes;
    for (auto& reply : replies) {
      const Reply got = reply.get();
      codes.push_back(got.status == 200 ? "" : got.json()["code"].get<std::string>());
    }
    std::ranges::sort(codes);
    return codes;
  };
  using Codes = std::vector<std::string>;
  // One seat left, for one of three.
  const std::string nearly_full = groups.made({1, 2, 3, 4, 5, 6});
  CHECK(race(nearly_full, {7, 8, 9}) == Codes{"", "group_full", "group_full"});
  // One session, or two of one persona, take one seat.
  const std::string group = groups.made({2});
  CHECK(race(group, {1, 1, 10}) == Codes{"", "instance_already_member", "instance_already_member"});
  CHECK(groups.send("GET", group).json()["members"].size() == 2);
}

TEST_CASE("group_routes::a_change_that_waited_for_an_archive", "[db]") {
  Groups groups;
  const auto archives = [](const std::string& session_id) {
    return "UPDATE engine.chat_sessions SET archived = true WHERE id = '" + session_id + "';";
  };
  // The group was still there when the route looked it up and is gone once `add_member` holds its
  // row, which upstream reports as the member's session missing.
  std::string group = groups.made({1});
  CHECK(
      refuses(blocked_by(groups, archives(group.substr(15)), "POST", group + "/members", member(2)),
              kSessionNotFound));
  group = groups.made({1});
  CHECK(refuses(blocked_by(groups, archives(group.substr(15)), "PATCH", group, R"({"title":"x"})"),
                kGroupNotFound));
  // The member's own session goes while the group waits to take it in.
  group = groups.made({1});
  CHECK(refuses(blocked_by(groups, archives(session(2)), "POST", group + "/members", member(2)),
                kArchived));
  CHECK(
      refuses(blocked_by(groups, archives(session(3)), "POST", "/v2/comp/group", creation({1, 3})),
              kArchived));
  CHECK(members_of(groups.send("GET", group)) == "001");
}
