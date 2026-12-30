// SPDX-License-Identifier: MIT
// A turn the judge decides (`run_stream_with`), over a migrated database and the fake provider: the
// frames and rows of each arm, the draws, and what outlives a client that leaves.
#include "pipeline/frames.hpp"
#include "pipeline/stream.hpp"
#include "pipeline/turn_tone.hpp"
#include "rng.hpp"
#include "routes/companion_stream.hpp"
#include "support/fake_provider.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/side_call.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/system/system_error.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <future>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::Tone;
using core::UserAction;
using core::Value;
using eros::server::testing::answers;
using eros::server::testing::answers_nothing;
using eros::server::testing::fails;
using eros::server::testing::FilterTurn;
using eros::server::testing::on_own_strand;
using eros::server::testing::script;
using eros::server::testing::slow_write;
using eros::server::testing::streams;
using eros::server::testing::turn_message;
using eros::server::testing::turn_session;
using eros::server::testing::turn_user;
using eros::store::testing::id;
using eros::store::testing::must;
using Texts = std::vector<std::string>;

constexpr std::string_view kInstance = "00000000-0000-0000-0000-0000000000b1";

constexpr std::string_view kJudged = R"(
[tasks.chat_companion]
model = "fake/primary"
[tasks.pde_decision]
model = "fake/judge"
filter_prompt = "DECIDE"
)";

constexpr std::string_view kProduct = R"(
[tasks.chat_product_qa]
model = "fake/product"
fallback = ["fake/product2"]
filter_prompt = "THE PRODUCT"
)";

constexpr std::string_view kDirector = R"(
[tasks.pde_scene]
model = "fake/director"
filter_prompt = "PLACE"
)";

constexpr std::string_view kComposer = R"(
[tasks.chat_image_prompt_compose]
model = "fake/draw"
filter_prompt = "DRAW"
)";

// The judge's answer, after a thought.
Value verdict(std::string_view json) {
  Value out = streams("fake/judge", {{.text = std::string(json)}});
  Value thought;
  thought["data"] = "data: {\"choices\":[{\"delta\":{\"reasoning\":\"hmm\"}}]}\n\n";
  Value& chunks = out["respond"]["chunks"];
  chunks.insert(chunks.begin(), std::move(thought));
  return out;
}

// Twelve messages from before the turn, enough for her to stay silent.
constexpr std::string_view kEarlier =
    "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) SELECT "
    "'00000000-0000-0000-0000-0000000000d1', 'user', 'earlier ' || n, now() - make_interval(mins "
    "=> n) FROM generate_series(1, 12) n;";

// The user's message carries the action the turn answers.
constexpr std::string_view kActed =
    "UPDATE engine.chat_messages SET metadata = '{\"action\":{\"type\":\"kiss\"}}' WHERE id = "
    "'00000000-0000-0000-0000-0000000000e1';";

constexpr std::string_view kNeeds =
    R"("needs":{"social":"high","emotional":"mid","outing":"low","indulgence":"mid"})";

// The frames of a silence, and the `final` of a turn on which nothing failed.
constexpr std::string_view kGhostMeta =
    R"({"type":"meta","message_id":"<ulid>","action_type":"ghost"})";
constexpr std::string_view kEmptyDone =
    R"({"type":"done","message_id":"<ulid>","truncated":false,"usage":null,"generation_id":null})";
constexpr std::string_view kFinal =
    R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,"retries_chat":0,"retries_filter":0})";
constexpr std::string_view kReplyMeta =
    R"({"type":"meta","message_id":"<ulid>","action_type":"reply"})";
constexpr std::string_view kThought = R"({"type":"reasoning","content":"hmm"})";

// The decision's audit row.
constexpr std::string_view kDecision =
    "SELECT COALESCE(max(concat_ws('|', status, action, COALESCE(proposed_action, '-'), "
    "COALESCE(generation_id, '-'), COALESCE(jsonb_array_length(llm_attempts), 0))), '') FROM "
    "engine.companion_decision_events";

std::string masked(const std::string& text) {
  static const std::regex ulid("[0-7][0-9A-HJKMNP-TV-Z]{25}");
  static const std::regex generation("fake-gen-[0-9a-f]{16}");
  return std::regex_replace(std::regex_replace(text, ulid, "<ulid>"), generation, "<gen>");
}

// Records the draws, `f` for one of a double and `b` for a coin, and gives each nought.
class Dice final : public eros::server::Rng {
public:
  std::uint32_t next_u32() override {
    drawn += 'b';
    return 0;
  }
  std::uint64_t next_u64() override {
    drawn += 'f';
    return 0;
  }

  std::string drawn;
};

struct ClientLeft : std::runtime_error {
  ClientLeft() : std::runtime_error("the client has left") {}
};

class JudgedTurn : public FilterTurn {
public:
  JudgedTurn(const std::vector<Value>& rules, const std::string& config, std::string_view sql = "")
      : FilterTurn(script(rules), config, sql) {}

  // The turn's inputs, for the message `hello` stored under `turn_message()`.
  pipeline::TurnInputs inputs() {
    const auto persona = run(eros::store::repo::persona::load_companion(pool(), id(kInstance)));
    return {
        .message =
            {
                .user_message_id = turn_message(),
                .session_id = turn_session(),
                .user_id = turn_user(),
                .instance_id = id(kInstance),
                .content = "hello",
            },
        .persona = must(persona.value()),
    };
  }

  // Runs a turn and gives its frames. The client leaves at the first frame that holds `leaves_at`.
  Texts turn(pipeline::TurnInputs in, std::string_view leaves_at = "") {
    Texts frames;
    auto done = asio::co_spawn(
        asio::make_strand(io()),
        pipeline::run_stream_with(state(), std::move(in), sink(frames, leaves_at), &dice),
        asio::use_future);
    finish(done);
    if (leaves_at.empty()) {
      done.get();
    } else {
      CHECK_THROWS_AS(done.get(), ClientLeft);
    }
    return frames;
  }
  Texts turn() { return turn(inputs()); }

