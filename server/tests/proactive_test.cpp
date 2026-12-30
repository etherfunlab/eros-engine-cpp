// SPDX-License-Identifier: MIT
// A message she starts, whole and streamed: what is asked, what is stored and what is sent. The
// expectations of the streamed one are those of the `stream_tests` of upstream's
// `pipeline/proactive.rs`; what comes from its code alone is marked "Derived".
#include "pipeline/proactive.hpp"

#include "error.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/turn.hpp"
#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"
#include "routes/companion_stream.hpp"
#include "support/filter_turn.hpp"
#include "support/repo_test.hpp"
#include "support/side_call.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
namespace proactive = eros::server::pipeline::proactive;
using core::AffinityScope;
using core::Duration;
using core::EventKind;
using core::Uuid;
using core::Value;
using eros::server::AppError;
using eros::server::testing::answers;
using eros::server::testing::event_chunk;
using eros::server::testing::fails;
using eros::server::testing::kSideInstance;
using eros::server::testing::kSideSession;
using eros::server::testing::Piece;
using eros::server::testing::rule_for;
using eros::server::testing::SideCall;
using eros::server::testing::streams;
using eros::store::repo::chat::ChatMessage;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using pipeline::ProtocolFrame;
using proactive::Greeting;
using proactive::LifeChoiceCue;
using proactive::LifeChoiceKind;
using proactive::Occasion;
using Text = std::optional<std::string>;
using Frames = std::vector<Value>;

constexpr std::string_view kPrimary = "fake/primary";
constexpr std::string_view kBackup = "fake/backup";
constexpr std::string_view kTwoModels = R"(
[tasks.chat_companion]
model = "fake/primary"
fallback = ["fake/backup"]
)";
// A rule that is judged on the whole reply holds the primary's text back to the end of its stream.
constexpr std::string_view kHeldToTheEnd = R"(
[tasks.chat_companion]
model = "fake/primary"
fallback = ["fake/backup"]
[[tasks.chat_companion.output_regex]]
models = ["fake/primary"]
pattern = '^\s*\[[^\]]*\]\s*$'
)";
constexpr std::string_view kDressed = R"(
[tasks.chat_companion]
model = "fake/primary"
[tasks.chat_image_prompt_compose]
model = "fake/composer"
filter_prompt = "COMPOSE"
[tasks.pde_wardrobe]
model = "fake/steward"
filter_prompt = "DRESS"
)";
constexpr std::string_view kSecretary = R"(
[tasks.scene_extraction]
model = "fake/secretary"
filter_prompt = "NOTE"
)";
constexpr std::string_view kDirector = R"(
[tasks.pde_scene]
model = "fake/director"
filter_prompt = "PLACE"
)";
constexpr std::string_view kComposed = R"({"prompt":"she smiles at the camera","caption":"自拍"})";

// Draws `raw` each time, and keeps which draws were made.
class Dice final : public eros::server::Rng {
public:
  std::uint32_t next_u32() override {
    drawn += 'b';
    return static_cast<std::uint32_t>(raw);
  }
  std::uint64_t next_u64() override {
    drawn += 'f';
    return raw;
  }

  std::uint64_t raw = 0;
  std::string drawn;
};

Occasion event_of(EventKind kind, Text outfit = std::nullopt, bool picture = false) {
  return Occasion::Event{
      .event_key = "k1",
      .kind = kind,
      .lasts = Duration::minutes(30),
      .image = picture ? std::optional{eros::server::routes::ImageReplyParams{}} : std::nullopt,
      .outfit = std::move(outfit),
  };
}

Value streamed(std::string_view model, const std::vector<std::string>& texts) {
  std::vector<Piece> pieces;
  pieces.reserve(texts.size());
  for (const std::string& text : texts) {
    pieces.push_back({.text = text});
  }
  return streams(model, pieces);
}

// `model` streams `text` and then an error.
Value breaks_off(std::string_view model, const std::string& text) {
  Value said;
  said["choices"] = Value::array();
  said["choices"].push_back(Value{{"delta", {{"content", text}}}});
  Value respond;
  respond["chunks"] = Value::array();
  respond["chunks"].push_back(event_chunk(said.dump()));
  respond["chunks"].push_back(event_chunk(R"({"choices":[{"delta":{},"finish_reason":"error"}],)"
                                          R"("error":{"code":502,"message":"upstream died"}})"));
  respond["chunks"].push_back(event_chunk("[DONE]"));
  return rule_for(model, std::move(respond));
}

