// SPDX-License-Identifier: MIT
// The town's routes over a migrated database.
#include "http/router.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/http_server.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace asio = boost::asio;
using eros::core::Uuid;
using eros::core::Value;
using eros::server::testing::Answer;
using eros::server::testing::bearer;
using eros::server::testing::Client;
using eros::server::testing::post_json;
using eros::server::testing::read_answer;
using eros::server::testing::run_until_done;
using eros::server::testing::test_state;
using eros::server::testing::TestServer;
using eros::store::testing::id;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;

constexpr std::string_view kOwner = "00000000-0000-0000-0000-0000000000c1";

// Two towns: `...c1`'s with four published posts, `...f1` the newest and the user's comment and
// Aria's on `...f4`, and `...f5` not published yet; and `...c2`'s with the post `...f9`.
constexpr std::string_view kTowns = R"(
INSERT INTO engine.world_enrollments (owner_uid, town_enabled) VALUES
  ('00000000-0000-0000-0000-0000000000c1', true), ('00000000-0000-0000-0000-0000000000c2', true);
INSERT INTO engine.world_posts (id, owner_uid, instance_id, content, scheduled_at, published_at)
SELECT ('00000000-0000-0000-0000-0000000000f' || n)::uuid, '00000000-0000-0000-0000-0000000000c1',
       '00000000-0000-0000-0000-0000000000b1', 'post ' || n, now(),
       CASE WHEN n < 5 THEN '2026-12-01T12:00:00.25Z'::timestamptz - n * interval '1 minute' END
FROM generate_series(1, 5) n;
INSERT INTO engine.world_posts (id, owner_uid, instance_id, content, scheduled_at, published_at)
VALUES ('00000000-0000-0000-0000-0000000000f9', '00000000-0000-0000-0000-0000000000c2',
        '00000000-0000-0000-0000-0000000000b2', 'theirs', now(), now());
INSERT INTO engine.world_post_comments
  (id, post_id, author_instance_id, source, content, created_at) VALUES
  ('00000000-0000-0000-0000-0000000000e1', '00000000-0000-0000-0000-0000000000f4', NULL, NULL,
   'hi "you"', '2026-12-01T13:00:00Z'),
  ('00000000-0000-0000-0000-0000000000e2', '00000000-0000-0000-0000-0000000000f4',
   '00000000-0000-0000-0000-0000000000b1', 'reply', '你好', '2026-12-01T13:05:00Z');
)";

class Town {
public:
  Town()
      : server_([this](asio::io_context& io) {
          // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads
          // as uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
          auto pool = run_until_done(io, seeded_pool(database_.url(), std::string(kTowns)));
          return eros::server::routes::router(test_state(std::move(pool)));
        }) {}

  // `GET /world/town/{owner}/feed` with `query`, as `user`.
  Answer feed(std::string_view query, std::string_view owner = kOwner,
              std::string_view user = kOwner) {
    return send(std::format("GET /world/town/{}/feed{} HTTP/1.1\r\nhost: localhost\r\n"
                            "authorization: Bearer {}\r\n\r\n",
                            owner, query, bearer(id(user))));
  }

  // `POST /world/town/{owner}/posts/{post}/comments`, as `user`.
  Answer comment(std::string_view post, std::string_view body, std::string_view owner = kOwner,
                 std::string_view user = kOwner) {
    return send(
        post_json(std::format("/world/town/{}/posts/{}/comments", owner, post), id(user), body));
  }

  Answer send(std::string_view request) {
    Client client(server_.port());
    client.send(request);
    return read_answer(client);
  }

private:
  TestDatabase database_;
  TestServer server_;
};

bool status(const Answer& answer, std::string_view line) {
  return answer.head.starts_with(std::format("HTTP/1.1 {}\r\n", line));
}

// `cursor` as a client writes it into a query.
std::string encoded(std::string_view cursor) {
  std::string out;
  for (const char c : cursor) {
    if (c == '+') {
      out += "%2B";
    } else if (c == '|') {
      out += "%7C";
    } else {
      out += c;
    }
  }
  return out;
}

} // namespace

