// SPDX-License-Identifier: MIT
// `POST /comp/chat/{session_id}/message/stream` over a migrated database, a server on four threads
// and the fake provider: what a turn sends, what it leaves stored, and when its slot is free again.
#include "app_state.hpp"
#include "config/env.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/stream.hpp"
#include "rng.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/http_server.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::Uuid;
using core::Value;
using eros::llm::testing::FakeProvider;
using eros::server::AppState;
using eros::server::StreamSlots;
using eros::server::config::Env;
using eros::server::testing::Answer;
using eros::server::testing::Client;
using eros::server::testing::dechunk;
using eros::server::testing::kOneModel;
using eros::server::testing::post;
using eros::server::testing::post_json;
using eros::server::testing::provider_state;
using eros::server::testing::read_answer;
using eros::server::testing::run_until_done;
using eros::server::testing::TestServer;
using eros::server::testing::without_date;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using Texts = std::vector<std::string>;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kPath = "/comp/chat/00000000-0000-0000-0000-0000000000d1/message/stream";
constexpr std::string_view kStreamHead = "HTTP/1.1 200 OK\r\n"
                                         "content-type: text/event-stream\r\n"
                                         "cache-control: no-cache, no-transform, private\r\n"
                                         "x-accel-buffering: no\r\n"
                                         "transfer-encoding: chunked\r\n"
                                         "date: <date>\r\n\r\n";

// Two models, the first one the primary.
constexpr std::string_view kTwoModels = R"(
[tasks.chat_companion]
model = "fake/primary"
fallback = "fake/second"
temperature = 0.8
max_tokens = 400
model_name_display_override = true
)";

Value no_rules() { return Value::parse(R"({"rules":[]})"); }

// A streamed answer of `text`, `delay_ms` before it, for each of the next `times` chat calls.
Value slow_rule(std::string_view text, int delay_ms, int times) {
  return Value::parse(std::format(
      R"~({{"rules":[{{"match":{{"path":"/api/v1/chat/completions"}},"times":{},"respond":{{"chunks":[
        {{"delay_ms":{},"data":"data: {{\"choices\":[{{\"delta\":{{\"content\":\"{}\"}}}}]}}\n\ndata: [DONE]\n\n"}}]}}}}]}})~",
      times, delay_ms, text));
}

// A `client_msg_id` of its own for every `n`.
std::string client_msg_id(int n) { return std::format("client-message-{:011}", n); }

std::string body_of(std::string_view content, int n) {
  return std::format(R"({{"content":"{}","client_msg_id":"{}"}})", content, client_msg_id(n));
}

// The `data:` texts of an event stream, its keep-alive comments left out.
Texts events(std::string_view stream) {
  Texts out;
  while (!stream.empty()) {
    const std::size_t end = stream.find("\n\n");
    REQUIRE(end != std::string_view::npos);
    const std::string_view event = stream.substr(0, end);
    if (event != ": ping") {
      REQUIRE(event.starts_with("data: "));
      out.emplace_back(event.substr(6));
    }
    stream.remove_prefix(end + 2);
  }
  return out;
}

// `text` with every message id written `<ulid>` and every generation id `<gen>`.
std::string masked(const std::string& text) {
  static const std::regex ulid("[0-7][0-9A-HJKMNP-TV-Z]{25}");
  static const std::regex generation("fake-gen-[0-9a-f]{16}");
  return std::regex_replace(std::regex_replace(text, ulid, "<ulid>"), generation, "<gen>");
}

Texts masked(const Texts& texts) {
  Texts out;
  out.reserve(texts.size());
  for (const std::string& text : texts) {
    out.push_back(masked(text));
  }
  return out;
}

// A server over a seeded database and a fake provider, and a pool of the test's own to look into
// the database with.
class ChatServer {
public:
  explicit ChatServer(const Value& script, std::string_view chat_task = kOneModel,
                      std::shared_ptr<Env> env = std::make_shared<Env>(), std::string_view sql = "")
      : provider_(script), server_([&](asio::io_context& io) {
          const std::string more(sql);
          // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads
          // as uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
          auto pool = run_until_done(io, seeded_pool(database_.url(), more));
          AppState state = provider_state(std::move(pool), provider_, chat_task, std::move(env));
          slots_ = state.stream_slots;
          return eros::server::routes::router(state);
        }),
        pool_(
            run_until_done(io_, eros::store::build(io_.get_executor(), database_.url())).value()) {}

  [[nodiscard]] std::unique_ptr<Client> connect() const {
    return std::make_unique<Client>(server_.port());
  }

  // A send on its own connection, whose answer the caller reads.
  [[nodiscard]] std::unique_ptr<Client> send(std::string_view body) const {
    auto client = connect();
    client->send(post_json(kPath, id(kUser), body));
    return client;
  }

  // The frames of a whole turn.
  [[nodiscard]] Texts turn(std::string_view body) const {
    const auto client = send(body);
    CHECK(without_date(client->read_head()) == kStreamHead);
    return events(dechunk(client->read_chunked()));
  }

  template <class T> T scalar(std::string sql) {
    return run_until_done(io_, eros::store::testing::scalar<T>(pool_, std::move(sql)));
  }
  std::string text(std::string sql) { return scalar<std::string>(std::move(sql)); }

  void run(std::string sql) {
    run_until_done(io_, eros::store::testing::run_script(pool_, std::move(sql)));
  }

  // Runs `lock` in a transaction, on the connection returned, which holds it until it is released.
  eros::store::PoolConnection hold(const std::string& lock) {
    auto connection = run_until_done(io_, pool_.acquire()).value();
    REQUIRE(run_until_done(io_, eros::store::execute_script(*connection, "BEGIN; " + lock)));
    return connection;
  }
  void release(eros::store::PoolConnection& connection) {
    REQUIRE(run_until_done(io_, eros::store::execute_script(*connection, "ROLLBACK")));
  }

