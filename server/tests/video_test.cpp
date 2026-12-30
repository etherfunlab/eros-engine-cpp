// SPDX-License-Identifier: MIT
// The job that writes a video's prompt: what its model is told, how its row ends, what its two
// routes refuse and what the second one reads.
#include "pipeline/video.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_server.hpp"
#include "support/repo_test.hpp"
#include "support/route_server.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace {

using eros::core::Uuid;
using eros::core::Value;
using eros::server::pipeline::video::VideoInputs;
using eros::server::testing::answers;
using eros::server::testing::fails;
using eros::server::testing::ProviderServer;
using eros::server::testing::Reply;
using eros::server::testing::script;
using eros::server::testing::turn_user;

constexpr std::string_view kComposer = R"(
[tasks.chat_video_prompt_compose]
timeout_secs = 20
model = "clip/one"
fallback = ["clip/two"]
filter_prompt = "MOTION"
temperature = 0.5
max_tokens = 300
)";
constexpr std::string_view kHasty = R"(
[tasks.chat_video_prompt_compose]
timeout_secs = 1
model = "clip/one"
fallback = ["clip/two"]
)";
constexpr std::string_view kPath = "/v2/comp/session/00000000-0000-0000-0000-0000000000d1/message/"
                                   "00000000-0000-0000-0000-0000000000f1/video/compose";
// A picture of hers with its audit row (`...f1`), one that names no audit row (`...f2`), a line
// without a picture (`...f3`) and a group.
constexpr std::string_view kPictures = R"(
INSERT INTO engine.chat_images_events (id, source, user_id, instance_id, session_id, status, attempts,
                                       inputs, composed_prompt) VALUES
  ('00000000-0000-0000-0000-0000000000e9', 'chat_reply_image',
   '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1',
   '00000000-0000-0000-0000-0000000000d1', 'ok', 1,
   '{"current_state":" 在坐火车 ","intimacy":"她主导","place":"车厢"}', 'p');
INSERT INTO engine.chat_messages (id, session_id, role, content, metadata) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   ' 看我 ', '{"image":{"prompt":" by the window ","caption":" 风好大 ","image_ref":"face",
   "compose_event_id":"00000000-0000-0000-0000-0000000000e9"}}'),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000d1', 'assistant', '',
   '{"image":{"image_ref":"face"}}'),
  ('00000000-0000-0000-0000-0000000000f3', '00000000-0000-0000-0000-0000000000d1', 'assistant',
   'words', NULL);
INSERT INTO engine.chat_sessions (id, user_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d7', '00000000-0000-0000-0000-0000000000c1', 'group');
)";
// The jobs but for their ids and times.
constexpr std::string_view kJobs =
    "SELECT coalesce(jsonb_agg(to_jsonb(e) - 'id' - 'created_at' - 'finished_at' ORDER BY "
    "created_at), '[]')::text FROM engine.chat_video_events e";
constexpr std::string_view kStates =
    "SELECT coalesce(string_agg(status, ',' ORDER BY created_at), '') FROM "
    "engine.chat_video_events";

std::string path_of(std::string_view session, std::string_view message) {
  return std::format("/v2/comp/session/00000000-0000-0000-0000-0000000000{}/message/"
                     "00000000-0000-0000-0000-0000000000{}/video/compose",
                     session, message);
}

std::string error_body(std::string_view code, std::string_view message) {
  return std::format(R"({{"error":"{}","message":"{}"}})", code, message);
}

VideoInputs full() {
  return {
      .current_state = "短途旅游",
      .intimacy = "她主导",
      .said = "看我",
      .caption = "风好大",
      .wanted = "转身",
      .picture = "by the window",
  };
}

// Starts a job on `path`, waits until it has ended as `state`, and gives what the reader sees.
Value finished(ProviderServer& server, std::string_view path, std::string_view body,
               std::string_view state) {
  const Reply started = server.post(path, turn_user(), body);
  REQUIRE(started.status == 202);
  const Value accepted = started.json();
  REQUIRE(accepted.size() == 2);
  CHECK(accepted["status"] == "pending");
  server.until(kStates, state);
  const Reply read =
      server.get(std::format("{}/{}", path, accepted["job_id"].get<std::string>()), turn_user());
  REQUIRE(read.status == 200);
  Value out = read.json();
  CHECK(out["job_id"] == accepted["job_id"]);
  CHECK(out.contains("created_at"));
  CHECK(out.contains("finished_at"));
  out.erase("job_id");
  out.erase("created_at");
  out.erase("finished_at");
  return out;
}

