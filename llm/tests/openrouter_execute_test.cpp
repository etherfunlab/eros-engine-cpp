// SPDX-License-Identifier: MIT
// Unit tests of what the `openrouter_execute` goldens reach only through a request: the private
// body rules, the wire request and the vision body as values, the bytes a client sends, the
// types' JSON, and one client shared by many coroutines. The request-level behaviour is in the
// golden `golden::openrouter_execute`.

#include "eros/llm/openrouter.hpp"

#include "openrouter_internal.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/llm/provider.hpp"

#include "support/embedding_case.hpp"
#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"
#include "support/one_request.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_future.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::openrouter {

namespace {

using core::Json;
using core::Value;
using model_config::BodyRule;
using model_config::Sampling;
using testing::EnvGuard;
using testing::FakeProvider;
using testing::OneRequest;
using testing::run_embedding;

BodyRule rule(std::optional<std::vector<std::string>> tasks, const Value& params) {
  return BodyRule{.tasks = std::move(tasks), .params = params.get<std::map<std::string, Value>>()};
}

std::optional<std::string_view> task(std::string_view name) { return name; }

// All four sampling knobs set.
Sampling knobs(float top_p, float frequency_penalty, float presence_penalty,
               float repetition_penalty) {
  Sampling sampling;
  sampling.top_p = top_p;
  sampling.frequency_penalty = frequency_penalty;
  sampling.presence_penalty = presence_penalty;
  sampling.repetition_penalty = repetition_penalty;
  return sampling;
}

const std::vector<ChatMessage>& hi() {
  static const std::vector<ChatMessage> MESSAGES{{.role = "user", .content = "hi"}};
  return MESSAGES;
}

WireRequest wire_of(const std::vector<ChatMessage>& messages, float temperature,
                    const Sampling& sampling = {}) {
  return WireRequest{
      .model = "m",
      .messages = &messages,
      .temperature = temperature,
      .sampling = sampling,
      .max_tokens = 16,
      .stream = false,
      .user = std::nullopt,
      .session_id = std::nullopt,
      .metadata = nullptr,
      .response_format = nullptr,
  };
}

// The keys of an object.
std::set<std::string> keys_of(const Value& object) {
  std::set<std::string> keys;
  for (const auto& [key, member] : object.items()) {
    keys.insert(key);
  }
  return keys;
}

// The keys a custom endpoint may receive: the OpenAI chat-completions surface. `repetition_penalty`
// is a standard OpenAI-format field, not an OpenRouter extension.
const std::set<std::string>& openai_surface() {
  static const std::set<std::string> ALLOW{
      "model",
      "messages",
      "temperature",
      "top_p",
      "frequency_penalty",
      "presence_penalty",
      "repetition_penalty",
      "max_tokens",
      "stream",
      "user",
      "response_format",
  };
  return ALLOW;
}

// The error a request fails with; a request that succeeds is a bug of the test.
boost::asio::awaitable<http::HttpError> failure_of(http::Client client, http::Request request) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto sent = co_await client.send(std::move(request));
  if (sent) {
    throw std::logic_error("the request was meant to fail");
  }
  co_return std::move(sent.error());
}

} // namespace

TEST_CASE("openrouter::rule_matching_semantics") {
  const BodyRule scoped = rule(std::vector<std::string>{"chat_companion"}, Value{{"a", 1}});
  const BodyRule open = rule(std::nullopt, Value{{"b", 2}});
  CHECK(rule_matches(scoped, task("chat_companion")));
  CHECK(!rule_matches(scoped, task("pde_decision")));
  // A task-scoped rule never matches a task-less request.
  CHECK(!rule_matches(scoped, std::nullopt));
  CHECK(rule_matches(open, task("anything")));
  // An unscoped rule applies even without a task.
  CHECK(rule_matches(open, std::nullopt));
  // A task name is case-sensitive, and an empty list names no task.
  CHECK(!rule_matches(scoped, task("Chat_Companion")));
  CHECK(!rule_matches(rule(std::vector<std::string>{}, Value{{"a", 1}}), task("chat_companion")));
}