  // The queue's statuses, oldest first, once none of its turns is under way, or after ten seconds.
  std::string settled() {
    std::string statuses;
    for (int i = 0; i < 400; ++i) {
      statuses = text("SELECT COALESCE(string_agg(status, ',' ORDER BY created_at), '') FROM "
                      "engine.chat_turn_queue");
      if (!statuses.contains("claimed")) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return statuses;
  }

  // The number of affinity events once there is one, or nought after ten seconds.
  std::int64_t affinity_events() {
    std::int64_t events = 0;
    for (int i = 0; i < 400 && events == 0; ++i) {
      events = scalar<std::int64_t>("SELECT count(*) FROM engine.companion_affinity_events");
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return events;
  }

  // Whether the user comes to hold no stream slot within ten seconds.
  [[nodiscard]] bool slots_free() const {
    for (int i = 0; i < 400; ++i) {
      if (slots_->try_acquire(id(kUser), 1)) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
  }

  [[nodiscard]] const FakeProvider& provider() const { return provider_; }

private:
  // The database outlives the server, whose connections it would otherwise cut.
  TestDatabase database_;
  FakeProvider provider_;
  std::shared_ptr<StreamSlots> slots_;
  TestServer server_;
  asio::io_context io_;
  eros::store::Pool pool_;
};

// The bodies of the calls for her replies, the only streamed ones: what runs after a turn calls the
// provider too.
std::vector<Value> reply_calls(const ChatServer& chat) {
  std::vector<Value> bodies;
  for (const Value& request : chat.provider().requests()) {
    if (request["path"] == "/api/v1/chat/completions" && request["body"].contains("stream") &&
        request["body"]["stream"] == true) {
      bodies.push_back(request["body"]);
    }
  }
  return bodies;
}

// The user row a send left, by its client id.
std::string user_row(int n) {
  return std::format("(SELECT id FROM engine.chat_messages WHERE client_msg_id = '{}')",
                     client_msg_id(n));
}

// A generation timeout of two seconds, which a turn blocked in the database runs into.
std::shared_ptr<Env> short_generation() {
  auto env = std::make_shared<Env>();
  env->chat_queue.generation_timeout = std::chrono::seconds(2);
  return env;
}

constexpr std::string_view kTimedOut =
    R"({"type":"error","code":"generation_timeout","retryable":true,"message":"generation timeout","user_message":"生成超时，请稍后再试"})";

// Every model of `kOneModel` is down.
Value all_down() {
  return Value::parse(R"~({"rules":[{"match":{"path":"/api/v1/chat/completions"},
    "respond":{"openrouter_error":{"status":503,"code":503,"message":"down"}}}]})~");
}

// A trigger that makes the statement `when` picks out take five seconds.
std::string slow_trigger(std::string_view event, std::string_view when) {
  return std::format(
      "CREATE FUNCTION engine.wait_a_while() RETURNS trigger LANGUAGE plpgsql AS "
      "$$ BEGIN PERFORM pg_sleep(5); RETURN NEW; END $$; CREATE TRIGGER wait_a_while "
      "BEFORE {} FOR EACH ROW WHEN ({}) EXECUTE FUNCTION engine.wait_a_while();",
      event, when);
}

// `count` user messages from before now, a minute apart.
std::string earlier_messages(int count) {
  return std::format("INSERT INTO engine.chat_messages (session_id, role, content, sent_at) SELECT "
                     "'00000000-0000-0000-0000-0000000000d1', 'user', 'earlier ' || n, now() - "
                     "make_interval(mins => n) FROM generate_series(1, {}) n;",
                     count);
}

// Records which of rand's two draws was asked for, and answers every one with nought.
class RecordingRng final : public eros::server::Rng {
public:
  std::uint32_t next_u32() override {
    drawn += "u32 ";
    return 0;
  }
  std::uint64_t next_u64() override {
    drawn += "u64 ";
    return 0;
  }

  std::string drawn;
};

// The draws of one turn run without the route, over a database seeded with `sql`.
std::string draws_of_turn(const std::string& sql) {
  constexpr std::string_view kMessage = "00000000-0000-0000-0000-0000000000e1";
  const TestDatabase database;
  const FakeProvider provider(no_rules());
  asio::io_context io;
  const auto pool = run_until_done(
      io, seeded_pool(
              database.url(),
              std::format("INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES "
                          "('{}', '00000000-0000-0000-0000-0000000000d1', 'user', 'hello'); {}",
                          kMessage, sql)));
  const Uuid instance = id("00000000-0000-0000-0000-0000000000b1");
  const auto persona =
      run_until_done(io, eros::store::repo::persona::load_companion(pool, instance));
  pipeline::TurnInputs in{
      .message =
          {
              .user_message_id = id(kMessage),
              .session_id = id("00000000-0000-0000-0000-0000000000d1"),
              .user_id = id(kUser),
              .instance_id = instance,
              .content = "hello",
          },
      .persona = must(persona.value()),
  };
  RecordingRng rng;
  Texts frames;
  run_until_done(io, pipeline::run_stream_with(
                         provider_state(pool, provider), std::move(in),
                         [&frames](const pipeline::ProtocolFrame& frame) {
                           frames.push_back(pipeline::to_json_text(frame));
                         },
                         &rng));
  CHECK(frames.back().starts_with(R"({"type":"final")"));
  return rng.drawn;
}

} // namespace