// The system messages of the first request to `model`, and its last message.
struct Asked {
  std::string system;
  std::string last;
};

// A session with no message, and the models she speaks through.
class Speaker : public SideCall {
public:
  explicit Speaker(const std::vector<Value>& rules, std::string_view tasks = kTwoModels,
                   std::string sql = "")
      : SideCall(rules, tasks, std::move(sql)) {}

  // A `just_opened`, its request an hour ago.
  Greeting greeting(Occasion occasion = Occasion::JustOpened{.open_key = "k1"},
                    std::string_view art = "{}") {
    const core::Timestamp now = core::utc_now();
    return {
        .session_id = id(kSideSession),
        .user_id = id("00000000-0000-0000-0000-0000000000c1"),
        .instance_id = id(kSideInstance),
        .persona = persona(art),
        .now = {.now = now},
        .occasion = std::move(occasion),
        .recall_query = "",
        .since = now - Duration::hours(1),
    };
  }

  Frames stream(Greeting greeting, std::optional<bool> fixed_retryable = std::nullopt) {
    Frames out;
    run(proactive::greet_stream(
        state(), std::move(greeting), fixed_retryable,
        [&out](const ProtocolFrame& frame) { out.push_back(Value::parse(to_json_text(frame))); },
        &dice));
    return out;
  }

  std::expected<std::optional<ChatMessage>, AppError> say(Greeting greeting) {
    return run(proactive::greet(state(), std::move(greeting), &dice));
  }

  // The messages she started: id and content.
  std::string rows() {
    return text("SELECT COALESCE(string_agg(concat_ws('|', id, content), E'\\n' ORDER BY sent_at), "
                "'') FROM engine.chat_messages WHERE assistant_action_type = 'proactive'");
  }
  Value metadata() {
    return Value::parse(text("SELECT metadata::text FROM engine.chat_messages WHERE "
                             "assistant_action_type = 'proactive' ORDER BY sent_at DESC LIMIT 1"));
  }

  [[nodiscard]] std::size_t calls_to(std::string_view model) const {
    const auto all = requests();
    return static_cast<std::size_t>(std::ranges::count_if(
        all, [&](const Value& request) { return request["body"]["model"] == model; }));
  }
  [[nodiscard]] Asked asked_of(std::string_view model) const {
    for (const Value& request : requests()) {
      if (request["body"]["model"] != model) {
        continue;
      }
      const Value& messages = request["body"]["messages"];
      Asked out;
      for (const Value& message : messages) {
        if (message["role"] == "system") {
          out.system += message["content"].get<std::string>() + "\n";
        }
      }
      out.last = messages.back()["content"].get<std::string>();
      return out;
    }
    FAIL("no request to " << model);
    return {};
  }

  void wears(std::string_view outfit) {
    sql(std::format("INSERT INTO engine.chat_scene_state (instance_id, outfit, outfit_source, "
                    "outfit_wear, outfit_at, outfit_turn_at) VALUES ('{}', '{}', 'engine', 'maid', "
                    "now() - interval '5 minutes', now() - interval '5 minutes');",
                    kSideInstance, outfit));
  }
  void was_at(std::string_view place, int minutes_ago) {
    sql(std::format("INSERT INTO engine.chat_scene_state (instance_id, place, place_at, "
                    "place_turn_at) VALUES ('{0}', '{1}', now() - interval '{2} minutes', now() - "
                    "interval '{2} minutes');",
                    kSideInstance, place, minutes_ago));
  }

  Dice dice;
};

std::string types(const Frames& frames) {
  std::string out;
  for (const Value& frame : frames) {
    out += frame["type"].get<std::string>() + " ";
  }
  return out;
}

std::string deltas(const Frames& frames) {
  std::string out;
  for (const Value& frame : frames) {
    if (frame["type"] == "delta") {
      out += frame["content"].get<std::string>();
    }
  }
  return out;
}

// The one line `greet` and `greet_stream` end with for this session.
std::string fields(std::string_view occasion) {
  return std::format("session_id={} occasion=\"{}\"\n", kSideSession, occasion);
}

} // namespace