TEST_CASE("openrouter::apply_body_rules_merges_in_order_later_wins") {
  Value body = Value::parse(R"({"model": "m", "temperature": 0.5})");
  const std::vector<BodyRule> rules{
      rule(std::nullopt, Value::parse(R"({"venice_parameters": {"x": 1}, "temperature": 0.9})")),
      rule(std::vector<std::string>{"chat_companion"},
           Value::parse(R"({"venice_parameters": {"x": 2}})")),
      rule(std::vector<std::string>{"pde_decision"}, Value::parse(R"({"never": true})")),
  };
  apply_body_rules(body, rules, task("chat_companion"));
  // The later matching rule wins, and the merge is shallow.
  CHECK(body.at("venice_parameters").at("x") == 2);
  // The params win over the engine-built fields.
  CHECK(body.at("temperature") == 0.9);
  // Untouched keys survive, and a rule that does not match is skipped.
  CHECK(body.at("model") == "m");
  CHECK(!body.contains("never"));
}

TEST_CASE("openrouter::body_rules_override_max_tokens_and_sampling") {
  Value body = Value::parse(R"({"model": "m", "temperature": 0.5, "max_tokens": 200,
      "top_p": 0.9, "frequency_penalty": 0.0, "presence_penalty": 0.0, "repetition_penalty": 1.0})");
  const Value params = Value::parse(R"({"temperature": 0.11, "max_tokens": 900, "top_p": 0.5,
      "frequency_penalty": 0.75, "presence_penalty": -0.25, "repetition_penalty": 1.25})");
  const std::vector<BodyRule> rules{
      rule(std::vector<std::string>{"chat_image_prompt_compose"}, params),
  };
  apply_body_rules(body, rules, task("chat_image_prompt_compose"));
  CHECK(body.at("temperature") == 0.11);
  CHECK(body.at("max_tokens") == 900);
  CHECK(body.at("top_p") == 0.5);
  CHECK(body.at("frequency_penalty") == 0.75);
  CHECK(body.at("presence_penalty") == -0.25);
  CHECK(body.at("repetition_penalty") == 1.25);
  CHECK(body.at("model") == "m");
}

TEST_CASE("openrouter::build_vision_body_has_text_and_image_blocks") {
  VisionRequest req;
  req.model = "ignored";
  req.system_prompt = "sys";
  req.image_url = "https://x/y.png";
  req.caption = "看看这个";
  req.temperature = 0.2F;
  req.max_tokens = 400;
  const Value body = build_vision_body(req, "vision-model");
  CHECK(body.at("model") == "vision-model");
  CHECK(body.at("stream") == false);
  CHECK(body.at("messages").at(0).at("role") == "system");
  CHECK(body.at("messages").at(0).at("content") == "sys");
  const Value& content = body.at("messages").at(1).at("content");
  CHECK(content.at(0).at("type") == "text");
  CHECK(content.at(0).at("text") == "看看这个");
  CHECK(content.at(1).at("type") == "image_url");
  CHECK(content.at(1).at("image_url").at("url") == "https://x/y.png");
  // The temperature takes the `f32` to `f64` widening of a `serde_json::Value`.
  CHECK(core::json::value_text(body.at("temperature")) == "0.20000000298023224");
}

TEST_CASE("openrouter::build_vision_body_defaults_text_when_caption_blank") {
  VisionRequest req;
  req.image_url = "https://x/y.png";
  req.max_tokens = 1;
  CHECK(build_vision_body(req, "m").at("messages").at(1).at("content").at(0).at("text") ==
        "请描述这张图片的内容。");
  req.caption = " \t\n ";
  CHECK(build_vision_body(req, "m").at("messages").at(1).at("content").at(0).at("text") ==
        "请描述这张图片的内容。");
  req.caption = "  kept  ";
  CHECK(build_vision_body(req, "m").at("messages").at(1).at("content").at(0).at("text") == "kept");
}