  // Cancels a turn once `model` has been asked.
  void cancelled_while_asking(std::string_view model) { cancelled_while_asking(model, inputs()); }
  void cancelled_while_asking(std::string_view model, pipeline::TurnInputs in) {
    Texts frames;
    asio::cancellation_signal cancel;
    auto done =
        asio::co_spawn(asio::make_strand(io()),
                       pipeline::run_stream_with(state(), std::move(in), sink(frames, ""), &dice),
                       asio::bind_cancellation_slot(cancel.slot(), asio::use_future));
    io().restart();
    while (requests_to(model).empty()) {
      io().run_for(std::chrono::milliseconds(10));
      io().restart();
    }
    cancel.emit(asio::cancellation_type::terminal);
    finish(done);
    CHECK_THROWS_AS(done.get(), boost::system::system_error);
  }

  // Cancels a turn during its `slow_write`, and gives its frames.
  Texts cancelled_in_write(pipeline::TurnInputs in) {
    Texts frames;
    check_cancelled_in_write(
        on_own_strand(pipeline::run_stream_with(state(), std::move(in), sink(frames, ""), &dice)));
    return frames;
  }

  // The bodies of the requests to `model`.
  [[nodiscard]] std::vector<Value> requests_to(std::string_view model) const {
    std::vector<Value> out;
    for (const Value& request : provider().requests()) {
      if (request["body"].contains("model") && request["body"]["model"] == model) {
        out.push_back(request["body"]);
      }
    }
    return out;
  }
  // The system and the last user message of the one request to `model`.
  [[nodiscard]] std::pair<std::string, std::string> asked_of(std::string_view model) const {
    const auto bodies = requests_to(model);
    REQUIRE(bodies.size() == 1);
    const Value& messages = bodies.front()["messages"];
    return {messages.front()["content"].get<std::string>(),
            messages.back()["content"].get<std::string>()};
  }

  // Of the user's row: silence, needs, whether it was read, the action's answer and the channel.
  std::string user_row() {
    return text("SELECT concat_ws('|', ghost_decision, COALESCE(metadata->'needs'->>'social', "
                "'-'), read_at IS NOT NULL, COALESCE(metadata->'action'->>'response', '-'), "
                "COALESCE(channel, '-')) FROM engine.chat_messages WHERE id = "
                "'00000000-0000-0000-0000-0000000000e1'");
  }
  // Her replies, their channel and their tone.
  std::string replies() {
    return text("SELECT COALESCE(string_agg(concat_ws('|', content, truncated, COALESCE(channel, "
                "'-'), COALESCE(metadata->>'tone', '-')), ';' ORDER BY sent_at), '') FROM "
                "engine.chat_messages WHERE role = 'assistant'");
  }

  Dice dice;

private:
  static pipeline::FrameSink sink(Texts& frames, std::string_view leaves_at) {
    return [&frames, leaves_at](const pipeline::ProtocolFrame& frame) {
      frames.push_back(masked(pipeline::to_json_text(frame)));
      if (!leaves_at.empty() && frames.back().contains(leaves_at)) {
        throw ClientLeft();
      }
    };
  }

  void finish(const std::future<void>& done) {
    io().restart();
    while (done.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      io().run_one();
    }
  }
};

std::string joined(const Texts& texts) {
  std::string out;
  for (const std::string& text : texts) {
    out += text + "\n";
  }
  return out;
}

// The `type` of each frame, in order.
std::string types(const Texts& frames) {
  std::string out;
  for (const std::string& frame : frames) {
    out += Value::parse(frame)["type"].get<std::string>() + " ";
  }
  return out;
}

std::string toned(std::string_view tones) {
  return std::format(R"(
[tasks.chat_companion]
model = "fake/primary"
tones = {{ {} }}
[tasks.pde_decision]
model = "fake/judge"
filter_prompt = "DECIDE"
)",
                     tones);
}

// The pair's affinity row: how close they are, and whether a cold war is on.
std::string pair_at(double chemistry, bool cold_war) {
  return std::format("INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, "
                     "intimacy, tension, relationship_status, cold_war_since) VALUES "
                     "('00000000-0000-0000-0000-0000000000d1', "
                     "'00000000-0000-0000-0000-0000000000c1', "
                     "'00000000-0000-0000-0000-0000000000b1', {0}, {0}, 'dating', {1});",
                     chemistry, cold_war ? "now()" : "NULL");
}

// An event of hers that began three hours ago and ends in `hours`.
std::string event_of(std::string_view kind, int hours) {
  return std::format("INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, "
                     "started_at, ends_at) VALUES ('00000000-0000-0000-0000-0000000000b1', "
                     "'00000000-0000-0000-0000-0000000000d1', '{0}', '{0}', now() - interval '3 "
                     "hours', now() + make_interval(hours => {1}));",
                     kind, hours);
}

std::string card(std::string_view art) {
  return std::format("UPDATE engine.persona_genomes SET art_metadata = '{}';", art);
}

} // namespace

