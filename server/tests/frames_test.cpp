// SPDX-License-Identifier: MIT
// The wire text of the frames a turn sends, message ids, and the parts of the stream pipeline that
// need neither a database nor a provider.
#include "pipeline/frames.hpp"

#include "pipeline/burst.hpp"
#include "pipeline/stream.hpp"
#include "prompt_log.hpp"
#include "routes/views.hpp"
#include "support/repo_test.hpp"
#include "task.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <iostream>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
namespace prompt_log = eros::server::prompt_log;
using core::Uuid;
using core::Value;
using eros::llm::failure::AttemptFailure;
using eros::llm::failure::GatewayError;
using eros::llm::failure::GatewayKind;
using eros::llm::failure::UpstreamAttempt;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;
using pipeline::FrameActionType;
using pipeline::ProtocolFrame;
using pipeline::StreamErrorCode;

} // namespace

TEST_CASE("frames::json_is_upstreams") {
  const Uuid message = id("00000000-0000-0000-0000-0000000000e1");
  const auto text = [](auto frame) { return to_json_text(std::move(frame)); };
  CHECK(text(ProtocolFrame::Meta{.message_id = "m"}) ==
        R"({"type":"meta","message_id":"m","action_type":"reply"})");
  CHECK(text(ProtocolFrame::Meta{.message_id = "m",
                                 .action_type = FrameActionType::ProductQa,
                                 .model = "a/b",
                                 .continues_from = "l",
                                 .speaker_session_id = message}) ==
        R"({"type":"meta","message_id":"m","action_type":"product_qa","model":"a/b",)"
        R"("continues_from":"l","speaker_session_id":"00000000-0000-0000-0000-0000000000e1"})");
  CHECK(text(ProtocolFrame::Delta{.message_id = "m", .content = "\"嗯\"\n"}) ==
        R"({"type":"delta","message_id":"m","content":"\"嗯\"\n"})");
  CHECK(text(ProtocolFrame::Done{.message_id = "m"}) ==
        R"({"type":"done","message_id":"m","truncated":false,"usage":null,"generation_id":null})");
  CHECK(text(ProtocolFrame::Done{.message_id = "m",
                                 .truncated = true,
                                 .usage = Value::parse(R"({"b":1,"a":0.5})"),
                                 .generation_id = "g",
                                 .ghost_fallback = true}) ==
        R"({"type":"done","message_id":"m","truncated":true,"usage":{"a":0.5,"b":1},)"
        R"("generation_id":"g","ghost_fallback":true})");
  CHECK(text(ProtocolFrame::Final{}) ==
        R"({"type":"final","filtered":false,"prompt_injected":null,"tier":null,)"
        R"("retries_chat":0,"retries_filter":0})");
  CHECK(text(ProtocolFrame::Final{
            .filtered = true,
            .prompt_injected = {{"a", "b"}},
            .tier = "gold",
            .retries_chat = 2,
            .retries_filter = 0,
            .llm_attempts = {UpstreamAttempt{.task = "t",
                                             .model = "m",
                                             .http_status = 429,
                                             .retry_after_s = 3,
                                             .message = "slow down"}},
            .gateway_errors = {GatewayError{
                .task = "t", .kind = GatewayKind::ChainExhausted, .message = "all"}},
        }) == R"({"type":"final","filtered":true,"prompt_injected":["a","b"],"tier":"gold",)"
              R"("retries_chat":2,"retries_filter":0,"llm_attempts":[{"task":"t","model":"m",)"
              R"("http_status":429,"retry_after_s":3,"message":"slow down"}],"gateway_errors":)"
              R"([{"task":"t","kind":"chain_exhausted","message":"all"}]})");
  CHECK(text(ProtocolFrame::Error{.code = StreamErrorCode::GenerationTimeout,
                                  .retryable = true,
                                  .message = "generation timeout",
                                  .user_message = "生成超时，请稍后再试"}) ==
        R"({"type":"error","code":"generation_timeout","retryable":true,)"
        R"("message":"generation timeout","user_message":"生成超时，请稍后再试"})");
  CHECK(text(ProtocolFrame::Error{.code = StreamErrorCode::RateLimited,
                                  .message = "m",
                                  .user_message = "u",
                                  .upstream_status = 429,
                                  .provider_code = "c"}) ==
        R"({"type":"error","code":"rate_limited","retryable":false,"message":"m",)"
        R"("user_message":"u","upstream_status":429,"provider_code":"c"})");
  CHECK(text(ProtocolFrame::ActionResponse{.user_message_id = message,
                                           .response = core::ActionResponse::Refuse}) ==
        R"({"type":"action_response","user_message_id":"00000000-0000-0000-0000-0000000000e1",)"
        R"("response":"refuse"})");
}