TEST_CASE("stream::plain_turn_frames_and_rows", "[db]") {
  ChatServer chat(no_rules());
  const Texts frames = chat.turn(body_of("hello there", 1));

  // The provider counts the characters of the prompt it was sent.
  const std::vector<Value> chats = reply_calls(chat);
  REQUIRE(chats.size() == 1);
  const Value& sent = chats.front();
  CHECK(sent["model"] == "fake/primary");
  CHECK(sent["stream"] == true);
  REQUIRE(sent["messages"].size() == 2);
  CHECK(sent["messages"][0]["role"] == "system");
  CHECK(sent["messages"][1] == Value::parse(R"({"role":"user","content":"hello there"})"));

  const std::string usage =
      chat.text("SELECT usage::text FROM engine.llm_generations WHERE task = 'chat_companion'");
  const Value counted = Value::parse(usage);
  CHECK(counted["completion_tokens"] == 17);
  CHECK(
      masked(frames) ==
      Texts{
          R"({"type":"meta","message_id":"<ulid>","action_type":"reply"})",
          R"({"type":"delta","message_id":"<ulid>","content":"echo: he"})",
          R"({"type":"delta","message_id":"<ulid>","content":"llo ther"})",
          R"({"type":"delta","message_id":"<ulid>","content":"e"})",
          std::format(
              R"({{"type":"done","message_id":"<ulid>","truncated":false,"usage":{},"generation_id":"<gen>"}})",
              core::json::value_text(counted)),
          R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,"retries_chat":0,"retries_filter":0})",
      });

  // The user row, and her reply under the id the frames carried.
  CHECK(chat.text("SELECT string_agg(concat_ws('|', role, content, truncated, "
                  "assistant_action_type, COALESCE(user_message_id = " +
                  user_row(1) +
                  ", false), metadata IS NULL), ';' ORDER BY sent_at, role DESC) FROM "
                  "engine.chat_messages") ==
        "user|hello there|f|f|t;assistant|echo: hello there|f|reply|t|f");
  const std::string reply_id =
      chat.text("SELECT id::text FROM engine.chat_messages WHERE role = 'assistant'");
  CHECK(frames[0].contains(pipeline::ulid_string(id(reply_id))));
  CHECK(chat.text("SELECT metadata::text FROM engine.chat_messages WHERE role = 'assistant'") ==
        R"({"memory_scope": "neutral_and_relationship", "prompt_traits": [], "affinity_scope": )"
        R"({"trust": false, "warmth": true, "tension": true, "intimacy": true, "intrigue": false, )"
        R"("patience": false}})");
  CHECK(chat.text("SELECT concat_ws('|', g.task, g.model, g.session_id = m.session_id, "
                  "m.llm_attempts IS NULL, m.gateway_errors IS NULL) FROM engine.llm_generations g "
                  "JOIN engine.chat_messages m ON m.generation_id = g.generation_id") ==
        "chat_companion|fake/primary|t|t|t");
  CHECK(chat.settled() == "done");
  CHECK(chat.text("SELECT concat_ws('|', attempts, last_error IS NULL, claimed_at IS NULL, "
                  "user_message_id = " +
                  user_row(1) + ") FROM engine.chat_turn_queue")
            .starts_with("1|t|"));
  // The turn made its session's affinity row.
  CHECK(chat.scalar<std::int64_t>("SELECT count(*) FROM engine.companion_affinity WHERE "
                                  "session_id = '00000000-0000-0000-0000-0000000000d1'") == 1);
  CHECK(chat.slots_free());
}

// The dice of a plain turn in upstream's order: giving, period and taste; the five tones; the
// nudges, whose first is not thrown for a cold persona; the two coins of the clothing line. A turn
// she is offline for throws none.
TEST_CASE("stream::a_turn_draws_upstreams_dice", "[db]") {
  const auto with_warmth = [](int warmth) {
    return std::format("INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, "
                       "warmth_grade) VALUES ('00000000-0000-0000-0000-0000000000d1', '{}', "
                       "'00000000-0000-0000-0000-0000000000b1', {});",
                       kUser, warmth);
  };
  const std::string three = "u64 u64 u64 ";
  const std::string five = "u64 u64 u64 u64 u64 ";
  CHECK(draws_of_turn(with_warmth(3)) == three + five + "u64 u64 u64 " + "u32 u32 ");
  CHECK(draws_of_turn(with_warmth(1)) == three + five + "u64 u64 " + "u32 u32 ");
  CHECK(draws_of_turn("INSERT INTO engine.persona_events (instance_id, event_key, kind, "
                      "started_at, ends_at) VALUES ('00000000-0000-0000-0000-0000000000b1', 'k', "
                      "'busy', now() - interval '1 hour', now() + interval '1 hour');")
            .empty());
}