TEST_CASE("openrouter::vision_body_carries_sampling_when_set_and_omits_when_unset") {
  VisionRequest base;
  base.model = "m";
  base.system_prompt = "sys";
  base.image_url = "https://x/y.png";
  base.temperature = 0.5F;
  base.max_tokens = 10;

  const Value bare = build_vision_body(base, "m");
  for (const char* key : {"top_p", "frequency_penalty", "presence_penalty", "repetition_penalty"}) {
    CHECK(!bare.contains(key));
  }

  VisionRequest tuned = base;
  tuned.sampling = knobs(0.9F, 0.4F, 0.2F, 1.15F);
  const Value body = build_vision_body(tuned, "m");
  // Compared through the `f32` to `f64` widening every float of the hand-built `Value` takes.
  CHECK(body.at("top_p") == f32_value(0.9F));
  CHECK(body.at("frequency_penalty") == f32_value(0.4F));
  CHECK(body.at("presence_penalty") == f32_value(0.2F));
  CHECK(body.at("repetition_penalty") == f32_value(1.15F));
  CHECK(core::json::value_text(body.at("top_p")) == "0.8999999761581421");
}

TEST_CASE("openrouter::wire_request_omits_audit_fields_when_none") {
  const std::string s = wire_of(hi(), 0.0F).json_text();
  CHECK(!s.contains("\"user\":"));
  CHECK(!s.contains("\"session_id\":"));
  CHECK(!s.contains("\"metadata\":"));
}

TEST_CASE("openrouter::wire_request_includes_audit_fields_when_set") {
  const std::map<std::string, Value> metadata{{"feature", "chat"}};
  WireRequest wire = wire_of(hi(), 0.0F);
  wire.user = "u_abc";
  wire.session_id = "conv_xyz";
  wire.metadata = &metadata;
  const std::string s = wire.json_text();
  CHECK(s.contains("\"user\":\"u_abc\""));
  CHECK(s.contains("\"session_id\":\"conv_xyz\""));
  CHECK(s.contains("\"metadata\":{\"feature\":\"chat\"}"));
}

TEST_CASE("openrouter::wire_request_serializes_response_format_only_when_present") {
  const std::vector<ChatMessage> messages;
  const Value format = Value::parse(R"({"type": "json_schema"})");
  WireRequest wire = wire_of(messages, 0.0F);
  wire.response_format = &format;
  CHECK(wire.json_text().contains("\"response_format\":{\"type\":\"json_schema\"}"));
  CHECK(!wire_of(messages, 0.0F).json_text().contains("response_format"));
}

TEST_CASE("openrouter::wire_request_serializes_sampling_params_when_set") {
  const Sampling sampling = knobs(0.9F, 0.4F, 0.2F, 1.15F);
  const std::string s = wire_of(hi(), 0.8F, sampling).json_text();
  CHECK(s.contains("\"top_p\":0.9"));
  CHECK(s.contains("\"frequency_penalty\":0.4"));
  CHECK(s.contains("\"presence_penalty\":0.2"));
  CHECK(s.contains("\"repetition_penalty\":1.15"));
}

TEST_CASE("openrouter::unset_sampling_serializes_byte_identically_to_the_pre_246_body") {
  CHECK(
      wire_of(hi(), 0.8F).json_text() ==
      R"({"model":"m","messages":[{"role":"user","content":"hi"}],"temperature":0.8,"max_tokens":16})");
}

TEST_CASE("openrouter::wire_request_omits_sampling_params_when_none") {
  const std::string s = wire_of(hi(), 0.8F).json_text();
  CHECK(!s.contains("top_p"));
  CHECK(!s.contains("frequency_penalty"));
  CHECK(!s.contains("presence_penalty"));
  CHECK(!s.contains("repetition_penalty"));
}

TEST_CASE("openrouter::chat_request_default_still_works_with_sampling") {
  ChatRequest req;
  req.model = "m";
  req.messages = {{.role = "user", .content = "hi"}};
  req.temperature = 0.5F;
  req.max_tokens = 10;
  req.sampling = Sampling{.top_p = 0.9F, .repetition_penalty = 1.15F};
  CHECK(req.sampling.repetition_penalty == std::optional<float>{1.15F});
  CHECK(req.sampling.frequency_penalty == std::nullopt);
  CHECK(ChatRequest{}.sampling == Sampling{});
}

