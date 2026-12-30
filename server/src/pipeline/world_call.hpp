// SPDX-License-Identifier: MIT
#pragma once

// What the calls of the world system share: the request of a section, the call with its audit row,
// and the errors of a round, which upstream passes on as text.

#include "app_state.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::pipeline::world {

// `.map_err(|e| format!("<what>: {e}"))` of a repository call.
template <class T>
std::expected<T, std::string> named(std::string_view what, std::expected<T, store::Error> result) {
  return std::move(result).transform_error([what](const store::Error& error) {
    return std::format("{}: {}", what, store::to_string(error));
  });
}

// The request of one world section: its prompt as the system message, `payload` as the user's, and
// `audit_user` as the provider's `user`.
template <class Resolved>
llm::openrouter::ChatRequest world_request(const Resolved& resolved, std::string prompt,
                                           std::string_view task, std::string_view audit_user,
                                           std::string payload) {
  llm::openrouter::ChatRequest request;
  request.model = resolved.model;
  request.fallback_model = resolved.fallback_model;
  request.messages.push_back({.role = "system", .content = std::move(prompt)});
  request.messages.push_back({.role = "user", .content = std::move(payload)});
  request.temperature = static_cast<float>(resolved.temperature);
  request.max_tokens = resolved.max_tokens;
  request.sampling = resolved.sampling;
  request.user = audit_user;
  request.task = task;
  return request;
}

// The reply to `request`, its generation recorded without a session; the error is
// `<task> LLM call failed: <why>`.
boost::asio::awaitable<std::expected<std::string, std::string>>
complete(AppState state, llm::openrouter::ChatRequest request);

// `serde_json::from_value::<T>(value).ok()`.
template <class T>
std::optional<T> from_value(const core::Value& value, T (*read)(core::json::JsonReader&)) {
  auto out = core::json::from_str(core::json::value_text(value), read);
  return out ? std::optional{std::move(*out)} : std::nullopt;
}

} // namespace eros::server::pipeline::world