TEST_CASE("stream::the_request_shapes_the_turn", "[db]") {
  const std::shared_ptr<Env> env = std::make_shared<Env>();
  env->openrouter_usage_hidden_keys = {"total_tokens"};
  const auto dir = std::filesystem::temp_directory_path() /
                   std::format("eros-prompt-log-{}", pipeline::ulid_string(pipeline::new_ulid()));
  env->prompt_log_dir = dir.string();
  ChatServer chat(no_rules(), kTwoModels, env);
  const Texts first = chat.turn(body_of("hi", 1));
  // The display override shows the model that served, and the hidden usage keys stay off the wire.
  CHECK(masked(first.front()) ==
        R"({"type":"meta","message_id":"<ulid>","action_type":"reply","model":"fake/primary"})");
  CHECK_FALSE(first.at(2).contains("total_tokens"));
  CHECK(chat.text("SELECT (usage ? 'total_tokens')::text FROM engine.llm_generations "
                  "WHERE task = 'chat_companion'") == "true");

  const std::string second = std::format(
      R"({{"content":"and you?","client_msg_id":"{}","tier":"gold","memory_scope":"full",)"
      R"("affinity_scope":"full","prompt_traits":[{{"tag":"mood","text":" playful "}}],)"
      R"("audit":{{"user":"u-1"}},"reply_to_message_id":"{}"}})",
      client_msg_id(2),
      chat.text("SELECT id::text FROM engine.chat_messages WHERE role = 'assistant'"));
  const Texts frames = chat.turn(second);
  CHECK(frames.back() ==
        R"({"type":"final","filtered":false,"prompt_injected":["mood"],"tier":"gold",)"
        R"("retries_chat":0,"retries_filter":0})");
  // The quote resolved; what the request asked for is on the user row, what was used on hers.
  CHECK(chat.text("SELECT concat_ws('|', metadata->>'tier', metadata->>'memory_scope_raw', "
                  "metadata->>'affinity_scope_raw', metadata->>'prompt_traits_raw', "
                  "(metadata->>'reply_to_message_id') IS NOT NULL, metadata ? 'reply_to_error') "
                  "FROM engine.chat_messages WHERE id = " +
                  user_row(2)) == R"(gold|full|full|[{"tag": "mood", "text": " playful "}]|t|f)");
  CHECK(chat.text("SELECT concat_ws('|', metadata->>'tier', metadata->>'memory_scope', "
                  "metadata->>'prompt_traits', metadata->'affinity_scope'->>'trust') FROM "
                  "engine.chat_messages WHERE user_message_id = " +
                  user_row(2)) == R"(gold|full|["mood"]|true)");
  REQUIRE(chat.settled() == "done,done");
  const Value last_chat = reply_calls(chat).back();
  CHECK(last_chat["user"] == "u-1");
  // Her one-sentence reply is not injected: the leading-sentence strip leaves nothing of it.
  CHECK(last_chat["messages"].size() == 3);
  CHECK(last_chat["messages"][0]["content"].get<std::string>().contains("playful"));
  CHECK(last_chat["messages"][0]["content"].get<std::string>().contains("echo: hi"));

  // One prompt file per turn, written apart from the turn.
  std::size_t files = 0;
  for (int i = 0; i < 200 && files < 2; ++i) {
    files = 0;
    std::error_code missing;
    for (const auto& entry : std::filesystem::directory_iterator(dir, missing)) {
      std::ifstream file(entry.path());
      const std::string text{std::istreambuf_iterator<char>(file), {}};
      files += text.starts_with("# eros-engine prompt log\n") && text.ends_with("\n\n") ? 1U : 0U;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  CHECK(files == 2);
  std::filesystem::remove_all(dir);
}

TEST_CASE("stream::replay_returns_settled_turn", "[db]") {
  ChatServer chat(no_rules(), kTwoModels);
  const Texts live = chat.turn(body_of("hello there", 1));
  REQUIRE(chat.settled() == "done");
  REQUIRE(reply_calls(chat).size() == 1);
  REQUIRE(chat.affinity_events() == 1);

  // The same frames under the same ids, the text in one piece.
  const Texts replay = chat.turn(body_of("hello there", 1));
  REQUIRE(live.size() == 6);
  REQUIRE(replay.size() == 4);
  CHECK(replay[0] == live[0]);
  CHECK(masked(replay[1]) ==
        R"({"type":"delta","message_id":"<ulid>","content":"echo: hello there"})");
  CHECK(replay[2] == live[4]);
  CHECK(replay[3] == live[5]);
  CHECK(reply_calls(chat).size() == 1);
  CHECK(chat.scalar<std::int64_t>("SELECT count(*) FROM engine.chat_messages") == 2);
  CHECK(chat.slots_free());

  // A silence replays as one.
  chat.run("DELETE FROM engine.chat_messages WHERE role = 'assistant'; UPDATE engine.chat_messages "
           "SET ghost_decision = true");
  CHECK(
      masked(chat.turn(body_of("hello there", 1))) ==
      Texts{
          R"({"type":"meta","message_id":"<ulid>","action_type":"ghost"})",
          R"({"type":"done","message_id":"<ulid>","truncated":false,"usage":null,"generation_id":null})",
          R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,"retries_chat":0,"retries_filter":0})",
      });

  // The replay's slot is free once its stream is written, its client still connected.
  const auto connected = chat.send(body_of("hello there", 1));
  connected->read_until("\r\n0\r\n\r\n");
  CHECK(chat.slots_free());

  // A turn none of whose bubbles stands replays its failure, without a `final`.
  chat.run("UPDATE engine.chat_messages SET ghost_decision = false; INSERT INTO "
           "engine.chat_messages (session_id, role, content, truncated, user_message_id) SELECT "
           "session_id, 'assistant', 'cut', true, id FROM engine.chat_messages");
  const Texts failed = chat.turn(body_of("hello there", 1));
  REQUIRE(failed.size() == 4);
  CHECK(failed.back() ==
        R"({"type":"error","code":"upstream_unavailable","retryable":true,"message":)"
        R"~("all fallback models truncated (replayed)","user_message":)~"
        R"("AI 服务暂时不可用，稍后再试"})");
  CHECK(chat.slots_free());

  // Not one of the replays was post-processed.
  CHECK(chat.affinity_events() == 1);
}

// The needs come back as the reply was written with them: the row's own rating, else the levels
// carried to it, and none without the judge.
TEST_CASE("stream::a_replay_brings_the_needs", "[db]") {
  constexpr std::string_view kJudge =
      "[tasks.pde_decision]\nmodel = \"fake/judge\"\nfilter_prompt = \"DECIDE\"\n";
  std::string config(kOneModel);
  std::string needs = "null";
  std::string rated = "{}";
  SECTION("rated on the row") {
    config += kJudge;
    rated = R"({"needs":{"social":"high","emotional":"mid"}})";
    needs = R"({"social":"high","emotional":"mid","outing":"mid","indulgence":"mid"})";
  }
  SECTION("carried to it") {
    config += kJudge;
    needs = R"({"social":"low","emotional":"mid","outing":"mid","indulgence":"mid"})";
  }
  SECTION("malformed on the row") {
    config += kJudge;
    rated = R"({"needs":{"social":"huge"}})";
    needs = R"({"social":"low","emotional":"mid","outing":"mid","indulgence":"mid"})";
  }
  SECTION("without the judge") { rated = R"({"needs":{"social":"high","emotional":"mid"}})"; }
  ChatServer chat(
      no_rules(), config, std::make_shared<Env>(),
      std::format(
          "INSERT INTO engine.chat_messages (session_id, role, content, metadata, sent_at) VALUES "
          "('00000000-0000-0000-0000-0000000000d1', 'user', 'earlier', "
          "'{{\"needs\":{{\"social\":\"low\",\"emotional\":\"mid\"}}}}', now() - interval '1 "
          "minute'); INSERT INTO engine.chat_messages (id, session_id, role, content, metadata, "
          "client_msg_id) VALUES ('00000000-0000-0000-0000-0000000000e1', "
          "'00000000-0000-0000-0000-0000000000d1', 'user', 'hi', '{}', '{}'); INSERT INTO "
          "engine.chat_messages (session_id, role, content, user_message_id) VALUES "
          "('00000000-0000-0000-0000-0000000000d1', 'assistant', 'yes', "
          "'00000000-0000-0000-0000-0000000000e1');",
          rated, client_msg_id(1)));
  const Texts frames = chat.turn(body_of("hi", 1));
  if (needs == "null") {
    CHECK(frames.front().contains(R"("type":"meta")"));
  } else {
    CHECK(frames.front() ==
          R"({"type":"body_state","user_message_id":"00000000-0000-0000-0000-0000000000e1",)"
          R"("effects":[],"needs":)" +
              needs + "}");
  }
}