TEST_CASE("proactive::a_stream_stores_its_message_under_the_id_of_meta", "[db]") {
  Speaker her({streamed(kPrimary, {"你来", "啦", "～"})});
  auto greeting = her.greeting();
  const Uuid message = pipeline::new_ulid();
  greeting.message_id = message;
  greeting.tier = "plus";
  const Frames frames = her.stream(std::move(greeting));
  CHECK(types(frames) == "meta delta delta delta done final ");
  const std::string meta_id = pipeline::ulid_string(message);
  CHECK(frames.at(0) ==
        Value{{"type", "meta"}, {"message_id", meta_id}, {"action_type", "proactive"}});
  CHECK(her.rows() == message.to_string() + "|你来啦～");
  CHECK(deltas(frames) == "你来啦～");
  const Value& done = frames.at(4);
  CHECK(done["message_id"] == meta_id);
  CHECK(done["occasion"] == "just_opened");
  CHECK(done["truncated"] == false);
  CHECK(done["sent_at"].is_string());
  CHECK(done["generation_id"] == "gen-fake/primary");
  CHECK(done["usage"]["total_tokens"] == 2);
  CHECK(frames.at(5)["retries_chat"] == 0);
  CHECK(frames.at(5)["tier"] == "plus");
  // The cue is the request's last message and is stored nowhere. Nothing was rolled for.
  CHECK(her.asked_of(kPrimary).last == proactive::OPEN_CUE);
  CHECK(her.text("SELECT count(*)::text FROM engine.chat_messages") == "1");
  CHECK(her.dice.drawn.empty());
  // Derived: the row's metadata, and no user row beside it.
  CHECK(her.metadata() ==
        Value{{"proactive", "just_opened"},
              {"open_key", "k1"},
              {"prompt_traits", Value::array()},
              {"tier", "plus"},
              {"memory_scope", core::Value(core::Json(core::MemoryScope_default()))},
              {"affinity_scope", core::Value(core::Json(AffinityScope::bond()))}});
}

TEST_CASE("proactive::a_stream_makes_an_id_of_its_own", "[db]") {
  Speaker her({streamed(kPrimary, {"你来啦"})});
  const Frames frames = her.stream(her.greeting());
  const std::string stored = her.text("SELECT id::text FROM engine.chat_messages");
  CHECK(frames.at(0)["message_id"] == pipeline::ulid_string(id(stored)));
}

TEST_CASE("proactive::white_space_waits_for_her_first_word", "[db]") {
  Speaker her({streamed(kPrimary, {"\n", "hi"})});
  const Frames frames = her.stream(her.greeting());
  CHECK(types(frames) == "meta delta done final ");
  CHECK(deltas(frames) == "\nhi");
}

TEST_CASE("proactive::a_blank_stream_is_a_final_alone", "[db]") {
  Speaker her({streamed(kPrimary, {" ", "\n"}), streamed(kBackup, {"no"})});
  CHECK(types(her.stream(her.greeting())) == "final ");
  CHECK(her.rows().empty());
  CHECK(her.requests().size() == 1);
  CHECK(her.logged().contains("WARN eros_engine_cpp: proactive stream: blank reply, nothing "
                              "written " +
                              fields("just_opened")));
}

TEST_CASE("proactive::a_stream_falls_back_before_her_first_word", "[db]") {
  Speaker her({fails(kPrimary, 500), streamed(kBackup, {"在呢"})},
              std::string(kTwoModels) + "model_name_display_override = true\n");
  const Frames frames = her.stream(her.greeting());
  CHECK(types(frames) == "meta delta done final ");
  // Derived: named when the deployment shows its models.
  CHECK(frames.at(0)["model"] == "fake/backup");
  const Value& last = frames.back();
  CHECK(last["retries_chat"] == 1);
  CHECK(last["llm_attempts"].size() == 1);
  CHECK_FALSE(her.rows().empty());
  CHECK(her.logged().contains("proactive stream: upstream open err: "));
  // Derived: the row keeps what failed before it.
  CHECK(her.text("SELECT jsonb_array_length(llm_attempts)::text FROM engine.chat_messages") == "1");
}

TEST_CASE("proactive::white_space_of_a_model_given_up_on_is_dropped", "[db]") {
  Speaker her({breaks_off(kPrimary, " "), streamed(kBackup, {"在呢"})});
  const Frames frames = her.stream(her.greeting());
  CHECK(types(frames) == "meta delta done final ");
  CHECK(deltas(frames) == "在呢");
  CHECK(her.rows().ends_with("|在呢"));
  CHECK(frames.back()["retries_chat"] == 1);
}