TEST_CASE("town_routes::feed_pages", "[db]") {
  Town town;
  const Answer first = town.feed("?limit=2");
  REQUIRE(status(first, "200 OK"));
  CHECK(first.body ==
        R"({"user_id":"00000000-0000-0000-0000-0000000000c1","posts":[)"
        R"({"post_id":"00000000-0000-0000-0000-0000000000f1",)"
        R"("instance_id":"00000000-0000-0000-0000-0000000000b1","author_name":"Aria",)"
        R"("content":"post 1","published_at":"2026-12-01T11:59:00.250Z","comments":[]},)"
        R"({"post_id":"00000000-0000-0000-0000-0000000000f2",)"
        R"("instance_id":"00000000-0000-0000-0000-0000000000b1","author_name":"Aria",)"
        R"("content":"post 2","published_at":"2026-12-01T11:58:00.250Z","comments":[]}],)"
        R"("next_cursor":"2026-12-01T11:58:00.250+00:00|00000000-0000-0000-0000-0000000000f2"})");
  const std::string cursor = Value::parse(first.body)["next_cursor"].get<std::string>();
  const Answer second = town.feed("?limit=2&cursor=" + encoded(cursor));
  REQUIRE(status(second, "200 OK"));
  const Value page = Value::parse(second.body);
  REQUIRE(page["posts"].size() == 2);
  CHECK(page["posts"][0]["comments"] == Value::array());
  CHECK(second.body.contains(
      R"("comments":[{"comment_id":"00000000-0000-0000-0000-0000000000e1",)"
      R"("author_instance_id":null,"author_name":null,"content":"hi \"you\"",)"
      R"("created_at":"2026-12-01T13:00:00Z"},)"
      R"({"comment_id":"00000000-0000-0000-0000-0000000000e2",)"
      R"("author_instance_id":"00000000-0000-0000-0000-0000000000b1","author_name":"Aria",)"
      R"("content":"你好","created_at":"2026-12-01T13:05:00Z"}])"));
  // A full page names a next one, though it be empty.
  const Answer third =
      town.feed("?limit=2&cursor=" + encoded(page["next_cursor"].get<std::string>()));
  CHECK(third.body == R"({"user_id":"00000000-0000-0000-0000-0000000000c1","posts":[],)"
                      R"("next_cursor":null})");
  // The limit is held between 1 and 50, and 20 when not given.
  CHECK(Value::parse(town.feed("?limit=0").body)["posts"].size() == 1);
  CHECK(Value::parse(town.feed("?limit=-3").body)["posts"].size() == 1);
  CHECK(Value::parse(town.feed("?limit=999").body)["posts"].size() == 4);
  CHECK(Value::parse(town.feed("").body)["next_cursor"].is_null());
}

TEST_CASE("town_routes::feed_refuses", "[db]") {
  Town town;
  const auto malformed = [](const Answer& answer) {
    return status(answer, "400 Bad Request") && answer.body.contains("malformed cursor");
  };
  CHECK(malformed(town.feed("?cursor=garbage")));
  CHECK(malformed(town.feed("?cursor=")));
  CHECK(malformed(town.feed("?cursor=2026-12-01T00:00:00Z%7Cx")));
  CHECK(malformed(town.feed("?cursor=soon%7C00000000-0000-0000-0000-0000000000f1")));
  CHECK(status(town.feed("?limit=x"), "400 Bad Request"));
  CHECK(status(town.feed("", "aria"), "400 Bad Request"));
  // Another user's town, whatever the cursor.
  const Answer foreign = town.feed("?cursor=garbage", "00000000-0000-0000-0000-0000000000c2");
  CHECK(status(foreign, "403 Forbidden"));
  CHECK(foreign.body.contains("not your data"));
  CHECK(status(
      town.send(std::format("GET /world/town/{}/feed HTTP/1.1\r\nhost: localhost\r\n\r\n", kOwner)),
      "401 Unauthorized"));
  // A user who is not enrolled has an empty feed.
  constexpr std::string_view kNewcomer = "00000000-0000-0000-0000-0000000000c3";
  CHECK(town.feed("", kNewcomer, kNewcomer).body ==
        R"({"user_id":"00000000-0000-0000-0000-0000000000c3","posts":[],"next_cursor":null})");
}

TEST_CASE("town_routes::comment", "[db]") {
  Town town;
  constexpr std::string_view kPost = "00000000-0000-0000-0000-0000000000f1";
  const Answer made = town.comment(kPost, R"({"content":" 好看！\n"})");
  REQUIRE(status(made, "200 OK"));
  const Value comment = Value::parse(made.body);
  CHECK(comment["content"] == "好看！");
  CHECK(comment["author_instance_id"].is_null());
  CHECK(comment["author_name"].is_null());
  CHECK(made.body.starts_with(R"({"comment_id":")"));
  CHECK(Value::parse(town.feed("?limit=1").body)["posts"][0]["comments"][0] == comment);

  const auto sized = [&](int chars) {
    std::string text;
    for (int i = 0; i < chars; ++i) {
      text += "字";
    }
    return town.comment(kPost, std::format(R"({{"content":"{}"}})", text));
  };
  CHECK(status(sized(1000), "200 OK"));
  const Answer long_one = sized(1001);
  CHECK(status(long_one, "400 Bad Request"));
  CHECK(long_one.body.contains("content exceeds 1000 chars"));
  const Answer blank = town.comment(kPost, R"({"content":" 　\n"})");
  CHECK(status(blank, "400 Bad Request"));
  CHECK(blank.body.contains("content is empty"));

  // Another user's post, one not published yet, and none at all.
  for (const std::string_view post : {
           "00000000-0000-0000-0000-0000000000f9",
           "00000000-0000-0000-0000-0000000000f5",
           "00000000-0000-0000-0000-0000000000f0",
       }) {
    const Answer hidden = town.comment(post, R"({"content":"x"})");
    CHECK(status(hidden, "404 Not Found"));
    CHECK(hidden.body.contains("post not found"));
  }
  // The body is read before the owner is checked.
  constexpr std::string_view kStranger = "00000000-0000-0000-0000-0000000000c2";
  CHECK(status(town.comment(kPost, "{}", kStranger), "422 Unprocessable Entity"));
  CHECK(status(town.comment(kPost, R"({"content":" "})", kStranger), "403 Forbidden"));
  CHECK(status(town.comment("x", R"({"content":"x"})"), "400 Bad Request"));
}