TEST_CASE("frames::pictures_groups_reasoning_and_speech") {
  const Uuid one = id("00000000-0000-0000-0000-0000000000e1");
  const Uuid two = id("00000000-0000-0000-0000-0000000000e2");
  const auto text = [](auto frame) { return to_json_text(std::move(frame)); };
  CHECK(text(ProtocolFrame::Reasoning{.content = "想"}) ==
        R"({"type":"reasoning","content":"想"})");
  CHECK(text(ProtocolFrame::Cast{
            .speakers = {{.member_session_id = one, .action_type = FrameActionType::ReplyTextImage},
                         {.member_session_id = two, .action_type = FrameActionType::Reply}}}) ==
        R"({"type":"cast","speakers":[{"member_session_id":)"
        R"("00000000-0000-0000-0000-0000000000e1","action_type":"reply_text_image"},)"
        R"({"member_session_id":"00000000-0000-0000-0000-0000000000e2","action_type":"reply"}]})");
  CHECK(text(ProtocolFrame::Cast{}) == R"({"type":"cast","speakers":[]})");
  CHECK(text(ProtocolFrame::SpeakerError{.speaker_session_id = one,
                                         .code = StreamErrorCode::UpstreamUnavailable,
                                         .message = "x"}) ==
        R"({"type":"speaker_error","speaker_session_id":"00000000-0000-0000-0000-0000000000e1",)"
        R"("code":"upstream_unavailable","message":"x"})");

  // The end of an item and of a speech stream are tagged as the chat's, with fields of their own.
  CHECK(text(ProtocolFrame::SpeechDone{.message_id = "m", .text = "嗯", .model = "a/b"}) ==
        R"({"type":"done","message_id":"m","text":"嗯","truncated":false,"usage":null,)"
        R"("generation_id":null})");
  CHECK(text(ProtocolFrame::SpeechDone{.message_id = "m",
                                       .text = "",
                                       .truncated = true,
                                       .usage = Value::parse(R"({"b":1,"a":0.5})"),
                                       .generation_id = "g"}) ==
        R"({"type":"done","message_id":"m","text":"","truncated":true,"usage":{"a":0.5,"b":1},)"
        R"("generation_id":"g"})");
  CHECK(text(ProtocolFrame::ItemError{
            .message_id = "m", .code = "not_found", .message = "no such message"}) ==
        R"({"type":"item_error","message_id":"m","code":"not_found",)"
        R"("message":"no such message"})");
  CHECK(text(ProtocolFrame::SpeechFinal{}) == R"({"type":"final"})");
}

TEST_CASE("frames::a_message_she_starts_and_what_goes_before_it") {
  const auto text = [](auto frame) { return to_json_text(std::move(frame)); };
  CHECK(text(ProtocolFrame::ProactiveDone{
            .message_id = "01J",
            .sent_at = at("2026-11-10T08:00:00Z"),
            .occasion = eros::server::routes::GreetingOccasion::Event,
        }) == R"({"type":"done","message_id":"01J","truncated":false,"usage":null,)"
              R"("generation_id":null,"sent_at":"2026-11-10T08:00:00Z","occasion":"event"})");
  CHECK(text(ProtocolFrame::Meta{.message_id = "m", .action_type = FrameActionType::Proactive}) ==
        R"({"type":"meta","message_id":"m","action_type":"proactive"})");
  CHECK(text(ProtocolFrame::Error{
            .code = StreamErrorCode::Superseded, .message = "m", .user_message = "u"}) ==
        R"({"type":"error","code":"superseded","retryable":false,"message":"m",)"
        R"("user_message":"u"})");

  CHECK(text(ProtocolFrame::Event{}) == R"({"type":"event","event":null})");
  const eros::server::routes::EventView event{
      .kind = core::EventKind::TakingSelfie,
      .category = core::EventCategory::Short,
      .started_at = at("2026-11-10T08:00:00Z"),
      .ends_at = at("2026-11-10T08:30:00Z"),
      .message_id = std::nullopt,
      .text = std::nullopt,
  };
  const Value sent = Value::parse(text(ProtocolFrame::Event{.event = event}));
  CHECK(sent["type"] == "event");
  CHECK(sent["event"]["kind"] == "taking_selfie");
  CHECK(sent["event"]["ends_at"] == "2026-11-10T08:30:00Z");

  const Value declined = Value::parse(text(
      ProtocolFrame::Resolved{.status = "declined", .affinity = core::Affinity::unrecorded()}));
  CHECK(declined["type"] == "resolved");
  CHECK(declined["status"] == "declined");
  CHECK(declined["affinity"].is_object());
  CHECK_FALSE(declined.contains("event"));
  CHECK(Value::parse(text(ProtocolFrame::Resolved{.status = "accepted",
                                                  .affinity = core::Affinity::unrecorded(),
                                                  .event = event}))["event"] == sent["event"]);
}