TEST_CASE("judged_turn::the_judge_meets_the_turn_with_silence", "[db]") {
  JudgedTurn chat({verdict(std::format(R"({{"action":"ghost","inner_state":"烦",{}}})", kNeeds))},
                  std::string(kJudged), kEarlier);
  const std::string needs =
      R"({"type":"body_state","user_message_id":"00000000-0000-0000-0000-0000000000e1",)"
      R"("effects":[],"needs":{"social":"high","emotional":"mid","outing":"low",)"
      R"("indulgence":"mid"}})";
  CHECK(joined(chat.turn()) == joined({std::string(kThought), needs, std::string(kGhostMeta),
                                       std::string(kEmptyDone), std::string(kFinal)}));
  // The give, the period and the taste; the line of her needs; the five tones.
  CHECK(chat.dice.drawn == "fff"
                           "f"
                           "fffff");
  chat.until(std::string(kDecision), "ok|ghost|ghost|gen-fake/judge|0");
  CHECK(chat.user_row() == "t|high|t|-|-");
  CHECK(chat.replies().empty());
  CHECK(chat.text("SELECT concat_ws('|', ghost_streak, total_ghosts) FROM "
                  "engine.companion_affinity") == "1|1");
  CHECK(chat.asked() == Texts{"fake/judge"});
}

TEST_CASE("judged_turn::a_deployment_without_ghosting_answers", "[db]") {
  JudgedTurn chat({verdict(R"({"action":"ghost","inner_state":"有点烦他"})")},
                  std::string(kJudged) + "ghosting = false\n", kEarlier);
  CHECK(types(chat.turn()) == "reasoning meta delta delta done final ");
  chat.until(std::string(kDecision), "ok|reply_text|ghost|gen-fake/judge|0");
  CHECK(chat.asked_of("fake/primary").first.contains("有点烦他"));
  CHECK(chat.replies() == "echo: hello|f|-|-");
}

// A failed judge leaves the turn to the rules, and is told before what failed in the reply.
TEST_CASE("judged_turn::a_failed_judge_leaves_the_rules", "[db]") {
  JudgedTurn chat({fails("fake/judge", 503), fails("fake/primary", 503)},
                  "\n[tasks.chat_companion]\nmodel = \"fake/primary\"\nfallback = \"fake/second\"\n"
                  "[tasks.pde_decision]\nmodel = \"fake/judge\"\nfilter_prompt = \"DECIDE\"\n");
  const Texts frames = chat.turn();
  const Value last = Value::parse(frames.back());
  CHECK(last["type"] == "final");
  REQUIRE(last["llm_attempts"].size() == 2);
  CHECK(last["llm_attempts"][0]["task"] == "pde_decision");
  CHECK(last["llm_attempts"][1]["task"] == "chat_companion");
  chat.until("SELECT COALESCE(max(concat_ws('|', action, proposed_action IS NULL, "
             "jsonb_array_length(llm_attempts))), '') FROM engine.companion_decision_events",
             "reply_text|t|1");
}

TEST_CASE("judged_turn::an_action_is_answered_before_her_words", "[db]") {
  JudgedTurn chat(
      {
          verdict(std::format(
              R"({{"action":"reply_text","reply_mode":"ask","action_response":"refuse",{}}})",
              kNeeds)),
      },
      std::string(kJudged), kActed);
  auto in = chat.inputs();
  in.message.action = UserAction{UserAction::Kiss{}};
  const Texts frames = chat.turn(std::move(in));
  CHECK(types(frames) == "reasoning action_response body_state meta delta delta delta done final ");
  CHECK(frames[1] == R"({"type":"action_response","user_message_id":)"
                     R"("00000000-0000-0000-0000-0000000000e1","response":"refuse"})");
  CHECK(frames[3] == kReplyMeta);
  // No nudges; the pair's coin and the water's; the length of an event the action would start.
  CHECK(chat.dice.drawn == "fff"
                           "f"
                           "fffff"
                           "bb"
                           "f");
  CHECK(chat.user_row() == "f|high|t|refuse|-");
  // Her model reads the action before the text.
  CHECK(chat.replies() == "echo: （凑过来想亲你）hello|f|-|-");
}

// The status of the pair settles a break-up before the judge is asked, whatever it answers.
TEST_CASE("judged_turn::a_rule_overrules_the_judge", "[db]") {
  JudgedTurn chat({verdict(R"({"action":"reply_text","action_response":"accept"})")},
                  std::string(kJudged), kActed);
  auto in = chat.inputs();
  in.message.action = UserAction{UserAction::BreakUp{}};
  const Texts frames = chat.turn(std::move(in));
  CHECK(frames[1].ends_with(R"("response":"refuse"})"));
  // No taste is rolled after a refusal.
  CHECK(chat.dice.drawn == "ff"
                           "fffff"
                           "bb"
                           "f");
  CHECK(chat.user_row() == "f|-|t|refuse|-");
}

TEST_CASE("judged_turn::the_filters_draw_around_the_reply", "[db]") {
  JudgedTurn chat(
      {
          verdict(R"({"action":"reply_text"})"),
          answers("fake/input", R"({"rewrite":true,"content":"hello, you"})"),
          answers("fake/vision", R"({"description":"a cat on a roof"})"),
      },
      R"(
[tasks.chat_companion]
model = "fake/primary"
input_filter = true
output_filter = true
[tasks.pde_decision]
model = "fake/judge"
filter_prompt = "DECIDE"
[tasks.chat_input_filter]
model = "fake/input"
filter_prompt = "REWRITE"
[tasks.chat_output_filter]
model = "fake/output"
trigger = { random = 0.0 }
filter_prompt = "REWRITE"
[tasks.chat_vision]
model = "fake/vision"
filter_prompt = "DESCRIBE"
)",
      kEarlier);
  auto in = chat.inputs();
  in.message.image_url = "https://example.test/cat.png";
  chat.turn(std::move(in));
  // The nudges of a turn whose cadence the judge left open, the two coins, the two filters.
  CHECK(chat.dice.drawn == "fff"
                           "fffff"
                           "fff"
                           "bb"
                           "f"
                           "f");
  CHECK(chat.asked() ==
        Texts{"fake/judge", "fake/vision", "fake/input", "fake/embed", "fake/primary"});
  // The filter reads what the judge read.
  CHECK(chat.asked_of("fake/input").second.contains("earlier 1"));
  const std::string sent = chat.requests_to("fake/primary").front().dump();
  CHECK(sent.contains("hello, you"));
  CHECK(sent.contains("a cat on a roof"));
}