TEST_CASE("openrouter::custom_endpoint_wire_is_strict_openai_subset") {
  // A wire request with every optional field set, the worst case for a leak; `stream` is true as
  // the streamed path sends it.
  const std::map<std::string, Value> metadata{{"k", "v"}};
  const Value format = Value::parse(R"({"type": "json_object"})");
  WireRequest wire = wire_of(hi(), 0.5F, knobs(0.9F, 0.1F, 0.1F, 1.15F));
  wire.stream = true;
  wire.user = "u";
  wire.session_id = "s";
  wire.metadata = &metadata;
  wire.response_format = &format;
  const Value value = std::move(wire).for_endpoint(true).to_value();
  for (const std::string& key : keys_of(value)) {
    INFO("OpenRouter-specific field " << key << " leaked to a custom provider");
    CHECK(openai_surface().contains(key));
  }
  CHECK(value.contains("user"));
  CHECK(value.at("stream") == true);
}

TEST_CASE("openrouter::custom_endpoint_vision_body_is_strict_openai_subset") {
  VisionRequest req;
  req.model = "ignored";
  req.fallback_model = {"ignored-2"};
  req.system_prompt = "sys";
  req.image_url = "https://x/y.png";
  req.caption = "a caption";
  req.temperature = 0.5F;
  req.max_tokens = 10;
  req.sampling = knobs(0.9F, 0.1F, 0.1F, 1.15F);
  const Value body = build_vision_body(req, "m");
  for (const std::string& key : keys_of(body)) {
    INFO("OpenRouter-specific field " << key << " leaked to a custom provider via the vision body");
    CHECK(openai_surface().contains(key));
  }
}

TEST_CASE("openrouter::openrouter_endpoint_wire_keeps_all_fields") {
  const std::map<std::string, Value> metadata{{"k", "v"}};
  const Value format = Value::parse(R"({"type": "json_object"})");
  WireRequest wire = wire_of(hi(), 0.5F);
  wire.session_id = "s";
  wire.metadata = &metadata;
  wire.response_format = &format;
  const Value value = std::move(wire).for_endpoint(false).to_value();
  CHECK(value.contains("session_id"));
  CHECK(value.contains("metadata"));
  CHECK(value.contains("response_format"));
}

TEST_CASE("openrouter::a wire request in text and as a value differ in key order and in floats") {
  std::map<std::string, Value> metadata;
  metadata["b"] = 1;
  metadata["a"] = Value::parse(R"({"z": 1.5, "y": []})");
  WireRequest wire = wire_of(hi(), 0.7F, Sampling{.top_p = 0.9F});
  wire.metadata = &metadata;
  CHECK(wire.json_text() ==
        R"({"model":"m","messages":[{"role":"user","content":"hi"}],"temperature":0.7,)"
        R"("top_p":0.9,"max_tokens":16,"metadata":{"a":{"y":[],"z":1.5},"b":1}})");
  CHECK(core::json::value_text(wire.to_value()) ==
        R"({"max_tokens":16,"messages":[{"content":"hi","role":"user"}],)"
        R"("metadata":{"a":{"y":[],"z":1.5},"b":1},"model":"m",)"
        R"("temperature":0.699999988079071,"top_p":0.8999999761581421})");
}

TEST_CASE("openrouter::an f32 is written as serde_json writes it") {
  using core::json::f32_text;
  CHECK(f32_text(0.0F) == "0.0");
  CHECK(f32_text(-0.0F) == "-0.0");
  CHECK(f32_text(0.7F) == "0.7");
  CHECK(f32_text(1.0F) == "1.0");
  CHECK(f32_text(100.0F) == "100.0");
  CHECK(f32_text(12.5F) == "12.5");
  CHECK(f32_text(-0.25F) == "-0.25");
  // Fixed from 1e-6 to 1e12, where an `f64` is fixed from 1e-5 to 1e15.
  CHECK(f32_text(1e-6F) == "0.000001");
  CHECK(f32_text(1e-7F) == "1e-7");
  CHECK(f32_text(1.5e-7F) == "1.5e-7");
  CHECK(f32_text(1e12F) == "1000000000000.0");
  CHECK(f32_text(1e13F) == "1e+13");
  CHECK(f32_text(16777216.0F) == "16777216.0");
  CHECK(f32_text(3.4028235e38F) == "3.4028235e+38");
  CHECK(core::json::float_text(static_cast<double>(1e-6F)) == "9.999999974752427e-7");
  CHECK(f32_text(std::numeric_limits<float>::quiet_NaN()) == "null");
  CHECK(f32_text(std::numeric_limits<float>::infinity()) == "null");
  CHECK(f32_text(-std::numeric_limits<float>::infinity()) == "null");
  // The widening of a `Value`: a float that is not finite is null.
  CHECK(f32_value(std::numeric_limits<float>::quiet_NaN()).is_null());
  CHECK(core::json::value_text(f32_value(0.7F)) == "0.699999988079071");
}