TEST_CASE("frames::an_image_request_carries_its_prompt_in_base64") {
  // Encoded apart: `printf '写实风格，海边少女，画幅 3:4' | base64`.
  CHECK(to_json_text(pipeline::build_image_request_frame("01ABC", "写实风格，海边少女，画幅 3:4",
                                                         core::ImageRef::Previous, "3:4")) ==
        R"({"type":"image_request","message_id":"01ABC","composed_prompt":)"
        R"("5YaZ5a6e6aOO5qC877yM5rW36L655bCR5aWz77yM55S75bmFIDM6NA==","image_ref":"previous",)"
        R"("aspect_ratio":"3:4"})");
  const eros::server::routes::ImageCompanion companion{
      .member_session_id = id("00000000-0000-0000-0000-0000000000e1"),
      .instance_id = id("00000000-0000-0000-0000-0000000000e2"),
  };
  std::vector<std::string> texts;
  for (const ProtocolFrame& frame : pipeline::delegated_image_only_frames(
           "01XYZ", "ab", core::ImageRef::Face, std::nullopt, companion)) {
    texts.push_back(to_json_text(frame));
  }
  CHECK(texts == std::vector<std::string>{
                     R"({"type":"meta","message_id":"01XYZ","action_type":"reply_image"})",
                     R"({"type":"done","message_id":"01XYZ","truncated":false,"usage":null,)"
                     R"("generation_id":null})",
                     R"({"type":"image_request","message_id":"01XYZ","composed_prompt":"YWI=",)"
                     R"("image_ref":"face","companion":{)"
                     R"("member_session_id":"00000000-0000-0000-0000-0000000000e1",)"
                     R"("instance_id":"00000000-0000-0000-0000-0000000000e2"}})",
                 });
}

TEST_CASE("frames::the_wire_name_of_an_action") {
  const auto name = [](core::ActionType action) {
    return to_json_text(
        ProtocolFrame::Meta{.message_id = "", .action_type = pipeline::frame_action_for(action)});
  };
  const std::vector<std::pair<core::ActionType, std::string>> cases{
      {core::ActionType::ReplyText, "reply"},
      {core::ActionType::Ghost, "ghost"},
      {core::ActionType::ReplyImage, "reply_image"},
      {core::ActionType::ReplyTextImage, "reply_text_image"},
      {core::ActionType::ProductQa, "product_qa"},
      {core::ActionType::Proactive, "reply"},
  };
  for (const auto& [action, expected] : cases) {
    CHECK(name(action) == R"({"type":"meta","message_id":"","action_type":")" + expected + "\"}");
  }
}