// The picture is all her answer: what the user sent is not described, and nothing is filtered.
TEST_CASE("judged_turn::a_picture_and_no_words", "[db]") {
  JudgedTurn chat(
      {
          verdict(R"({"action":"reply_image","aspect_ratio":"3:4","clothing":"运动背心"})"),
          answers("fake/draw", R"({"prompt":"on a rooftop","caption":"在天台"})"),
          answers("fake/director", R"({"now":"在天台吹风"})"),
      },
      std::string(kJudged) + std::string(kDirector) + std::string(kComposer) +
          "[tasks.chat_vision]\nmodel = \"fake/vision\"\nfilter_prompt = \"DESCRIBE\"\n");
  auto in = chat.inputs();
  in.message.image = eros::server::routes::ImageReplyParams{};
  in.message.image_url = "https://example.test/cat.png";
  chat.run(eros::store::testing::run_script(
      chat.pool(), "INSERT INTO engine.companion_affinity (session_id, user_id, instance_id, "
                   "ghost_streak) VALUES ('00000000-0000-0000-0000-0000000000d1', "
                   "'00000000-0000-0000-0000-0000000000c1', "
                   "'00000000-0000-0000-0000-0000000000b1', 2);"));
  const Texts frames = chat.turn(std::move(in));
  CHECK(types(frames) == "reasoning meta done image_request final ");
  CHECK(frames[1] == R"({"type":"meta","message_id":"<ulid>","action_type":"reply_image"})");
  CHECK(frames[2] == kEmptyDone);
  const Value request = Value::parse(frames[3]);
  CHECK(request["image_ref"] == "face");
  CHECK(request["aspect_ratio"] == "3:4");
  CHECK(frames[4] == kFinal);

  const Value image = chat.json("SELECT (metadata->'image')::text FROM engine.chat_messages WHERE "
                                "role = 'assistant'");
  CHECK(image["prompt"] == "on a rooftop");
  CHECK(image["caption"] == "在天台");
  CHECK(image["compose_model"] == "fake/draw");
  const Value row = chat.json("SELECT to_jsonb(e)::text FROM engine.chat_images_events e");
  CHECK(image["compose_event_id"] == row["id"]);
  CHECK(row["source"] == "chat_reply_image");
  CHECK(row["inputs"]["place"] == "在天台吹风");
  CHECK(request["composed_prompt"] ==
        core::base64::encode(row["composed_prompt"].get<std::string>(), core::base64::STANDARD));
  CHECK(chat.replies() == "|f|-|-");
  CHECK(chat.text("SELECT ghost_streak::text FROM engine.companion_affinity") == "0");
  // Her place and her outfit are kept.
  CHECK(chat.text("SELECT concat_ws('|', place, outfit) FROM engine.chat_scene_state") ==
        "在天台吹风|运动背心");
  // The director works beside the judge. What follows the turn may have asked by now as well.
  Texts asked = chat.asked();
  REQUIRE(asked.size() >= 3);
  asked.resize(3);
  std::ranges::sort(asked);
  CHECK(asked == Texts{"fake/director", "fake/draw", "fake/judge"});
  chat.until(std::string(kDecision), "ok|reply_image|reply_image|gen-fake/judge|0");
}

TEST_CASE("judged_turn::a_picture_after_her_words", "[db]") {
  const Value judge = verdict(R"({"action":"reply_text_image","clothing":"运动背心"})");
  const std::string config = std::string(kJudged) + std::string(kComposer);
  SECTION("sent") {
    JudgedTurn chat({judge, answers("fake/draw", R"({"prompt":"on a rooftop"})")}, config);
    auto in = chat.inputs();
    in.message.image = eros::server::routes::ImageReplyParams{};
    const Texts frames = chat.turn(std::move(in));
    CHECK(types(frames) == "reasoning meta delta delta done image_request final ");
    CHECK(frames[1] == R"({"type":"meta","message_id":"<ulid>","action_type":"reply_text_image"})");
    CHECK(chat.replies() == "echo: hello|f|-|-");
    CHECK(chat.text("SELECT metadata->'image'->>'prompt' FROM engine.chat_messages WHERE role = "
                    "'assistant'") == "on a rooftop");
    CHECK(chat.text("SELECT source FROM engine.chat_images_events") == "chat_reply_text_image");
    CHECK(chat.text("SELECT outfit FROM engine.chat_scene_state") == "运动背心");
  }
  // The composer's failure comes last, though it was asked before her model.
  SECTION("without the composer's help") {
    JudgedTurn chat(
        {
            fails("fake/draw", 503),
            judge,
            fails("fake/primary", 503),
            streams("fake/second", {{.text = "好呀"}}),
        },
        std::format(
            "\n[tasks.chat_companion]\nmodel = \"fake/primary\"\nfallback = "
            "\"fake/second\"\n[tasks.pde_decision]\nmodel = \"fake/judge\"\nfilter_prompt = "
            "\"DECIDE\"\n{}",
            kComposer));
    auto in = chat.inputs();
    in.message.image = eros::server::routes::ImageReplyParams{};
    const Texts frames = chat.turn(std::move(in));
    CHECK(types(frames) == "reasoning meta done meta delta done image_request final ");
    const Value last = Value::parse(frames.back());
    REQUIRE(last["llm_attempts"].size() == 2);
    CHECK(last["llm_attempts"][0]["task"] == "chat_companion");
    CHECK(last["llm_attempts"][1]["task"] == "chat_image_prompt_compose");
    CHECK(chat.text("SELECT status FROM engine.chat_images_events") == "exhausted");
  }
  // What the filter made of her text is what the composer reads too.
  SECTION("from the text her model reads") {
    JudgedTurn chat(
        {
            judge,
            answers("fake/draw", "SUBJECT"),
            answers("fake/input", R"({"rewrite":true,"content":"hello, you"})"),
        },
        std::string("\n[tasks.chat_companion]\nmodel = \"fake/primary\"\ninput_filter = true\n"
                    "[tasks.pde_decision]\nmodel = \"fake/judge\"\nfilter_prompt = \"DECIDE\"\n"
                    "[tasks.chat_input_filter]\nmodel = \"fake/input\"\nfilter_prompt = "
                    "\"REWRITE\"\n") +
            std::string(kComposer));
    auto in = chat.inputs();
    in.message.image = eros::server::routes::ImageReplyParams{};
    chat.turn(std::move(in));
    CHECK(chat.asked_of("fake/draw").second.contains("[对方最新消息]\nhello, you"));
  }
}