TEST_CASE("openrouter::strip_url drops the URL of a BYOK error only") {
  http::HttpError error{.kind = http::HttpError::Kind::Request};
  error.url = "http://h/v1/chat?key=SECRETQ";
  const std::string kept = http::to_string(strip_url(error, false));
  CHECK(kept == "error sending request for url (http://h/v1/chat?key=SECRETQ)");
  const std::string stripped = http::to_string(strip_url(error, true));
  CHECK(stripped == "error sending request");
  CHECK(!stripped.contains("SECRETQ"));
}

TEST_CASE("openrouter::a BYOK transport error loses the key an endpoint carries in its query") {
  const EnvGuard clean({});
  boost::asio::io_context io;
  http::Client client;
  http::Request request;
  request.method = "POST";
  request.url = testing::dead_base_url() + "/v1/chat/completions?key=SECRETQ";
  auto sent =
      boost::asio::co_spawn(io, failure_of(client, std::move(request)), boost::asio::use_future);
  io.run();
  const http::HttpError failed = sent.get();
  const std::string kept = http::to_string(strip_url(failed, false));
  CHECK(kept.contains("SECRETQ"));
  CHECK(kept.contains("127.0.0.1"));
  const std::string stripped = http::to_string(strip_url(failed, true));
  CHECK(stripped == "error sending request");
}

TEST_CASE("openrouter::ChatMessage reads and writes as serde does") {
  const Json written = ChatMessage{.role = "user", .content = "hi"};
  CHECK(written.dump() == R"({"role":"user","content":"hi"})");
  CHECK(Json::parse(R"({"content": "c", "role": "r", "extra": 1})").get<ChatMessage>() ==
        ChatMessage{.role = "r", .content = "c"});
  CHECK(Json::parse(R"(["r", "c"])").get<ChatMessage>() ==
        ChatMessage{.role = "r", .content = "c"});
  CHECK_THROWS_AS(Json::parse(R"({"role": "r"})").get<ChatMessage>(), Json::exception);
}

TEST_CASE("openrouter::ChatResponse reads as serde does") {
  const auto read = Json::parse(R"({"reply": "x", "usage": {"total_tokens": 3},
      "failures": [{"task": "t", "kind": "config", "message": "m"}]})")
                        .get<ChatResponse>();
  CHECK(read.reply == "x");
  CHECK(read.generation_id == std::nullopt);
  CHECK(read.usage == Value::parse(R"({"total_tokens": 3})"));
  REQUIRE(read.failures.size() == 1);
  CHECK(std::holds_alternative<failure::GatewayError>(read.failures.front().value));
  CHECK_THROWS_AS(Json::parse(R"({"usage": null})").get<ChatResponse>(), Json::exception);
}