// Undecoded byte-level BPE is a failed model, with no failure of the provider's to report.
TEST_CASE("proactive::a_garbled_stream", "[db]") {
  const std::vector<std::string> garbled{"Hey,Ġare", "ĠyouĠthere?"};
  const std::string logged =
      "ERROR eros_engine_cpp: proactive stream: byte-BPE garbled completion model=";
  SECTION("before her first word") {
    Speaker her({streamed(kPrimary, garbled), streamed(kBackup, {"在呢"})}, kHeldToTheEnd);
    const Frames frames = her.stream(her.greeting());
    CHECK(types(frames) == "meta delta done final ");
    CHECK(deltas(frames) == "在呢");
    CHECK(her.rows().ends_with("|在呢"));
    CHECK(frames.back()["retries_chat"] == 1);
    CHECK_FALSE(frames.back().contains("llm_attempts"));
    CHECK(her.logged().contains(logged + "fake/primary"));
  }
  SECTION("after it") {
    // What the model before it failed with is not this one's.
    Speaker her({fails(kPrimary, 429), streamed(kBackup, garbled)});
    const Frames frames = her.stream(her.greeting());
    CHECK(types(frames) == "meta delta delta error ");
    CHECK(frames.back()["code"] == "upstream_unavailable");
    CHECK(frames.back()["retryable"] == true);
    CHECK(frames.back()["message"] == "generation failed mid-reply");
    CHECK_FALSE(frames.back().contains("upstream_status"));
    CHECK(her.rows().empty());
    CHECK(her.logged().contains(logged + "fake/backup"));
  }
}

TEST_CASE("proactive::a_stream_that_breaks_off_stores_nothing", "[db]") {
  Speaker her({breaks_off(kPrimary, "我刚"), streamed(kBackup, {"不该用到"})});
  const Frames frames = her.stream(her.greeting());
  CHECK(types(frames) == "meta delta error ");
  CHECK(frames.back()["message"] == "generation failed mid-reply");
  CHECK(her.rows().empty());
  CHECK(her.requests().size() == 1);
}

TEST_CASE("proactive::a_stream_no_model_serves", "[db]") {
  Speaker her({fails(kPrimary, 500), fails(kBackup, 503)});
  const Frames frames = her.stream(her.greeting());
  CHECK(types(frames) == "error ");
  CHECK(frames.at(0)["code"] == "upstream_unavailable");
  CHECK(frames.at(0)["upstream_status"] == 503);
  CHECK(frames.at(0)["retryable"] == true);
  CHECK(frames.at(0)["message"] == "all models failed");
  CHECK(her.rows().empty());
  CHECK(her.logged().contains("WARN eros_engine_cpp: proactive stream: companion chain exhausted " +
                              fields("just_opened")));
  // A caller whose request cannot be made again.
  const Frames pinned = her.stream(her.greeting(), false);
  CHECK(types(pinned) == "error ");
  CHECK(pinned.at(0)["retryable"] == false);
}

TEST_CASE("proactive::a_stream_yields_to_a_newer_message", "[db]") {
  Speaker her({streamed(kPrimary, {"你来啦"})});
  her.sql(std::format("INSERT INTO engine.chat_messages (session_id, role, content, sent_at) "
                      "VALUES ('{}', 'user', '在吗', now() - interval '59 minutes');",
                      kSideSession));
  const Frames frames = her.stream(her.greeting(), true);
  CHECK(types(frames) == "meta delta error ");
  CHECK(frames.back() == Value{{"type", "error"},
                               {"code", "superseded"},
                               {"retryable", false},
                               {"message", "a newer message landed first"},
                               {"user_message", "已有更新的消息"}});
  CHECK(her.rows().empty());
}

// Derived: what fails inside the engine is an `internal` with the caller's `retryable`.
TEST_CASE("proactive::a_stream_that_cannot_store_ends_in_an_error", "[db]") {
  Speaker her({streamed(kPrimary, {"你来啦"})});
  auto greeting = her.greeting();
  const auto again = greeting;
  her.sql("ALTER TABLE engine.chat_messages RENAME COLUMN llm_attempts TO gone;");
  const Frames frames = her.stream(std::move(greeting));
  CHECK(types(frames) == "meta delta error ");
  CHECK(frames.back()["code"] == "internal");
  CHECK(frames.back()["retryable"] == false);
  CHECK(frames.back()["message"] == "internal error");
  CHECK(her.logged().contains("WARN eros_engine_cpp: proactive stream: store failed: "));

  her.sql("ALTER TABLE engine.persona_events RENAME COLUMN kind TO gone;");
  const Frames unprepared = her.stream(again);
  CHECK(types(unprepared) == "error ");
  CHECK(her.logged().contains("WARN eros_engine_cpp: proactive stream: prepare failed: "));
}