// Neither the picture's row nor her outfit is written by a turn that ends before them.
TEST_CASE("judged_turn::a_picture_given_up", "[db]") {
  constexpr std::string_view kNothingKept =
      "SELECT concat_ws('|', (SELECT count(*) FROM engine.chat_images_events), (SELECT count(*) "
      "FROM engine.chat_scene_state), (SELECT count(*) FROM engine.chat_messages WHERE metadata ? "
      "'image'))";
  const std::string config = std::string(kJudged) + std::string(kComposer);
  const auto judge = [](std::string_view action) {
    return verdict(std::format(R"({{"action":"{}","clothing":"运动背心"}})", action));
  };
  SECTION("while its row is written") {
    JudgedTurn chat({judge("reply_image"), answers("fake/draw", "SUBJECT")}, config,
                    slow_write("INSERT", "engine.chat_images_events", "true"));
    auto in = chat.inputs();
    in.message.image = eros::server::routes::ImageReplyParams{};
    Texts frames;
    chat.check_cancelled_in_write(on_own_strand(pipeline::run_stream_with(
        chat.state(), std::move(in),
        [&frames](const pipeline::ProtocolFrame& frame) {
          frames.push_back(pipeline::to_json_text(frame));
        },
        &chat.dice)));
    CHECK(types(frames) == "reasoning ");
    CHECK(chat.text(std::string(kNothingKept)) == "0|0|0");
  }
  SECTION("while the composer is asked") {
    const std::string_view action = GENERATE("reply_image", "reply_text_image");
    CAPTURE(action);
    JudgedTurn chat({judge(action), answers_nothing("fake/draw", "stall")}, config);
    auto in = chat.inputs();
    in.message.image = eros::server::routes::ImageReplyParams{};
    chat.cancelled_while_asking("fake/draw", std::move(in));
    CHECK(chat.text(std::string(kNothingKept)) == "0|0|0");
  }
  SECTION("with the client, in the middle of her words") {
    JudgedTurn chat({judge("reply_text_image"), answers_nothing("fake/draw", "stall")}, config);
    auto in = chat.inputs();
    in.message.image = eros::server::routes::ImageReplyParams{};
    const Texts frames = chat.turn(std::move(in), "delta");
    CHECK(types(frames) == "reasoning meta delta ");
    CHECK(chat.text(std::string(kNothingKept)) == "0|0|0");
  }
}

TEST_CASE("judged_turn::an_accepted_date_opens", "[db]") {
  constexpr std::string_view kInvited =
      "UPDATE engine.chat_messages SET metadata = '{\"action\":{\"type\":\"date\","
      "\"duration\":\"short\",\"place\":\"海边\",\"content\":\"看海\"}}' WHERE id = "
      "'00000000-0000-0000-0000-0000000000e1';";
  const auto invited = [](JudgedTurn& chat) {
    auto in = chat.inputs();
    in.message.action = UserAction{
        .value =
            UserAction::Date{
                .duration = core::DateDuration::Short,
                .place = "海边",
                .content = "看海",
            },
    };
    return in;
  };
  const Value yes = verdict(R"({"action":"reply_text","action_response":"accept"})");
  SECTION("on the final frame") {
    JudgedTurn chat({yes}, std::string(kJudged), kInvited);
    const Value last = Value::parse(chat.turn(invited(chat)).back());
    CHECK(last["type"] == "final");
    const Value& activity = last["activity"];
    CHECK(activity["id"] == chat.text("SELECT id::text FROM engine.activities"));
    CHECK(activity["sub_session_id"] ==
          chat.text("SELECT sub_session_id::text FROM engine.activities"));
    CHECK(activity["status"] == "ongoing");
    CHECK(activity["duration"] == "short");
    CHECK(activity["place"] == "海边");
    CHECK(activity["content"] == "看海");
    CHECK_FALSE(activity.contains("effective_deltas_computed"));
    CHECK(chat.text("SELECT (ends_at - started_at)::text FROM engine.persona_events") ==
          "01:00:00");
    CHECK(chat.user_row() == "f|-|t|accept|-");
  }
  SECTION("not when she refuses") {
    JudgedTurn chat({verdict(R"({"action":"reply_text","action_response":"refuse"})")},
                    std::string(kJudged), kInvited);
    CHECK_FALSE(Value::parse(chat.turn(invited(chat)).back()).contains("activity"));
    CHECK(chat.text("SELECT count(*)::text FROM engine.activities") == "0");
    CHECK(chat.user_row() == "f|-|t|refuse|-");
  }
  // Derived: her answer is then stored as that of any other action.
  SECTION("not when it cannot be stored") {
    JudgedTurn chat({yes}, std::string(kJudged),
                    std::string(kInvited) +
                        "CREATE FUNCTION engine.no() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN "
                        "RAISE EXCEPTION 'no'; END $$; CREATE TRIGGER no BEFORE INSERT ON "
                        "engine.activities FOR EACH ROW EXECUTE FUNCTION engine.no();");
    CHECK_FALSE(Value::parse(chat.turn(invited(chat)).back()).contains("activity"));
    CHECK(chat.logged().contains("WARN eros_engine_cpp: stream: date open failed: "));
    CHECK(chat.user_row() == "f|-|t|accept|-");
  }
}