Value only_job(ProviderServer& server) {
  const Value rows = Value::parse(server.text(std::string(kJobs)));
  REQUIRE(rows.size() == 1);
  return rows[0];
}

} // namespace

TEST_CASE("video::the_sections") {
  CHECK(full().payload(false) ==
        "[此刻状态]\n短途旅游\n\n[亲密]\n她主导\n\n[她随图说的话]\n看我\n\n"
        "[配文]\n风好大\n\n[对方想看到的]\n转身\n\n[画面]\nby the window");
  CHECK(!full().payload(true).contains("[画面]"));
  VideoInputs some = full();
  some.current_state = " \n";
  some.caption = "";
  some.wanted = " 转身 ";
  CHECK(some.payload(true) == "[亲密]\n她主导\n\n[她随图说的话]\n看我\n\n[对方想看到的]\n转身");
  CHECK(VideoInputs{}.payload(false) == "（无）");
  CHECK(full().to_json(true) ==
        Value::parse(R"({"current_state":"短途旅游","intimacy":"她主导","said":"看我",
                         "caption":"风好大","wanted":"转身","picture":"","image_attached":true})"));
  CHECK(full().to_json(false)["picture"] == "by the window");
}

TEST_CASE("video::a_job_with_the_picture", "[db]") {
  ProviderServer server(script({answers("clip/one", R"({"prompt":" she turns "})")}), kComposer,
                        kPictures);
  CHECK(finished(server, kPath, R"({"image_url":"https://cdn.test/a.png","content":" 转身 "})",
                 "ok") ==
        Value::parse(
            std::format(R"({{"status":"ok","prompt":"{}"}})",
                        eros::core::base64::encode("she turns", eros::core::base64::STANDARD))));
  const auto asked = server.asked();
  REQUIRE(asked.size() == 1);
  CHECK(asked[0]["messages"][0]["content"] == "MOTION");
  CHECK(asked[0]["messages"][1]["content"] == Value::parse(R"([
      {"type":"text","text":"[此刻状态]\n在坐火车\n\n[亲密]\n她主导\n\n[她随图说的话]\n看我\n\n[配文]\n风好大\n\n[对方想看到的]\n转身"},
      {"type":"image_url","image_url":{"url":"https://cdn.test/a.png"}}])"));
  CHECK(asked[0]["temperature"] == 0.5);
  CHECK(asked[0]["max_tokens"] == 300);
  // The URL is nowhere in the row.
  CHECK(only_job(server) == Value::parse(R"({
      "message_id":"00000000-0000-0000-0000-0000000000f1","status":"ok","prompt":"she turns",
      "generation_id":"gen-clip/one","attempts":1,"last_failure":null,"llm_attempts":null,
      "gateway_errors":null,"inputs":{"current_state":"在坐火车","intimacy":"她主导","said":"看我",
      "caption":"风好大","wanted":"转身","picture":"","image_attached":true}})"));
  CHECK(server.text("SELECT concat_ws('|', generation_id, task, session_id, served_model) FROM "
                    "engine.llm_generations") ==
        "gen-clip/one|chat_video_prompt_compose|00000000-0000-0000-0000-0000000000d1|clip/one");
}

// An answer that is no JSON is the prompt itself.
TEST_CASE("video::a_job_without_the_picture", "[db]") {
  ProviderServer server(script({fails("clip/one", 503), answers("clip/two", " slow pan ")}),
                        kComposer, kPictures);
  CHECK(finished(server, kPath, "{}", "ok")["prompt"] ==
        eros::core::base64::encode("slow pan", eros::core::base64::STANDARD));
  CHECK(server.asked()[1]["messages"][1]["content"] ==
        "[此刻状态]\n在坐火车\n\n[亲密]\n她主导\n\n[她随图说的话]\n看我\n\n[配文]\n风好大\n\n"
        "[画面]\nby the window");
  const Value job = only_job(server);
  CHECK(job["attempts"] == 2);
  CHECK(job["last_failure"].is_null());
  REQUIRE(job["llm_attempts"].size() == 1);
  CHECK(job["llm_attempts"][0]["model"] == "clip/one");
  CHECK(job["inputs"]["picture"] == "by the window");
  CHECK(job["inputs"]["image_attached"] == false);
}