TEST_CASE("proactive::text_held_to_the_end_still_goes_out", "[db]") {
  Speaker her({streamed(kPrimary, {"想", "你了"})}, kHeldToTheEnd);
  const Frames frames = her.stream(her.greeting());
  CHECK(types(frames) == "meta delta done final ");
  CHECK(deltas(frames) == "想你了");
  CHECK(her.rows().ends_with("|想你了"));
}

TEST_CASE("proactive::the_steward_dresses_an_event_picture", "[db]") {
  struct Case {
    EventKind kind{};
    Text outfit;
    std::size_t steward_calls = 0;
  };
  for (const Case& c : {
           Case{.kind = EventKind::TakingSelfie, .outfit = {}, .steward_calls = 1},
           Case{.kind = EventKind::TakingSelfie, .outfit = "红色旗袍"},
           Case{.kind = EventKind::Strip, .outfit = {}},
       }) {
    CAPTURE(static_cast<int>(c.kind), c.outfit.value_or("-"));
    Speaker her(
        {
            streamed(kPrimary, {"刚拍的，好看吗"}),
            answers("fake/composer", kComposed),
            answers("fake/steward", "米色开衫"),
        },
        kDressed);
    const Frames frames = her.stream(her.greeting(event_of(c.kind, c.outfit, true)));
    CHECK(types(frames) == "meta delta done image_request final ");
    CHECK(her.calls_to("fake/steward") == c.steward_calls);
    // The one coin of a picture.
    CHECK(her.dice.drawn == "b");
    const Value metadata = her.metadata();
    CHECK(metadata.contains("image"));
    CHECK(metadata.contains("outfit") == c.outfit.has_value());
    if (c.steward_calls == 0) {
      continue;
    }
    const std::string payload = her.asked_of("fake/composer").last;
    CAPTURE(payload);
    CHECK(payload.contains("[此刻穿着]\n米色开衫\n"));
    // The picture writes her outfit, which a turn a minute later carries.
    CHECK(her.text("SELECT outfit_source FROM engine.chat_scene_state") == "steward");
    const auto before = her.run(pipeline::scene::before(
        her.state(), id(kSideInstance), std::nullopt, core::utc_now() + Duration::minutes(1)));
    pipeline::turn::TurnFacts facts;
    facts.before = before;
    CHECK(facts.carried_outfit(true) == Text("米色开衫"));
  }
}

// Her outfit is as it is for a pair that is not compatible, and half undressed for one that is.
TEST_CASE("proactive::an_fkk_jog_half_undresses_what_she_wears", "[db]") {
  const std::string half = eros::server::prompt::half_undressed("女仆装");
  for (const bool compatible : {true, false}) {
    CAPTURE(compatible);
    Speaker her({streamed(kPrimary, {"呼"})}, kTwoModels,
                std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, "
                            "metadata, sent_at) VALUES ('00000000-0000-0000-0000-0000000000e1', "
                            "'{0}', 'user', '', '{{\"action\": {{\"type\": \"jog_together\", "
                            "\"fkk\": true, \"response\": \"accept\"}}}}', now() - interval '10 "
                            "minutes'); INSERT INTO engine.persona_events (instance_id, "
                            "session_id, event_key, kind, started_at, ends_at, message_id) VALUES "
                            "('{1}', '{0}', 'k', 'jogging_together', now() - interval '10 "
                            "minutes', now() + interval '50 minutes', "
                            "'00000000-0000-0000-0000-0000000000e1');",
                            kSideSession, kSideInstance));
    her.wears("女仆装");
    auto greeting = her.greeting();
    greeting.affinity_scope = compatible ? AffinityScope::full() : AffinityScope::bond();
    her.stream(std::move(greeting));
    const std::string system = her.asked_of(kPrimary).system;
    CAPTURE(system);
    CHECK(system.contains("- 此刻的穿着：" + (compatible ? half : "女仆装")));
    CHECK(system.contains(half) == compatible);
  }
}