TEST_CASE("stream::duplicate_in_progress_is_409", "[db]") {
  const std::shared_ptr<Env> env = std::make_shared<Env>();
  ChatServer chat(slow_rule("late", 1500, 1), kOneModel, env);
  const auto first = chat.send(body_of("hello there", 1));
  first->read_until(R"("type":"meta")");

  const auto second = chat.send(body_of("hello there", 1));
  const Answer refused = read_answer(*second);
  const std::string message = chat.text("SELECT " + user_row(1) + "::text");
  CHECK(refused.head.starts_with("HTTP/1.1 409 Conflict\r\n"));
  CHECK(refused.body ==
        std::format(
            R"({{"code":"duplicate_in_progress","message":)"
            R"("same (session_id, client_msg_id) is still generating",)"
            R"("original_user_message_id":"{}","user_message":"上一条消息正在处理中，请稍候"}})",
            message));
  CHECK(first->read_chunked().contains("late"));
  CHECK(chat.settled() == "done");
  // The refused send gave its slot back.
  CHECK(chat.slots_free());

  // One that failed for good is refused for good.
  chat.run("DELETE FROM engine.chat_messages WHERE role = 'assistant'; UPDATE "
           "engine.chat_turn_queue SET status = 'failed'");
  const auto third = chat.send(body_of("hello there", 1));
  CHECK(read_answer(*third).body ==
        std::format(R"({{"code":"duplicate_failed","message":)"
                    R"("same (session_id, client_msg_id) terminally failed; a same-id retry can )"
                    R"(never succeed","original_user_message_id":"{}","user_message":)"
                    R"("这条消息发送失败，请重新发送"}})",
                    message));
  CHECK(chat.slots_free());
}

TEST_CASE("stream::fourth_concurrent_stream_is_refused", "[db]") {
  ChatServer chat(slow_rule("late", 1500, 3));
  std::vector<std::unique_ptr<Client>> clients;
  for (int n = 1; n <= 3; ++n) {
    clients.push_back(chat.send(body_of("hello", n)));
  }
  for (const auto& client : clients) {
    client->read_until(R"("type":"meta")");
  }
  const auto fourth = chat.send(body_of("hello", 4));
  const Answer refused = read_answer(*fourth);
  CHECK(refused.head.starts_with("HTTP/1.1 429 Too Many Requests\r\n"));
  CHECK(refused.body == R"~({"code":"rate_limited","message":"per-user stream cap reached (3)",)~"
                        R"("user_message":"请求过多，请稍后再试"})");
  for (const auto& client : clients) {
    CHECK(client->read_chunked().contains(R"("type":"final")"));
  }
  CHECK(chat.settled() == "done,done,done");
  CHECK(chat.slots_free());
  // The refused send wrote nothing, and goes through now.
  CHECK(chat.scalar<std::int64_t>("SELECT count(*) FROM engine.chat_messages WHERE role = "
                                  "'user'") == 3);
  CHECK(chat.turn(body_of("hello", 4)).back().contains(R"("type":"final")"));
  CHECK(chat.slots_free());
}

TEST_CASE("stream::exception_in_turn_task_ends_stream_and_leaves_claimed", "[db]") {
  // A body that starts with a byte order mark makes the provider client throw where the crate
  // upstream parses it with panics.
  ChatServer chat(
      Value::parse(R"({"rules":[{"match":{"path":"/api/v1/chat/completions"},"respond":{"chunks":[)"
                   R"({"b64":"77u/ZGF0YTogW0RPTkVdCgo="}]}}]})"));
  const Texts frames = chat.turn(body_of("hello", 1));
  CHECK(masked(frames) == Texts{R"({"type":"meta","message_id":"<ulid>","action_type":"reply"})"});
  CHECK(chat.slots_free());
  CHECK(chat.text("SELECT concat_ws('|', status, last_error IS NULL) FROM "
                  "engine.chat_turn_queue") == "claimed|t");
  CHECK(chat.scalar<std::int64_t>("SELECT count(*) FROM engine.chat_messages") == 1);
  // The server goes on.
  CHECK(chat.turn(body_of("hello", 2)).back().contains(R"("type":"final")"));
}

TEST_CASE("stream::generation_timeout_emits_error_frame", "[db]") {
  const std::shared_ptr<Env> env = std::make_shared<Env>();
  env->chat_queue.generation_timeout = std::chrono::seconds(1);
  ChatServer chat(
      Value::parse(
          R"~({"rules":[{"match":{"path":"/api/v1/chat/completions"},"respond":{"end":"stall","chunks":[
            {"data":"data: {\"choices\":[{\"delta\":{\"content\":\"so\"}}]}\n\n"}]}}]})~"),
      kOneModel, env);
  const Texts frames = chat.turn(body_of("hello", 1));
  CHECK(
      masked(frames) ==
      Texts{
          R"({"type":"meta","message_id":"<ulid>","action_type":"reply"})",
          R"({"type":"delta","message_id":"<ulid>","content":"so"})",
          R"({"type":"error","code":"generation_timeout","retryable":true,"message":"generation timeout","user_message":"生成超时，请稍后再试"})",
      });
  CHECK(chat.settled() == "failed");
  CHECK(chat.text("SELECT last_error FROM engine.chat_turn_queue") == "generation timeout");
  CHECK(chat.text("SELECT string_agg(role || '|' || content, ';' ORDER BY sent_at) FROM "
                  "engine.chat_messages") == "user|hello;system_error|AI 回复失败，请稍后再试");
  CHECK(chat.slots_free());
}