TEST_CASE("video::a_picture_without_an_audit_row", "[db]") {
  ProviderServer server(script({answers("clip/one", "x")}), kComposer, kPictures);
  finished(server, path_of("d1", "f2"), R"({"content":" "})", "ok");
  CHECK(server.asked()[0]["messages"][1]["content"] == "（无）");
}

TEST_CASE("video::a_chain_that_gives_nothing", "[db]") {
  Value one;
  Value two;
  std::string tag;
  Value generation;
  std::size_t upstream = 0;
  std::size_t gateway = 0;
  std::string_view tasks = kComposer;
  SECTION("the provider fails") {
    one = answers("clip/one", " ");
    two = fails("clip/two", 500);
    tag = "upstream_error";
    upstream = 1;
  }
  SECTION("no answer in time") {
    one = answers("clip/one", "late");
    one["respond"]["delay_ms"] = 5000;
    two = answers("clip/two", "late");
    two["respond"]["delay_ms"] = 5000;
    tag = "gateway_error";
    gateway = 2;
    tasks = kHasty;
  }
  SECTION("nothing in the answer") {
    one = fails("clip/one", 500);
    two = answers("clip/two", "\n");
    tag = "empty";
    generation = "gen-clip/two";
    upstream = 1;
  }
  SECTION("no prompt in the JSON") {
    one = answers("clip/one", "");
    two = answers("clip/two", R"({"prompt":" "})");
    tag = "empty_prompt";
    generation = "gen-clip/two";
  }
  ProviderServer server(script({one, two}), tasks, kPictures);
  CHECK(finished(server, kPath, "{}", "exhausted") ==
        Value::parse(std::format(R"({{"status":"failed","error":"{}"}})", tag)));
  const Value job = only_job(server);
  CHECK(job["attempts"] == 2);
  CHECK(job["last_failure"] == tag);
  CHECK(job["prompt"].is_null());
  CHECK(job["generation_id"] == generation);
  CHECK(job["llm_attempts"].size() == upstream);
  CHECK(job["gateway_errors"].size() == gateway);
  if (gateway == 2) {
    CHECK(job["gateway_errors"][0]["kind"] == "total_timeout");
    CHECK(job["gateway_errors"][0]["message"] == "no answer within 1s");
  }
}

// The job has its slot until it ends, whether or not its client is there, and its row ends only
// while the session is live.
TEST_CASE("video::a_job_apart_from_its_request", "[db]") {
  Value slow = answers("clip/one", "slow pan");
  slow["respond"]["delay_ms"] = 800;
  ProviderServer server(script({slow}), kComposer, kPictures);
  bool archived = false;
  SECTION("it ends") {}
  SECTION("the session is archived meanwhile") { archived = true; }
  const Reply started = server.post(kPath, turn_user(), "{}");
  REQUIRE(started.status == 202);
  CHECK(!server.slots()->try_acquire(turn_user(), 1));
  const std::string job = std::format("{}/{}", kPath, started.json()["job_id"].get<std::string>());
  const Value pending = server.get(job, turn_user()).json();
  CHECK(pending.size() == 3);
  CHECK(pending["status"] == "pending");
  if (archived) {
    server.text("UPDATE engine.chat_sessions SET archived = true WHERE id = "
                "'00000000-0000-0000-0000-0000000000d1' RETURNING id::text");
  }
  CHECK(server.slots_free(turn_user()));
  CHECK(server.text(std::string(kStates)) == (archived ? "pending" : "ok"));
}

TEST_CASE("video::a_job_the_engine_left", "[db]") {
  // The chain can run forty seconds, and a minute is added to it.
  const auto seeded = [](std::string_view id, int age) {
    return std::format("INSERT INTO engine.chat_video_events (id, message_id, status, inputs, "
                       "created_at) VALUES ('00000000-0000-0000-0000-0000000000{}', "
                       "'00000000-0000-0000-0000-0000000000f1', 'pending', '{{}}', "
                       "now() - interval '{} seconds');",
                       id, age);
  };
  ProviderServer server(script({}), kComposer,
                        std::string(kPictures) + seeded("91", 80) + seeded("92", 103));
  const auto read = [&](std::string_view job) {
    return server
        .get(std::format("{}/00000000-0000-0000-0000-0000000000{}", kPath, job), turn_user())
        .json();
  };
  CHECK(read("91")["status"] == "pending");
  const Value left = read("92");
  CHECK(left["status"] == "failed");
  CHECK(left["error"] == "abandoned");
  CHECK(!left.contains("finished_at"));
  CHECK(server.text(std::string(kStates)) == "pending,pending");
}