TEST_CASE("proactive::changing_or_at_her_makeup_she_is_half_dressed", "[db]") {
  const std::string half = eros::server::prompt::half_undressed("女仆装");
  struct Case {
    std::string kind;
    bool compatible = false;
    std::string art = "{}";
    bool undone = true;
  };
  const std::string prim = R"({"decorum":"love"})";
  for (const Case& c : {
           Case{.kind = "changing_clothes", .compatible = true},
           Case{.kind = "changing_clothes"},
           Case{.kind = "changing_clothes", .art = prim},
           Case{.kind = "doing_makeup"},
           Case{.kind = "doing_makeup", .art = prim, .undone = false},
       }) {
    CAPTURE(c.kind, c.compatible, c.art);
    Speaker her({streamed(kPrimary, {"等一下"})}, kTwoModels,
                std::format("INSERT INTO engine.persona_events (instance_id, session_id, "
                            "event_key, kind, started_at, ends_at) VALUES ('{}', '{}', 'k', '{}', "
                            "now() - interval '10 minutes', now() + interval '20 minutes');",
                            kSideInstance, kSideSession, c.kind));
    her.wears("女仆装");
    auto greeting = her.greeting(Occasion::JustOpened{.open_key = "k1"}, c.art);
    greeting.affinity_scope = c.compatible ? AffinityScope::full() : AffinityScope::bond();
    her.stream(std::move(greeting));
    const std::string system = her.asked_of(kPrimary).system;
    CAPTURE(system);
    CHECK(system.contains("- 此刻的穿着：" + (c.undone ? half : "女仆装")));
    CHECK(system.contains(half) == c.undone);
  }
}

// While the director is on, her message carries the stored place, and asks neither the director
// nor the secretary.
TEST_CASE("proactive::an_event_message_carries_the_stored_place", "[db]") {
  struct Case {
    bool director = true;
    int minutes = 10;
    bool carried = false;
  };
  for (const Case& c : {Case{.carried = true}, Case{.minutes = 46}, Case{.director = false}}) {
    CAPTURE(c.director, c.minutes);
    Speaker her(
        {
            streamed(kPrimary, {"刚拍的，好看吗"}),
            answers("fake/director", "在公司加班"),
            answers("fake/secretary", "在公司加班"),
        },
        std::string(kTwoModels) + (c.director ? std::string(kDirector) : "") +
            std::string(kSecretary));
    her.was_at("在公司加班", c.minutes);
    CHECK(types(her.stream(her.greeting(event_of(EventKind::TakingSelfie)))) ==
          "meta delta done final ");
    const std::string system = her.asked_of(kPrimary).system;
    CAPTURE(system);
    CHECK(system.contains("- 刚才所在：在公司加班") == c.carried);
    CHECK(system.contains("刚才所在") == c.carried);
    CHECK_FALSE(system.contains("此刻所在"));
    CHECK(her.calls_to("fake/director") + her.calls_to("fake/secretary") == 0);
  }
}

TEST_CASE("proactive::an_event_picture_carries_the_place_its_text_carries", "[db]") {
  Speaker her(
      {streamed(kPrimary, {"刚拍的，好看吗"}), answers("fake/composer", kComposed)}, std::string(R"(
[tasks.chat_companion]
model = "fake/primary"
[tasks.chat_image_prompt_compose]
model = "fake/composer"
filter_prompt = "COMPOSE"
)") + std::string(kDirector) + std::string(kSecretary));
  her.was_at("在地铁上", 10);
  CHECK(types(her.stream(her.greeting(event_of(EventKind::TakingSelfie, std::nullopt, true)))) ==
        "meta delta done image_request final ");
  const std::string system = her.asked_of(kPrimary).system;
  CHECK(system.contains("- 刚才所在：在地铁上"));
  // The event the message starts is not among those under way.
  CHECK_FALSE(system.contains("（刚开始）"));
  CHECK(her.asked_of("fake/composer").last.contains("[刚才所在]\n在地铁上"));
}

TEST_CASE("proactive::a_stored_message_is_sent_again") {
  const Uuid message = pipeline::new_ulid();
  const ChatMessage row{
      .id = message,
      .session_id = id(kSideSession),
      .role = "assistant",
      .content = "中秋快乐",
      .sent_at = at("2026-09-25T08:00:00Z"),
      .client_msg_id = {},
      .user_message_id = {},
      .continues_from_message_id = {},
      .generation_id = "g",
      .assistant_action_type = {},
      .channel = {},
      .pre_filter_content = {},
      .metadata = Value::parse(R"({"proactive":"holiday","tier":"plus","prompt_traits":["lang"]})"),
      .read_at = {},
      .speaker_session_id = {},
      .reaction = {},
      .reacted_at = {},
  };
  const auto text = [](const std::vector<ProtocolFrame>& frames) {
    std::string out;
    for (const ProtocolFrame& frame : frames) {
      out += to_json_text(frame) + "\n";
    }
    return out;
  };
  const std::string head = std::format(
      R"({{"type":"meta","message_id":"{0}","action_type":"proactive"}}
{{"type":"delta","message_id":"{0}","content":"中秋快乐"}}
{{"type":"done","message_id":"{0}","truncated":false,"usage":null,"generation_id":"g","sent_at":"2026-09-25T08:00:00Z","occasion":"holiday"}}
)",
      pipeline::ulid_string(message));
  const std::string last =
      R"({"type":"final","filtered":false,"prompt_injected":["lang"],"tier":"plus","retries_chat":0,"retries_filter":0}
)";
  CHECK(text(proactive::replay_frames(row)) == head + last);
  // Derived: the picture goes out again when the caller has it.
  CHECK(text(proactive::replay_frames(row, ProtocolFrame::Reasoning{.content = "x"})) ==
        std::format("{}{{\"type\":\"reasoning\",\"content\":\"x\"}}\n{}", head, last));
  CHECK(to_json_text(proactive::bare_final("plus")) ==
        R"({"type":"final","filtered":false,"prompt_injected":null,"tier":"plus",)"
        R"("retries_chat":0,"retries_filter":0})");
}

