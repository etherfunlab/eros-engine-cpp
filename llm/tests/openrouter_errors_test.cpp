// SPDX-License-Identifier: MIT
// Unit tests of the provider error items that only the network reaches: the crate-private
// constants, `mid_stream_error_body` and `decode_or_api_error`. Everything else in
// `openrouter_errors` is checked by the `openrouter_errors` goldens.

#include "openrouter_internal.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <variant>

namespace eros::llm::openrouter {

namespace {

// The `Provider` body of an error, or an empty one for any other variant.
std::string provider_message(const error::LlmError& e) {
  const auto* provider = std::get_if<error::LlmError::Provider>(&e.value);
  return provider != nullptr ? provider->_0.message : std::string{"<not a Provider error>"};
}

} // namespace

TEST_CASE("openrouter::the timeouts are upstream's constants") {
  REQUIRE(CONNECT_TIMEOUT == std::chrono::seconds(5));
  REQUIRE(POOL_IDLE_TIMEOUT == std::chrono::seconds(300));
  REQUIRE(STREAM_IDLE_TIMEOUT == std::chrono::seconds(45));
  REQUIRE(ERROR_PREVIEW_MAX == 200);
}

TEST_CASE("openrouter::body_preview_caps_and_flattens") {
  REQUIRE(body_preview("  hi\nthere\r ") == "hi\\nthere");
  const std::string out = body_preview(std::string(ERROR_PREVIEW_MAX + 50, 'x'));
  REQUIRE(out == std::string(ERROR_PREVIEW_MAX, 'x') + "…");
}

TEST_CASE("openrouter::mid_stream_error_message_keeps_a_marker_and_the_code") {
  // The marker is the only thing separating "the provider died mid-stream" from "the provider
  // returned an error envelope with a 200 and nothing was sent".
  const core::Value code = 529;
  const ParsedErrorBody body = mid_stream_error_body(&code, "Overloaded");
  REQUIRE(to_string(body) == "mid-stream error: code=529: Overloaded");
  REQUIRE(body.code == "529");
  REQUIRE(body.error_type == std::nullopt);
  REQUIRE(body.provider_code == std::nullopt);
}

TEST_CASE("openrouter::mid_stream_error_message_with_no_code") {
  const ParsedErrorBody body = mid_stream_error_body(nullptr, "provider blew up");
  REQUIRE(to_string(body) == "mid-stream error: code=?: provider blew up");
  REQUIRE(body.code == std::nullopt);
}

TEST_CASE("openrouter::mid_stream_error_body renders a string code as JSON and bounds the line") {
  const core::Value code = "upstream_error";
  REQUIRE(mid_stream_error_body(&code, "a\nb").message ==
          "mid-stream error: code=\"upstream_error\": a\\nb");
  const std::string prefix = "mid-stream error: code=\"upstream_error\": ";
  REQUIRE(mid_stream_error_body(&code, std::string(300, 'm')).message ==
          prefix + std::string(ERROR_PREVIEW_MAX - prefix.size(), 'm') + "…");
}

TEST_CASE("openrouter::decode_or_api_error_surfaces_embedded_error") {
  // A 200 body that is really an error envelope is a Provider error, not a bare Decode.
  const core::json::DecodeError no_choices{
      .message = "missing field `choices`",
      .line = 1,
      .column = 40,
  };
  const std::string envelope = R"({"error":{"code":400,"message":"bad request"}})";
  const error::LlmError api = decode_or_api_error(envelope, no_choices);
  REQUIRE(provider_message(api) == "openrouter 200 error body: code=400: bad request");
  // A `null` error is still an `error` key.
  REQUIRE(provider_message(decode_or_api_error(R"({"error":null})", no_choices)) ==
          "openrouter 200 error body: " + parse_error_body(R"({"error":null})").message);
  // Junk stays a Decode error, which carries the position and no body.
  const error::LlmError junk = decode_or_api_error("not json at all", no_choices);
  const auto* decode = std::get_if<error::LlmError::Decode>(&junk.value);
  REQUIRE(decode != nullptr);
  REQUIRE(decode->_0 == no_choices);
  // A body without an `error` key, and one that is no object, stay Decode errors.
  REQUIRE(std::holds_alternative<error::LlmError::Decode>(
      decode_or_api_error(R"({"choices":[]})", no_choices).value));
  REQUIRE(std::holds_alternative<error::LlmError::Decode>(
      decode_or_api_error(R"(["error"])", no_choices).value));
}

} // namespace eros::llm::openrouter