TEST_CASE("frames::body_state_only_when_there_is_something") {
  const Uuid message = id("00000000-0000-0000-0000-0000000000e1");
  CHECK(pipeline::body_state_frame(message, {}, std::nullopt) == std::nullopt);
  const core::ActiveEffect effect{
      .item = core::GivenItem::Cigarette,
      .name = std::nullopt,
      .quantity = 1,
      .level = 3,
      .phase = core::EffectPhase::Peak,
      .step = 1,
      .steps = 1,
  };
  const auto frame = pipeline::body_state_frame(message, {effect}, std::nullopt);
  CHECK(to_json_text(must(frame)) ==
        R"({"type":"body_state","user_message_id":"00000000-0000-0000-0000-0000000000e1",)"
        R"("effects":[{"item":"cigarette","quantity":1,"level":3,"phase":"peak","step":1,)"
        R"("steps":1}],"needs":null})");
  const auto needs_alone = pipeline::body_state_frame(message, {},
                                                      core::Needs{
                                                          .social = core::NeedLevel::High,
                                                          .emotional = core::NeedLevel::Mid,
                                                          .outing = core::NeedLevel::Low,
                                                          .indulgence = core::NeedLevel::Mid,
                                                      });
  CHECK(to_json_text(must(needs_alone)) ==
        R"({"type":"body_state","user_message_id":"00000000-0000-0000-0000-0000000000e1",)"
        R"("effects":[],"needs":{"social":"high","emotional":"mid","outing":"low",)"
        R"("indulgence":"mid"}})");
}

TEST_CASE("frames::message_ids_are_ulids") {
  CHECK(pipeline::ulid_string(Uuid{}) == "00000000000000000000000000");
  CHECK(pipeline::ulid_string(id("ffffffff-ffff-ffff-ffff-ffffffffffff")) ==
        "7ZZZZZZZZZZZZZZZZZZZZZZZZZ");
  CHECK(pipeline::ulid_string(id("0168d3ff-00cf-8659-add4-9a16d369c5ff")) ==
        "01D39ZY06FGSCTVN4T2V9PKHFZ");

  const auto now = [] {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::system_clock::now().time_since_epoch())
                                          .count());
  };
  const std::uint64_t before = now();
  const Uuid made = pipeline::new_ulid();
  const std::uint64_t after = now();
  std::uint64_t stamp = 0;
  for (const std::uint8_t byte : std::span(made.as_bytes()).first(6)) {
    stamp = (stamp << 8U) | byte;
  }
  CHECK(stamp >= before);
  CHECK(stamp <= after);
  CHECK(pipeline::new_ulid() != made);
}

TEST_CASE("frames::a_failed_chain_reports_its_last_failure") {
  const auto gateway = [](GatewayKind kind) {
    return AttemptFailure{GatewayError{.task = "t", .model = "m", .kind = kind, .message = "x"}};
  };
  const auto upstream = [](std::uint16_t status) {
    return AttemptFailure{
        .value =
            UpstreamAttempt{
                .task = "t",
                .model = "m",
                .http_status = status,
                .provider_code = "c",
                .message = "x",
            },
    };
  };
  constexpr std::string_view kTail =
      R"("message":"all fallback models truncated","user_message":"AI 服务暂时不可用，稍后再试")";
  const std::vector<std::pair<std::vector<AttemptFailure>, std::string>> cases{
      {{}, R"("code":"upstream_unavailable","retryable":true,)"},
      {{upstream(429), gateway(GatewayKind::OpenTimeout)}, R"("code":"timeout","retryable":true,)"},
      {{gateway(GatewayKind::TotalTimeout)}, R"("code":"timeout","retryable":true,)"},
      {{gateway(GatewayKind::IdleTimeout)}, R"("code":"timeout","retryable":true,)"},
      {{gateway(GatewayKind::Transport)}, R"("code":"upstream_unavailable","retryable":true,)"},
      {{gateway(GatewayKind::Config)}, R"("code":"internal","retryable":true,)"},
  };
  for (const auto& [failures, expected] : cases) {
    CHECK(to_json_text(pipeline::chain_failed(failures)) ==
          R"({"type":"error",)" + expected + std::string(kTail) + "}");
  }
  CHECK(to_json_text(pipeline::chain_failed(std::vector{upstream(429)})) ==
        R"({"type":"error","code":"rate_limited","retryable":true,)" + std::string(kTail) +
            R"(,"upstream_status":429,"provider_code":"c"})");
  CHECK(to_json_text(pipeline::chain_failed(std::vector{upstream(402)})) ==
        R"({"type":"error","code":"upstream_unavailable","retryable":false,)" + std::string(kTail) +
            R"(,"upstream_status":402,"provider_code":"c"})");
}