// The rest is `greet`'s: derived from upstream's code, which tests it through its routes.
TEST_CASE("proactive::a_greeting_is_stored_and_answered", "[db]") {
  Speaker her({fails(kPrimary, 500), answers(kBackup, " 中秋快乐 ")});
  const auto date = core::NaiveDate::from_ymd_opt(2026, 9, 25);
  auto greeting = her.greeting(Occasion::Holiday{.local_date = must(date), .holidays = {"中秋节"}});
  greeting.recall_query = "中秋节";
  greeting.metadata["user_timezone"] = "Asia/Singapore";
  const auto said = her.say(greeting);
  REQUIRE(said.has_value());
  const ChatMessage row = must(*said);
  CHECK(row.content == "中秋快乐");
  CHECK(row.role == "assistant");
  CHECK(row.assistant_action_type == "proactive");
  CHECK(row.generation_id == "gen-fake/backup");
  CHECK(her.metadata() ==
        Value{{"proactive", "holiday"},
              {"local_date", "2026-09-25"},
              {"holidays", {"中秋节"}},
              {"user_timezone", "Asia/Singapore"},
              {"prompt_traits", Value::array()},
              {"memory_scope", core::Value(core::Json(core::MemoryScope_default()))},
              {"affinity_scope", core::Value(core::Json(AffinityScope::bond()))}});
  CHECK(her.text("SELECT jsonb_array_length(llm_attempts)::text FROM engine.chat_messages") == "1");
  CHECK(her.text("SELECT concat_ws('|', task, model) FROM engine.llm_generations") ==
        "chat_companion|fake/backup");

  // The same date again gives the row that is there.
  const auto again = her.say(std::move(greeting));
  REQUIRE(again.has_value());
  CHECK(must(*again).id == row.id);
  CHECK(her.text("SELECT count(*)::text FROM engine.chat_messages") == "1");
}

TEST_CASE("proactive::an_opener_of_a_known_key_gives_its_row", "[db]") {
  Speaker her({answers(kPrimary, "好久不见")});
  auto greeting = her.greeting(Occasion::Returning{.open_key = "k9", .gap_days = 4});
  greeting.since = core::utc_now() + Duration::hours(1);
  const auto said = her.say(greeting);
  REQUIRE(said.has_value());
  const Uuid first = must(*said).id;
  CHECK(her.metadata()["open_key"] == "k9");
  CHECK(her.metadata()["gap_days"] == 4);
  const auto again = her.say(greeting);
  REQUIRE(again.has_value());
  CHECK(must(*again).id == first);

  // One with another key yields to that row when it landed after its request, and has none to give.
  auto later = her.greeting(Occasion::CheckIn{.open_key = "k10"});
  const auto held = her.say(std::move(later));
  REQUIRE(held.has_value());
  CHECK_FALSE(held->has_value());
}