// A turn out of time is left where it waits: whatever that wait was for, the frame after it is the
// timeout's, and it is the last.
TEST_CASE("stream::a_timeout_while_the_reply_is_stored", "[db]") {
  ChatServer chat(slow_rule("late", 500, 1), kOneModel, short_generation());
  const auto client = chat.send(body_of("hello", 1));
  client->read_head();
  // The turn is past its reads once its first frame is out; from here it can store nothing.
  std::string stream = client->read_until("\n\n\r\n");
  auto lock = chat.hold("LOCK TABLE engine.chat_messages IN SHARE MODE");
  stream += client->read_chunked();
  chat.release(lock);
  CHECK(masked(events(dechunk(stream))) ==
        Texts{
            R"({"type":"meta","message_id":"<ulid>","action_type":"reply"})",
            R"({"type":"delta","message_id":"<ulid>","content":"late"})",
            std::string(kTimedOut),
        });
  CHECK(chat.settled() == "failed");
  CHECK(chat.slots_free());
}

TEST_CASE("stream::a_timeout_while_the_stand_in_is_read_or_stored", "[db]") {
  const Texts expected{
      R"({"type":"meta","message_id":"<ulid>","action_type":"reply"})",
      R"({"type":"done","message_id":"<ulid>","truncated":true,"usage":null,"generation_id":null})",
      std::string(kTimedOut),
  };
  SECTION("read") {
    ChatServer chat(all_down(), kOneModel, short_generation());
    auto lock = chat.hold("LOCK TABLE engine.error_handling_config IN ACCESS EXCLUSIVE MODE");
    CHECK(masked(chat.turn(body_of("hello", 1))) == expected);
    chat.release(lock);
    // The failed bubble is stored, which is what the queue takes for an answer.
    CHECK(chat.settled() == "done");
  }
  SECTION("stored") {
    ChatServer chat(all_down(), kOneModel, short_generation(),
                    slow_trigger("INSERT ON engine.chat_messages",
                                 "NEW.metadata->>'fallback_reason' = 'stream_failure'"));
    CHECK(masked(chat.turn(body_of("hello", 1))) == expected);
    CHECK(chat.settled() == "done");
  }
}

TEST_CASE("stream::a_timeout_while_the_ghost_streak_is_reset", "[db]") {
  ChatServer chat(
      no_rules(), kOneModel, short_generation(),
      "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, ghost_streak) "
      "VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1', "
      "'00000000-0000-0000-0000-0000000000b1', 2);" +
          slow_trigger("UPDATE ON engine.companion_affinity",
                       "OLD.ghost_streak <> 0 AND NEW.ghost_streak = 0"));
  const Texts frames = chat.turn(body_of("hello", 1));
  REQUIRE(frames.size() > 2);
  CHECK(frames[frames.size() - 2].starts_with(R"({"type":"done")"));
  CHECK(frames.back() == kTimedOut);
  CHECK(chat.settled() == "done");
}

TEST_CASE("stream::the_chain_falls_back", "[db]") {
  // The first model is rate limited; the second answers.
  ChatServer chat(Value::parse(
                      R"~({"rules":[
            {"match":{"path":"/api/v1/chat/completions","model":"fake/primary"},"times":2,
             "respond":{"openrouter_error":{"status":429,"code":429,"message":"slow down"}}},
            {"match":{"path":"/api/v1/chat/completions","model":"fake/second","body_contains":"twice"},
             "respond":{"chunks":[{"data":"data: {\"id\":\"g-2\",\"model\":\"m\",\"choices\":[{\"delta\":{\"content\":\"cut\"},\"finish_reason\":\"length\"}]}\n\ndata: [DONE]\n\n"}]}}
          ]})~"),
                  kTwoModels);
  const Texts frames = masked(chat.turn(body_of("hello", 1)));
  REQUIRE(frames.size() == 7);
  CHECK(frames[0] ==
        R"({"type":"meta","message_id":"<ulid>","action_type":"reply","model":"fake/primary"})");
  CHECK(
      frames[1] ==
      R"({"type":"done","message_id":"<ulid>","truncated":true,"usage":null,"generation_id":null})");
  CHECK(frames[2] ==
        R"({"type":"meta","message_id":"<ulid>","action_type":"reply","model":"fake/second",)"
        R"("continues_from":"<ulid>"})");
  CHECK(frames.back().starts_with(
      R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,"retries_chat":1,)"
      R"("retries_filter":0,"llm_attempts":[{"task":"chat_companion","model":"fake/primary",)"
      R"("http_status":429,"provider_code":"429",)"));
  CHECK(chat.text("SELECT string_agg(concat_ws('|', content, truncated, llm_attempts IS NULL, "
                  "continues_from_message_id IS NULL), ';' ORDER BY truncated DESC) FROM "
                  "engine.chat_messages WHERE role = 'assistant'") == "|t|t|t;echo: hello|f|f|f");
  CHECK(chat.settled() == "done");

  // Neither serves, and there is no stored phrase: the turn sent a `done`, so it counts as run.
  chat.run("DELETE FROM engine.error_handling_config");
  const Texts failed = masked(chat.turn(body_of("twice", 2)));
  CHECK(failed.back() ==
        R"({"type":"error","code":"rate_limited","retryable":true,"message":)"
        R"("all fallback models truncated","user_message":"AI 服务暂时不可用，稍后再试",)"
        R"("upstream_status":429,"provider_code":"429"})");
  CHECK(chat.settled() == "done,done");
  CHECK(chat.slots_free());
}