TEST_CASE("judged_turn::a_question_about_the_product", "[db]") {
  const Value judge = verdict(R"({"action":"product_qa"})");
  const std::string config = std::string(kJudged) + std::string(kProduct);
  constexpr std::string_view kMeta =
      R"({"type":"meta","message_id":"<ulid>","action_type":"product_qa"})";

  SECTION("answered") {
    JudgedTurn chat({judge, streams("fake/product", {{.text = "It is "}, {.text = "free."}})},
                    config,
                    "INSERT INTO engine.chat_messages (id, session_id, role, content, channel, "
                    "sent_at, user_message_id) VALUES ('00000000-0000-0000-0000-0000000000f1', "
                    "'00000000-0000-0000-0000-0000000000d1', 'user', 'who made you', 'product_qa', "
                    "now() - interval '2 minutes', NULL), ('00000000-0000-0000-0000-0000000000f2', "
                    "'00000000-0000-0000-0000-0000000000d1', 'assistant', 'people', 'product_qa', "
                    "now() - interval '1 minute', '00000000-0000-0000-0000-0000000000f1');");
    const std::string done = R"({"type":"done","message_id":"<ulid>","truncated":false,"usage":)"
                             R"({"completion_tokens":1,"prompt_tokens":1,"total_tokens":2},)"
                             R"("generation_id":"gen-fake/product"})";
    CHECK(joined(chat.turn()) ==
          joined({std::string(kThought), std::string(kMeta),
                  R"({"type":"delta","message_id":"<ulid>","content":"It is "})",
                  R"({"type":"delta","message_id":"<ulid>","content":"free."})", done,
                  std::string(kFinal)}));
    CHECK(chat.asked() == Texts{"fake/judge", "fake/product"});
    const auto [system, question] = chat.asked_of("fake/product");
    CHECK(system == "THE PRODUCT");
    CHECK(question.starts_with("[最近产品咨询]\n"));
    CHECK(question.contains("who made you"));
    CHECK(question.ends_with("\n\n[用户提问]\nhello"));
    CHECK(chat.user_row() == "f|-|t|-|product_qa");
    CHECK(chat.replies() == "people|f|product_qa|-;It is free.|f|product_qa|-");
    CHECK(chat.text("SELECT string_agg(task, ',' ORDER BY task) FROM engine.llm_generations") ==
          "chat_product_qa,pde_decision");
    chat.until(std::string(kDecision), "ok|product_qa|product_qa|gen-fake/judge|0");
  }
  SECTION("the next model answers for one that says nothing") {
    JudgedTurn chat(
        {
            judge,
            streams("fake/product", {{.text = ""}}),
            streams("fake/product2", {{.text = "Free, but", .finish = "length"}}),
        },
        config);
    const Texts frames = chat.turn();
    CHECK(types(frames) == "reasoning meta delta done final ");
    CHECK(frames[3].contains(R"("truncated":true)"));
    CHECK(chat.replies() == "Free, but|t|product_qa|-");
    CHECK(chat.text("SELECT count(*)::text FROM engine.llm_generations WHERE task = "
                    "'chat_product_qa'") == "2");
  }
  SECTION("a stored phrase stands in") {
    JudgedTurn chat({judge, fails("fake/product", 503), fails("fake/product2", 503)}, config,
                    "UPDATE engine.error_handling_config SET payload = '[\"等我一下\"]';");
    const Texts frames = chat.turn();
    CHECK(types(frames) == "reasoning meta delta done final ");
    CHECK(frames[2].contains("等我一下"));
    const Value last = Value::parse(frames.back());
    CHECK(last["llm_attempts"].size() == 2);
    CHECK(last["gateway_errors"] ==
          Value::parse(R"([{"task":"chat_product_qa","kind":"chain_exhausted",
                            "message":"all 2 candidates failed"}])"));
    CHECK(chat.replies() == "等我一下|f|product_qa|-");
  }
  SECTION("nothing to say") {
    JudgedTurn chat({judge, fails("fake/product", 503), fails("fake/product2", 503)}, config,
                    "DELETE FROM engine.error_handling_config;");
    const Texts frames = chat.turn();
    CHECK(types(frames) == "reasoning meta error ");
    const Value error = Value::parse(frames.back());
    CHECK(error["message"] == "product_qa generation failed on all candidates");
    CHECK(error["user_message"] == "服务暂时不可用，请稍后再试");
    CHECK(chat.replies().empty());
    CHECK(chat.user_row() == "f|-|t|-|product_qa");
  }
}

TEST_CASE("judged_turn::the_first_tone_that_wins") {
  using pipeline::decide_tone;
  using pipeline::ToneChances;
  const pipeline::ToneRolls low{};
  const pipeline::ToneRolls high{0.9, 0.9, 0.9, 0.9, 0.9};
  CHECK(decide_tone({}, low) == std::nullopt);
  const ToneChances all{
      .mean = 0.5,
      .drowsy = 0.5,
      .erotic = 0.5,
      .emotional = 0.5,
      .focused = 0.5,
  };
  CHECK(decide_tone(all, low) == Tone::Mean);
  CHECK(decide_tone(all, {0.9, 0, 0, 0, 0}) == Tone::Drowsy);
  CHECK(decide_tone(all, {0.9, 0.9, 0, 0, 0}) == Tone::Erotic);
  CHECK(decide_tone(all, {0.9, 0.9, 0.9, 0, 0}) == Tone::Emotional);
  CHECK(decide_tone(all, {0.9, 0.9, 0.9, 0.9, 0}) == Tone::Focused);
  CHECK(decide_tone(all, high) == Tone::Default);
  CHECK(decide_tone({.listed_emotional = true}, high) == Tone::Emotional);
  // A chance of nought never wins, but it was rolled for.
  CHECK(decide_tone({.focused = 0.0}, low) == Tone::Default);
}