TEST_CASE("proactive::a_greeting_that_comes_to_nothing", "[db]") {
  SECTION("blank") {
    Speaker her({answers(kPrimary, " \n")});
    const auto said = her.say(her.greeting());
    REQUIRE(said.has_value());
    CHECK_FALSE(said->has_value());
    CHECK(her.rows().empty());
    CHECK(her.logged().contains("WARN eros_engine_cpp: proactive message: blank reply, nothing "
                                "written " +
                                fields("just_opened")));
  }
  SECTION("no model served") {
    Speaker her({fails(kPrimary, 500), fails(kBackup, 503)});
    const auto said = her.say(her.greeting());
    REQUIRE_FALSE(said.has_value());
    CHECK(said.error().kind == AppError::Kind::Upstream);
    const auto* last =
        std::get_if<eros::llm::failure::UpstreamAttempt>(&must(said.error().failure).value);
    REQUIRE(last != nullptr);
    CHECK(last->http_status == 503);
    CHECK(her.rows().empty());
    CHECK(
        her.logged().contains("WARN eros_engine_cpp: proactive message: companion call failed: "));
  }
}

TEST_CASE("proactive::an_event_is_stored_with_its_message", "[db]") {
  Speaker her({answers(kPrimary, "刚拍的，好看吗")});
  const auto said = her.say(her.greeting(event_of(EventKind::TakingSelfie, "红色旗袍")));
  REQUIRE(said.has_value());
  CHECK(her.text("SELECT concat_ws('|', kind, event_key, message_id, ends_at - started_at) FROM "
                 "engine.persona_events") ==
        std::format("taking_selfie|k1|{}|00:30:00", must(*said).id.to_string()));
  CHECK(her.metadata()["proactive"] == "event");
  CHECK(her.metadata()["outfit"] == "红色旗袍");
  CHECK(her.asked_of(kPrimary).system.contains("红色旗袍"));
  // Its key is taken: the caller reads the event by it.
  const auto again = her.say(her.greeting(event_of(EventKind::TakingSelfie)));
  REQUIRE(again.has_value());
  CHECK_FALSE(again->has_value());
}

TEST_CASE("proactive::an_ask_is_stored_with_its_choice", "[db]") {
  Speaker her({answers(kPrimary, "一起去旅行吧")});
  const Occasion ask = Occasion::LifeChoice{
      LifeChoiceCue::Ask{.kind = LifeChoiceKind::TravelTogether, .anchor_seen = std::nullopt},
  };
  const auto said = her.say(her.greeting(ask));
  REQUIRE(said.has_value());
  CHECK(her.text("SELECT concat_ws('|', kind, status, message_id) FROM engine.life_choices") ==
        std::format("travel_together|pending|{}", must(*said).id.to_string()));
  // Held back by the one that waits for its answer.
  const auto again = her.say(her.greeting(ask));
  REQUIRE(again.has_value());
  CHECK_FALSE(again->has_value());
  CHECK(her.text("SELECT count(*)::text FROM engine.chat_messages") == "1");
}

TEST_CASE("proactive::the_tone_of_her_message", "[db]") {
  const std::string tones = R"(
[tasks.chat_companion]
model = "fake/primary"
tones = { emotional = 0.3, erotic = 0.5 }
)";
  struct Case {
    Occasion occasion;
    std::uint64_t raw = 0;
    bool compatible = true;
    std::string tone;
    std::string drawn;
  };
  const Occasion bath = Occasion::LifeChoice{LifeChoiceCue::ShowerAgreed{}};
  const Occasion desire = event_of(EventKind::SuddenDesire);
  const std::uint64_t high = ~std::uint64_t{0};
  for (const Case& c : std::vector<Case>{
           {.occasion = bath, .tone = "erotic", .drawn = "f"},
           {.occasion = bath, .raw = high, .tone = "default", .drawn = "f"},
           // The gate reads the scope: no roll, no tone.
           {.occasion = bath, .compatible = false, .tone = "-", .drawn = ""},
           {.occasion = desire, .tone = "erotic", .drawn = "f"},
           // A listed kind is `emotional` without a roll.
           {.occasion = event_of(EventKind::ScoldedBySuperior), .tone = "emotional", .drawn = ""},
           {.occasion = event_of(EventKind::TakingSelfie), .tone = "-", .drawn = ""},
       }) {
    CAPTURE(c.tone, c.raw, c.compatible, std::string(c.occasion.name()));
    Speaker her({answers(kPrimary, "嗯")}, tones);
    her.dice.raw = c.raw;
    auto greeting = her.greeting(c.occasion);
    greeting.affinity_scope = c.compatible ? AffinityScope::full() : AffinityScope::bond();
    const auto said = her.say(std::move(greeting));
    REQUIRE(said.has_value());
    CHECK(must(*said).content == "嗯");
    CHECK(her.metadata().value("tone", "-") == c.tone);
    CHECK(her.dice.drawn == c.drawn);
  }
}