TEST_CASE("stream::a_stored_phrase_stands_for_a_failed_chain", "[db]") {
  ChatServer chat(Value::parse(
                      R"~({"rules":[
            {"match":{"path":"/api/v1/chat/completions","model":"fake/primary"},
             "respond":{"openrouter_error":{"status":503,"code":503,"message":"down"}}}
          ]})~"),
                  kOneModel, std::make_shared<Env>(),
                  "UPDATE engine.error_handling_config SET payload = '[\"等我一下\"]';");
  const Texts frames = masked(chat.turn(body_of("hello", 1)));
  REQUIRE(frames.size() == 6);
  CHECK(frames[2] ==
        R"({"type":"meta","message_id":"<ulid>","action_type":"reply","continues_from":"<ulid>"})");
  CHECK(frames[3] == R"({"type":"delta","message_id":"<ulid>","content":"等我一下"})");
  CHECK(
      frames[4] ==
      R"({"type":"done","message_id":"<ulid>","truncated":false,"usage":null,"generation_id":null})");
  CHECK(frames[5].ends_with(R"("gateway_errors":[{"task":"chat_companion","kind":)"
                            R"("chain_exhausted","message":"all 1 candidates failed"}]})"));
  CHECK(chat.text("SELECT concat_ws('|', content, metadata->>'fallback_reason', "
                  "metadata->>'retries_chat', jsonb_array_length(llm_attempts), "
                  "jsonb_array_length(gateway_errors)) FROM engine.chat_messages WHERE role = "
                  "'assistant' AND NOT truncated") == "等我一下|stream_failure|0|1|1");
  CHECK(chat.settled() == "done");
}

TEST_CASE("stream::an_empty_reply_is_a_silence_that_counts_for_nothing", "[db]") {
  ChatServer chat(
      Value::parse(
          R"~({"rules":[{"match":{"path":"/api/v1/chat/completions"},"times":1,"respond":{"chunks":[
            {"data":"data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"}]}}]})~"),
      kOneModel, std::make_shared<Env>(),
      "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, ghost_streak) "
      "VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1', "
      "'00000000-0000-0000-0000-0000000000b1', 2);");
  CHECK(
      masked(chat.turn(body_of("hello", 1))) ==
      Texts{
          R"({"type":"meta","message_id":"<ulid>","action_type":"reply"})",
          R"({"type":"done","message_id":"<ulid>","truncated":false,"usage":null,"generation_id":null,"ghost_fallback":true})",
          R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,"retries_chat":0,"retries_filter":0})",
      });
  CHECK(chat.text("SELECT metadata->>'fallback_reason' FROM engine.chat_messages WHERE role = "
                  "'assistant'") == "empty_completion");
  CHECK(chat.scalar<std::int32_t>("SELECT ghost_streak FROM engine.companion_affinity") == 2);
  REQUIRE(chat.settled() == "done");
  // It replays as it was sent, and an answer ends the streak.
  CHECK(chat.turn(body_of("hello", 1)).at(1).contains(R"("ghost_fallback":true)"));
  CHECK(chat.turn(body_of("hello", 2)).size() > 3);
  REQUIRE(chat.settled() == "done,done");
  CHECK(chat.scalar<std::int32_t>("SELECT ghost_streak FROM engine.companion_affinity") == 0);
}

TEST_CASE("stream::an_empty_reply_gives_way_to_the_next_model", "[db]") {
  ChatServer chat(
      Value::parse(
          R"~({"rules":[{"match":{"path":"/api/v1/chat/completions","model":"fake/primary"},"respond":{"chunks":[
            {"data":"data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n"}]}}]})~"),
      kTwoModels);
  const Texts frames = masked(chat.turn(body_of("hello", 1)));
  REQUIRE(frames.size() == 7);
  // The empty bubble is given up on: no silence, and not a failure either.
  CHECK(
      frames[1] ==
      R"({"type":"done","message_id":"<ulid>","truncated":true,"usage":null,"generation_id":null})");
  CHECK(frames[2] ==
        R"({"type":"meta","message_id":"<ulid>","action_type":"reply","model":"fake/second",)"
        R"("continues_from":"<ulid>"})");
  CHECK(
      frames.back() ==
      R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,"retries_chat":1,"retries_filter":0})");
  CHECK(chat.text("SELECT string_agg(concat_ws('|', content, truncated, metadata ? "
                  "'fallback_reason'), ';' ORDER BY truncated DESC) FROM engine.chat_messages "
                  "WHERE role = 'assistant'") == "|t|f;echo: hello|f|f");
  CHECK(chat.settled() == "done");
}

// A new session's affinity is cold enough for her to stay silent once ten messages are behind it.
TEST_CASE("stream::the_rules_meet_a_turn_with_silence", "[db]") {
  ChatServer chat(no_rules(), kOneModel, std::make_shared<Env>(), earlier_messages(10));
  CHECK(
      masked(chat.turn(body_of("hello", 1))) ==
      Texts{
          R"({"type":"meta","message_id":"<ulid>","action_type":"ghost"})",
          R"({"type":"done","message_id":"<ulid>","truncated":false,"usage":null,"generation_id":null})",
          R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,"retries_chat":0,"retries_filter":0})",
      });
  CHECK(chat.settled() == "done");
  CHECK(chat.scalar<bool>("SELECT ghost_decision FROM engine.chat_messages WHERE id = " +
                          user_row(1)));
  CHECK(chat.scalar<std::int64_t>("SELECT count(*) FROM engine.chat_messages WHERE role = "
                                  "'assistant'") == 0);
  CHECK(chat.text("SELECT concat_ws('|', ghost_streak, total_ghosts, last_ghost_at IS NOT NULL) "
                  "FROM engine.companion_affinity") == "1|1|t");
  CHECK(chat.provider().requests().empty());

  // It throws the dice before the decision and those of the tone, no nudge and no clothing coin.
  CHECK(draws_of_turn(earlier_messages(10)) == "u64 u64 u64 u64 u64 u64 u64 u64 ");
}

// Only an ordinary message answers a choice of hers that is waiting.
TEST_CASE("stream::an_action_leaves_her_choice_pending", "[db]") {
  ChatServer chat(no_rules(), kOneModel, std::make_shared<Env>(),
                  "INSERT INTO engine.life_choices (session_id, kind, status, tier_gap, asked_at) "
                  "VALUES ('00000000-0000-0000-0000-0000000000d1', 'confess', 'pending', NULL, "
                  "now() - interval '1 minute');");
  const std::string kiss = std::format(
      R"({{"content":"here","client_msg_id":"{}","action":{{"type":"kiss"}}}})", client_msg_id(1));
  CHECK(chat.turn(kiss).back().contains(R"("type":"final")"));
  CHECK(chat.settled() == "done");
  CHECK(chat.text("SELECT status FROM engine.life_choices") == "pending");
  CHECK(chat.turn(body_of("hello", 2)).back().contains(R"("type":"final")"));
  CHECK(chat.text("SELECT status FROM engine.life_choices") == "ignored");
}