TEST_CASE("openrouter::a chat request is written field by field as upstream's struct is") {
  const EnvGuard clean({});
  OneRequest server(R"({"choices":[{"message":{"content":"ok"}}]})");
  boost::asio::io_context io;
  http::HeaderMap headers;
  headers.append("X-Title", "Eros");
  const auto client = OpenRouterClient::with_base_url("k", server.url("/chat"))
                          .with_openrouter_headers(std::move(headers));
  ChatRequest req;
  req.model = "m";
  req.messages = {{.role = "user", .content = "héllo \"x\"\n"}};
  req.temperature = 0.7F;
  req.max_tokens = 16;
  req.session_id = "s";
  const auto answer = run_embedding(io, client.execute(std::move(req)));
  REQUIRE(answer.has_value());
  const std::string raw = server.raw();
  CHECK(raw.starts_with("POST /chat HTTP/1.1\r\n"));
  CHECK(raw.find("authorization: Bearer k\r\n") != std::string::npos);
  CHECK(raw.find("x-title: Eros\r\n") != std::string::npos);
  CHECK(raw.find("authorization:") < raw.find("content-type: application/json\r\n"));
  CHECK(raw.ends_with("\r\n\r\n{\"model\":\"m\",\"messages\":[{\"role\":\"user\",\"content\":"
                      "\"héllo \\\"x\\\"\\n\"}],\"temperature\":0.7,\"max_tokens\":16,"
                      "\"session_id\":\"s\"}"));
}

TEST_CASE("openrouter::a custom provider's header replaces the authorization in its place") {
  const EnvGuard clean({});
  OneRequest server(R"({"choices":[{"message":{"content":"ok"}}]})");
  boost::asio::io_context io;
  http::HeaderMap headers;
  headers.append("X-Team", "companion");
  headers.append("Authorization", "Bearer mine");
  headers.append("X-Team", "again");
  std::unordered_map<std::string, provider::ProviderEndpoint> providers;
  provider::ProviderEndpoint venice;
  venice.base_url = server.url("/v1/chat");
  venice.api_key = "venice-key";
  venice.headers = std::move(headers);
  providers.emplace("venice", std::move(venice));
  const auto client =
      OpenRouterClient::with_base_url("k", "http://unused/").with_providers(std::move(providers));
  ChatRequest req;
  req.model = "m@venice";
  req.messages = {{.role = "user", .content = "hi"}};
  req.max_tokens = 16;
  req.user = "u";
  req.metadata = std::map<std::string, Value>{{"k", "v"}};
  req.session_id = "s";
  const auto answer = run_embedding(io, client.execute(std::move(req)));
  REQUIRE(answer.has_value());
  CHECK(answer->model == std::optional<std::string>{"m@venice"});
  const std::string raw = server.raw();
  CHECK(raw.find("Bearer venice-key") == std::string::npos);
  CHECK(raw.find("authorization: Bearer mine\r\n") != std::string::npos);
  // The header the request already held keeps its place; the rest follow in order.
  CHECK(raw.find("authorization:") < raw.find("x-team: companion\r\n"));
  CHECK(raw.find("x-team: companion\r\n") < raw.find("x-team: again\r\n"));
  CHECK(raw.find("x-team: again\r\n") < raw.find("content-type:"));
  CHECK(raw.ends_with("\r\n\r\n{\"model\":\"m\",\"messages\":[{\"role\":\"user\",\"content\":"
                      "\"hi\"}],\"temperature\":0.0,\"max_tokens\":16,\"user\":\"u\"}"));
}

TEST_CASE("openrouter::one client shared by many coroutines on four threads") {
  const EnvGuard clean({});
  constexpr std::size_t CALLS = 24;
  const FakeProvider fake{Value::parse(R"({"rules": []})")};
  boost::asio::thread_pool threads{4};
  {
    const auto client =
        OpenRouterClient::with_base_url("k", fake.base_url() + "/v1/chat/completions");
    std::vector<std::future<std::expected<ChatResponse, LlmError>>> answers;
    answers.reserve(CALLS);
    for (std::size_t i = 0; i < CALLS; ++i) {
      ChatRequest req;
      req.model = "m" + std::to_string(i);
      req.messages = {{.role = "user", .content = "call " + std::to_string(i)}};
      req.max_tokens = 8;
      answers.push_back(
          boost::asio::co_spawn(threads, client.execute(std::move(req)), boost::asio::use_future));
    }
    for (std::size_t i = 0; i < CALLS; ++i) {
      const auto answer = answers[i].get();
      REQUIRE(answer.has_value());
      CHECK(answer->reply == "echo: call " + std::to_string(i));
      CHECK(answer->served_hop == std::optional<std::string>{"m" + std::to_string(i)});
    }
  }
  threads.join();
  CHECK(fake.requests().size() == CALLS);
}

} // namespace eros::llm::openrouter