TEST_CASE("judged_turn::the_tone_picks_the_prompt_and_is_stored", "[db]") {
  const Value judge = verdict(R"({"action":"reply_text"})");
  SECTION("a roll that wins") {
    JudgedTurn chat({judge}, toned("emotional = 1.0"));
    chat.turn();
    CHECK(chat.replies() == "echo: hello|f|-|emotional");
    // An emotional turn rolls no nudges.
    CHECK(chat.dice.drawn == "fff"
                             "fffff"
                             "bb");
  }
  SECTION("a listed action") {
    JudgedTurn chat({judge}, toned("emotional = 0.000001"));
    auto in = chat.inputs();
    in.message.action = UserAction{UserAction::Threaten{}};
    chat.turn(std::move(in));
    CHECK(chat.replies() == "echo: hello|f|-|emotional");
  }
  SECTION("off") {
    JudgedTurn chat({judge}, toned("emotional = 0.0"));
    chat.turn();
    CHECK(chat.replies() == "echo: hello|f|-|-");
  }
}

// Each tone at a certainty, over what the turn read: the pair, what she is in the middle of (her
// foreground) and what goes on behind it (her background).
TEST_CASE("judged_turn::a_tone_needs_its_moment", "[db]") {
  const auto tone_of = [](std::string_view tones, const std::string& sql,
                          core::AffinityScope scope = core::AffinityScope::full()) {
    JudgedTurn chat({verdict(R"({"action":"reply_text"})")}, toned(tones), sql);
    auto in = chat.inputs();
    in.message.affinity_scope = scope;
    chat.turn(std::move(in));
    return chat.replies();
  };
  const std::string trip = event_of("business_trip", 3);
  const std::string reading = event_of("reading", 1);
  const std::string plain = "echo: hello|f|-|-";
  SECTION("mean, in a cold war") {
    CHECK(tone_of("mean = 1.0", pair_at(0.5, true)) == "echo: hello|f|-|mean");
    CHECK(tone_of("mean = 1.0", pair_at(0.5, false)) == plain);
  }
  SECTION("drowsy, just awake and with nothing under way") {
    const std::string slept = event_of("asleep_together", -1);
    CHECK(tone_of("drowsy = 1.0", slept + trip) == "echo: hello|f|-|drowsy");
    CHECK(tone_of("drowsy = 1.0", slept + reading) == plain);
    CHECK(tone_of("drowsy = 1.0", trip) == plain);
  }
  SECTION("erotic, between two who are close") {
    const std::string addict = card(R"({"sex_addict":true})");
    const std::string close = pair_at(0.5, false);
    const std::string both = addict + close;
    CHECK(tone_of("erotic = 1.0", both + trip) == "echo: hello|f|-|erotic");
    CHECK(tone_of("erotic = 1.0", both + reading) == plain);
    CHECK(tone_of("erotic = 1.0", addict + pair_at(0.5, true)) == plain);
    CHECK(tone_of("erotic = 1.0", addict + pair_at(0.3, false)) == plain);
    CHECK(tone_of("erotic = 1.0", close) == plain);
    CHECK(tone_of("erotic = 1.0", both, core::AffinityScope::bond()) == plain);
  }
  SECTION("focused, at work") {
    CHECK(tone_of("focused = 1.0", trip) == "echo: hello|f|-|focused");
    CHECK(tone_of("focused = 1.0", event_of("temp_work", 1)) == "echo: hello|f|-|focused");
    CHECK(tone_of("focused = 1.0", trip + reading) == plain);
  }
}

TEST_CASE("judged_turn::the_scene_director", "[db]") {
  const Value judge = verdict(R"({"action":"reply_text"})");
  const std::string config = std::string(kJudged) + std::string(kDirector);
  SECTION("places her") {
    JudgedTurn chat({judge, answers("fake/director", R"({"now":"在河边散步"})")}, config);
    chat.turn();
    CHECK(chat.asked_of("fake/primary").first.contains("在河边散步"));
    chat.until("SELECT COALESCE(max(concat_ws('|', role, status, scene)), '') FROM "
               "engine.chat_scene_events",
               "director|ok|在河边散步");
    chat.until("SELECT COALESCE(max(place), '') FROM engine.chat_scene_state", "在河边散步");
  }
  SECTION("its failures come after the judge's") {
    JudgedTurn chat({fails("fake/judge", 503), fails("fake/director", 503)}, config);
    const Value last = Value::parse(chat.turn().back());
    REQUIRE(last["llm_attempts"].size() == 2);
    CHECK(last["llm_attempts"][0]["task"] == "pde_decision");
    CHECK(last["llm_attempts"][1]["task"] == "pde_scene");
  }
  SECTION("is given up by a silence") {
    JudgedTurn chat({verdict(R"({"action":"ghost"})"), answers_nothing("fake/director", "stall")},
                    config, kEarlier);
    CHECK(types(chat.turn()) == "reasoning meta done final ");
    CHECK(chat.text("SELECT count(*)::text FROM engine.chat_scene_events") == "0");
  }
}