TEST_CASE("stream::output_regex_strips_the_reply", "[db]") {
  ChatServer chat(no_rules(), R"~(
[tasks.chat_companion]
model = "fake/primary"
temperature = 0.8
max_tokens = 400

[[tasks.chat_companion.output_regex]]
models = ["fake/primary"]
pattern = "^echo: "
replacement = ""
)~");
  const Texts frames = chat.turn(body_of("hello there", 1));
  std::string shown;
  for (const std::string& frame : frames) {
    const Value json = Value::parse(frame);
    if (json["type"] == "delta") {
      shown += json["content"].get<std::string>();
    }
  }
  CHECK(shown == "hello there");
  CHECK(frames.back().starts_with(R"({"type":"final","filtered":true,)"));
  CHECK(chat.text("SELECT concat_ws('|', content, pre_filter_content, filter_model, "
                  "filter_triggers::text, left(f_client_msg_id, 2), length(f_client_msg_id)) FROM "
                  "engine.chat_messages WHERE role = 'assistant'") ==
        R"(hello there|echo: hello there|<regex>|{"regex": [0]}|f_|28)");
}

TEST_CASE("stream::the_turn_outlives_its_client", "[db]") {
  ChatServer chat(slow_rule("late", 800, 1));
  const auto client = chat.send(body_of("hello", 1));
  client->read_until(R"("type":"meta")");
  client->close();
  CHECK(chat.settled() == "done");
  CHECK(chat.text("SELECT content FROM engine.chat_messages WHERE role = 'assistant'") == "late");
  CHECK(chat.slots_free());
}

// Upstream drops the handler, which then logs nothing of the read it was waiting for.
TEST_CASE("stream::a_replay_ends_with_its_client", "[db]") {
  // The log keeps a pointer to its stream until the next `init`.
  static std::ostringstream lines;
  static std::ostringstream after;
  const auto no_variables = [](std::string_view) { return std::optional<std::string>{}; };
  // A turn already answered.
  ChatServer chat(
      no_rules(), kOneModel, std::make_shared<Env>(),
      std::format("INSERT INTO engine.chat_messages (session_id, role, content, client_msg_id) "
                  "VALUES ('00000000-0000-0000-0000-0000000000d1', 'user', 'hello', '{}'); INSERT "
                  "INTO engine.chat_messages (session_id, role, content, user_message_id) SELECT "
                  "session_id, 'assistant', 'hi', id FROM engine.chat_messages",
                  client_msg_id(1)));
  REQUIRE(chat.turn(body_of("hello", 1)).size() == 4);
  REQUIRE(chat.slots_free());

  eros::server::log::init(no_variables, lines, std::cerr);
  auto lock = chat.hold("LOCK TABLE engine.activities IN ACCESS EXCLUSIVE MODE");
  const auto client = chat.send(body_of("hello", 1));
  std::int64_t waiting = 0;
  for (int i = 0; i < 400 && waiting == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    waiting = chat.scalar<std::int64_t>(
        "SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() AND "
        "wait_event_type = 'Lock' AND query LIKE '%a.sub_session_id = $1%'");
  }
  REQUIRE(waiting == 1);
  client->close();
  CHECK(chat.slots_free());
  chat.release(lock);
  eros::server::log::init(no_variables, after, std::cerr);
  CHECK_FALSE(lines.str().contains("lingering effects"));
}

TEST_CASE("stream::an_offline_persona_does_not_answer", "[db]") {
  ChatServer chat(no_rules(), kOneModel, std::make_shared<Env>(),
                  "INSERT INTO engine.persona_events (instance_id, event_key, kind, started_at, "
                  "ends_at) VALUES ('00000000-0000-0000-0000-0000000000b1', 'k', 'busy', now() - "
                  "interval '1 hour', now() + interval '1 hour');");
  CHECK(
      masked(chat.turn(body_of("hello", 1))) ==
      Texts{
          R"({"type":"meta","message_id":"<ulid>","action_type":"ghost"})",
          R"({"type":"done","message_id":"<ulid>","truncated":false,"usage":null,"generation_id":null})",
          R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,"retries_chat":0,"retries_filter":0})",
      });
  CHECK(chat.settled() == "done");
  CHECK(chat.scalar<bool>("SELECT ghost_decision FROM engine.chat_messages"));
  CHECK(chat.scalar<std::int32_t>("SELECT total_ghosts FROM engine.companion_affinity") == 0);
  CHECK(chat.provider().requests().empty());
}

TEST_CASE("stream::path_error_precedes_body_error", "[db]") {
  const ChatServer chat(no_rules());
  const auto answer = [&](std::string_view session, std::string_view body) {
    const auto client = chat.connect();
    client->send(post_json(std::format("/comp/chat/{}/message/stream", session), id(kUser), body));
    return read_answer(*client);
  };
  const Answer path = answer("nope", "{");
  CHECK(path.head.starts_with("HTTP/1.1 400 Bad Request\r\n"));
  CHECK(path.body.starts_with("Invalid URL: Cannot parse `session_id` with value `nope`: "));
  const Answer body = answer("00000000-0000-0000-0000-0000000000d1", "{");
  CHECK(body.head.starts_with("HTTP/1.1 400 Bad Request\r\n"));
  CHECK(body.body.starts_with("Failed to parse the request body as JSON: "));
  // A session of someone else's, then one that is not there: neither takes a slot.
  const Answer missing = answer("00000000-0000-0000-0000-0000000000ff", body_of("hello", 1));
  CHECK(missing.head.starts_with("HTTP/1.1 404 Not Found\r\n"));
  const auto anonymous = chat.connect();
  anonymous->send(post(kPath, "content-type: application/json\r\n", body_of("hello", 1)));
  CHECK(read_answer(*anonymous).head.starts_with("HTTP/1.1 401 Unauthorized\r\n"));
  CHECK(chat.slots_free());
}