TEST_CASE("frames::hidden_usage_keys_are_top_level_ones") {
  using Hidden = std::set<std::string, std::less<>>;
  const Hidden hidden{"cost", "missing"};
  CHECK(pipeline::filter_usage_keys(std::nullopt, hidden) == std::nullopt);
  CHECK(pipeline::filter_usage_keys(Value::parse(R"({"cost":1,"a":{"cost":2}})"), hidden) ==
        Value::parse(R"({"a":{"cost":2}})"));
  CHECK(pipeline::filter_usage_keys(Value::parse(R"(["cost"])"), hidden) ==
        Value::parse(R"(["cost"])"));
  CHECK(pipeline::filter_usage_keys(Value::parse(R"({"cost":1})"), Hidden{}) ==
        Value::parse(R"({"cost":1})"));
}

TEST_CASE("prompt_log::renders_the_request_as_sent") {
  prompt_log::Snapshot snapshot{
      .ts = at("2026-06-27T12:34:56.789Z"),
      .session_id = Uuid{},
      .user_message_id = id("00000000-0000-0000-0000-000000000001"),
      .chain = {"vendor/model-a", "vendor/model-b"},
      .request = eros::llm::openrouter::ChatRequest(),
  };
  snapshot.request.temperature = 0.9F;
  snapshot.request.sampling.top_p = 0.95F;
  snapshot.request.sampling.repetition_penalty = 1.15F;
  snapshot.request.max_tokens = 1024;
  snapshot.request.messages = {
      {.role = "system", .content = "You are Aria.\nBe warm."},
      {.role = "user", .content = "hi"},
  };
  CHECK(prompt_log::render(snapshot) ==
        "# eros-engine prompt log\n"
        "# ts:       2026-06-27T12:34:56.789Z\n"
        "# session:  00000000-0000-0000-0000-000000000000\n"
        "# user_msg: 00000000-0000-0000-0000-000000000001\n"
        "# task:     reply\n"
        "# model:    vendor/model-a   fallbacks: vendor/model-b\n"
        "# params:   temperature=0.90 top_p=0.95 frequency_penalty=none presence_penalty=none "
        "repetition_penalty=1.15 max_tokens=1024\n"
        "# messages: 2\n\n"
        "================= [00] system =================\nYou are Aria.\nBe warm.\n\n"
        "================= [01] user =================\nhi\n\n");
  CHECK(prompt_log::file_name(snapshot) ==
        "20260627T123456789Z__00000000-0000-0000-0000-000000000000__"
        "00000000-0000-0000-0000-000000000001.prompt.txt");
  snapshot.chain = {"vendor/model-a"};
  CHECK(prompt_log::render(snapshot).contains("# model:    vendor/model-a\n"));
}

TEST_CASE("task::a_task_that_throws_ends_alone") {
  asio::io_context io;
  int ran = 0;
  const auto task = [&ran](bool fail) -> asio::awaitable<void> {
    ++ran;
    if (fail) {
      throw std::runtime_error("boom");
    }
    co_return;
  };
  eros::server::spawn(io.get_executor(), task(true));
  eros::server::spawn(io.get_executor(), task(false));
  io.run();
  CHECK(ran == 2);
}

// Whichever half throws, what is reported is its exception and not that of the half it cancelled.
TEST_CASE("task::a_half_that_throws_ends_both_and_names_the_cause") {
  const auto waits = [](bool* finished) -> asio::awaitable<void> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    asio::steady_timer timer(executor, std::chrono::hours(1));
    co_await timer.async_wait(asio::use_awaitable);
    *finished = true;
  };
  const auto throws = [] -> asio::awaitable<void> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto executor = co_await asio::this_coro::executor;
    co_await asio::post(executor, asio::use_awaitable);
    throw std::runtime_error("boom");
  };
  for (const bool first : {true, false}) {
    asio::io_context io;
    bool finished = false;
    std::ostringstream panics;
    std::streambuf* const before = std::cerr.rdbuf(panics.rdbuf());
    eros::server::spawn(io.get_executor(), first ? eros::server::join(throws(), waits(&finished))
                                                 : eros::server::join(waits(&finished), throws()));
    io.run();
    std::cerr.rdbuf(before);
    CHECK(panics.str() == "a spawned task panicked:\nboom\n");
    CHECK_FALSE(finished);
  }
}