// Each read of the turn that fails is logged and counts as nothing found.
TEST_CASE("judged_turn::a_failed_read_does_not_stop_the_turn", "[db]") {
  JudgedTurn chat(
      {verdict(R"({"action":"reply_text"})"), answers("fake/director", R"({"now":"在河边散步"})")},
      std::string(kJudged) + std::string(kDirector));
  auto in = chat.inputs();
  chat.run(eros::store::testing::run_script(
      chat.pool(), "ALTER TABLE engine.persona_events RENAME COLUMN kind TO kind_was; DROP TABLE "
                   "engine.chat_scene_state; DROP TABLE engine.companion_decision_events;"));
  const Texts frames = chat.turn(std::move(in));
  CHECK(types(frames) == "reasoning meta delta delta done final ");
  const std::string logged = chat.logged();
  CAPTURE(logged);
  for (const std::string_view read :
       {"event read", "offline read", "separation read", "scare read"}) {
    CAPTURE(read);
    CHECK(logged.contains(std::format("WARN eros_engine_cpp: stream: {} failed: ", read)));
  }
  CHECK(logged.contains("pde: decision-event audit write failed: "));
  CHECK(chat.replies() == "echo: hello|f|-|-");
}

// The generation's time can run out at any await of the turn.
TEST_CASE("judged_turn::a_turn_out_of_time", "[db]") {
  const Value judge = verdict(R"({"action":"reply_text","action_response":"accept"})");
  constexpr std::string_view kScanned = "SELECT count(*)::text FROM engine.relationship_scan_state";
  SECTION("in none of its writes") {
    JudgedTurn chat({judge}, std::string(kJudged), kActed);
    auto in = chat.inputs();
    in.message.action = UserAction{UserAction::Kiss{}};
    chat.turn(std::move(in));
    CHECK(chat.user_row() == "f|-|t|accept|-");
    chat.until(std::string(kScanned), "1");
  }
  SECTION("while her answer to the action is stored") {
    JudgedTurn chat({judge}, std::string(kJudged),
                    std::string(kActed) +
                        slow_write("UPDATE", "engine.chat_messages",
                                   "NEW.metadata->'action'->>'response' IS NOT NULL"));
    auto in = chat.inputs();
    in.message.action = UserAction{UserAction::Kiss{}};
    const Texts frames = chat.cancelled_in_write(std::move(in));
    CHECK(types(frames).ends_with("done final "));
    CHECK(chat.user_row() == "f|-|t|-|-");
    // What the post-processing would do first.
    chat.io().restart();
    chat.io().run_for(std::chrono::milliseconds(300));
    CHECK(chat.text(std::string(kScanned)) == "0");
    CHECK(chat.logged().empty());
  }
  SECTION("while its session is read") {
    JudgedTurn chat({judge}, std::string(kJudged),
                    "ALTER TABLE engine.activities RENAME TO activities_kept; CREATE FUNCTION "
                    "engine.read_slowly() RETURNS SETOF engine.activities_kept LANGUAGE plpgsql AS "
                    "$$ BEGIN PERFORM pg_sleep(5); RETURN; END $$; CREATE VIEW engine.activities "
                    "AS SELECT * FROM engine.read_slowly();");
    CHECK(chat.cancelled_in_write(chat.inputs()).empty());
  }
  SECTION("while its affinity row is made") {
    JudgedTurn chat({judge}, std::string(kJudged),
                    slow_write("INSERT", "engine.companion_affinity", "true"));
    CHECK(chat.cancelled_in_write(chat.inputs()).empty());
  }
}

TEST_CASE("judged_turn::a_client_that_leaves", "[db]") {
  const Value judge = verdict(R"({"action":"reply_text","action_response":"accept"})");
  SECTION("while the judge thinks") {
    JudgedTurn chat({judge}, std::string(kJudged));
    CHECK(types(chat.turn(chat.inputs(), "reasoning")) == "reasoning ");
    // The receipt is a task of its own; a judge cut short leaves no audit.
    chat.until("SELECT (read_at IS NOT NULL)::text FROM engine.chat_messages", "true");
    CHECK(chat.text(std::string(kDecision)).empty());
    CHECK(chat.asked() == Texts{"fake/judge"});
  }
  SECTION("while the judge is asked") {
    JudgedTurn chat({answers_nothing("fake/judge", "stall")}, std::string(kJudged));
    chat.cancelled_while_asking("fake/judge");
    chat.until("SELECT (read_at IS NOT NULL)::text FROM engine.chat_messages", "true");
    CHECK(chat.logged().empty());
  }
  SECTION("while the director is asked") {
    JudgedTurn chat({judge, answers_nothing("fake/director", "stall")},
                    std::string(kJudged) + std::string(kDirector), kActed);
    auto in = chat.inputs();
    in.message.action = UserAction{UserAction::Kiss{}};
    const Texts frames = chat.turn(std::move(in), "action_response");
    CHECK(types(frames) == "reasoning action_response ");
    // The decision is recorded all the same; the director leaves no row.
    chat.until(std::string(kDecision), "ok|reply_text|reply_text|gen-fake/judge|0");
    CHECK(chat.text("SELECT count(*)::text FROM engine.chat_scene_events") == "0");
    CHECK(chat.user_row() == "f|-|t|-|-");
  }
  SECTION("while she answers") {
    JudgedTurn chat({judge, answers("fake/director", R"({"now":"在河边散步"})")},
                    std::string(kJudged) + std::string(kDirector), kActed);
    auto in = chat.inputs();
    in.message.action = UserAction{UserAction::Kiss{}};
    const Texts frames = chat.turn(std::move(in), "delta");
    CHECK(types(frames) == "reasoning action_response meta delta ");
    chat.until(std::string(kDecision), "ok|reply_text|reply_text|gen-fake/judge|0");
    chat.until("SELECT COALESCE(max(concat_ws('|', role, status)), '') FROM "
               "engine.chat_scene_events",
               "director|ok");
    // Her answer to the action is stored only by a turn that reaches its end.
    CHECK(chat.user_row() == "f|-|t|-|-");
  }
}
