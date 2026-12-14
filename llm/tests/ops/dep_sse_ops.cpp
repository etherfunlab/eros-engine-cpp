// SPDX-License-Identifier: MIT
// `dep.sse.parse`: eventsource-stream 0.2.3's behaviour, as `sse::EventStream` reads it. The input
// and the answer are described in `tools/llm-golden/src/ops/dep_sse.rs`.

#include "sse.hpp"

#include "support/golden_runner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Value;

// The text of the transport error the Rust op injects, and the crate's wrapper around it.
constexpr const char* TRANSPORT_ERROR = "Transport error: connection reset by peer";

std::string chunk_bytes(const Value& chunk) {
  if (chunk.is_string()) {
    return chunk.get<std::string>();
  }
  return decode_base64(chunk.at("b64").get_ref<const std::string&>());
}

// A `Duration` of whole milliseconds as `{"secs", "nanos"}`; `golden_duration` takes nanoseconds,
// which cannot hold the largest retry.
Value retry_json(const std::optional<std::chrono::milliseconds>& retry) {
  if (!retry) {
    return nullptr;
  }
  const auto millis = retry->count();
  return Value::object({{"secs", millis / 1000}, {"nanos", (millis % 1000) * 1'000'000}});
}

Value event_json(const detail::sse::Event& event) {
  const Value retry = retry_json(event.retry);
  return Value::object(
      {{"event", event.event}, {"data", event.data}, {"id", event.id}, {"retry", retry}});
}

void append(Value& answer, std::vector<std::expected<detail::sse::Event, std::string>> items) {
  for (auto& item : items) {
    answer.push_back(item ? Value::object({{"event", event_json(*item)}})
                          : Value::object({{"error", item.error()}}));
  }
}

Value parse(const Value& input) {
  const auto& chunks = input.at("chunks");
  std::optional<std::size_t> error_after;
  if (input.contains("transport_error_after")) {
    error_after = input.at("transport_error_after").get<std::size_t>();
  }
  detail::sse::EventStream stream;
  Value answer = Value::array();
  try {
    for (std::size_t i = 0; i < chunks.size(); ++i) {
      if (error_after == i) {
        answer.push_back(Value::object({{"error", TRANSPORT_ERROR}}));
      }
      append(answer, stream.push(chunk_bytes(chunks.at(i))));
    }
    if (error_after == chunks.size()) {
      answer.push_back(Value::object({{"error", TRANSPORT_ERROR}}));
    }
    append(answer, stream.finish());
  } catch (const std::logic_error& panic) {
    answer.push_back(Value::object({{"panic", std::string{panic.what()}}}));
  }
  return answer;
}

OpTable dep_sse_ops() {
  OpTable ops;
  ops["dep.sse.parse"] = [](const Value& input, CaseContext&) { return ok(parse(input)); };
  return ops;
}

} // namespace

TEST_CASE("golden::dep_sse") { run_area("dep_sse", dep_sse_ops()); }

} // namespace eros::llm::testing