TEST_CASE("video::what_is_refused", "[db]") {
  constexpr std::string_view kBad = R"({"image_url":"ftp://a"})";
  const std::string job = "/00000000-0000-0000-0000-000000000099";
  const auto not_found = [](std::string_view what) {
    return error_body("not_found", std::format("not found: {}", what));
  };
  {
    // The whole order: each request has every fault after the one it is refused for.
    const ProviderServer off(script({}), "[tasks.chat_companion]\nmodel = \"m\"\n", kPictures);
    struct Case {
      std::string_view session;
      std::string_view message;
      unsigned status;
      std::string body;
    };
    const std::vector<Case> cases{
        {
            .session = "dd",
            .message = "f1",
            .status = 404,
            .body = not_found("session not found"),
        },
        {
            .session = "d7",
            .message = "f1",
            .status = 409,
            .body = error_body("conflict", "conflict: wrong_channel"),
        },
        {
            .session = "d1",
            .message = "ff",
            .status = 404,
            .body = not_found("no such message"),
        },
        {
            .session = "d1",
            .message = "f3",
            .status = 409,
            .body = error_body("conflict", "conflict: not an image turn"),
        },
    };
    for (const Case& c : cases) {
      INFO(c.body);
      const Reply posted = off.post(path_of(c.session, c.message), turn_user(), kBad);
      CHECK(posted.status == c.status);
      CHECK(posted.body == c.body);
      const Reply read = off.get(path_of(c.session, c.message) + job, turn_user());
      CHECK(read.status == c.status);
      CHECK(read.body == c.body);
    }
    const Uuid other = eros::store::testing::id("00000000-0000-0000-0000-0000000000c2");
    CHECK(off.post(kPath, other, kBad).status == 403);
    CHECK(off.get(std::string(kPath) + job, other).status == 403);
    CHECK(off.post(kPath, turn_user(), kBad).status == 422);
    const std::string unset = error_body(
        "not_implemented", "not implemented: [tasks.chat_video_prompt_compose] is not configured "
                           "on this deployment");
    const Reply posted = off.post(kPath, turn_user(), "{}");
    CHECK(posted.status == 501);
    CHECK(posted.body == unset);
    const Reply read = off.get(std::string(kPath) + job, turn_user());
    CHECK(read.status == 501);
    CHECK(read.body == unset);
  }
  ProviderServer server(script({answers("clip/one", "x")}), kComposer, kPictures);
  CHECK(server.post(kPath, turn_user(), kBad).body ==
        error_body("unprocessable",
                   "unprocessable: image_url must be an absolute http(s) URL with a host"));
  std::string most;
  for (int i = 0; i < 4096; ++i) {
    most += "字";
  }
  const auto wanting = [](std::string_view text) {
    return std::format(R"({{"content":"{}"}})", text);
  };
  CHECK(server.post(kPath, turn_user(), wanting(most + "字")).body ==
        error_body("unprocessable", "unprocessable: content must be at most 4096 chars"));
  CHECK(server.text(std::string(kStates)).empty());
  // The ends do not count.
  finished(server, kPath, wanting(" " + most + " "), "ok");
  const Reply missing = server.get(std::string(kPath) + job, turn_user());
  CHECK(missing.status == 404);
  CHECK(missing.body == not_found("no such job"));
  // A job is read under its own picture alone.
  const std::string id = server.text("SELECT id::text FROM engine.chat_video_events");
  CHECK(server.get(std::format("{}/{}", path_of("d1", "f2"), id), turn_user()).status == 404);
  CHECK(server.get(std::format("{}/7", kPath), turn_user()).body ==
        "Invalid URL: Cannot parse `job_id` with value `7`: UUID parsing failed: invalid length: "
        "found 1");

  const auto one = server.slots()->try_acquire(turn_user(), 3);
  const auto two = server.slots()->try_acquire(turn_user(), 3);
  const auto three = server.slots()->try_acquire(turn_user(), 3);
  const Reply crowded = server.post(kPath, turn_user(), "{}");
  CHECK(crowded.status == 429);
  CHECK(crowded.body.contains("per-user in-flight cap reached"));
  CHECK(server.text(std::string(kStates)) == "ok");
}
