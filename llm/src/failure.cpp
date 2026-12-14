// SPDX-License-Identifier: MIT
#include "eros/llm/failure.hpp"

#include "eros/llm/error.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::llm::failure {

namespace {

using core::Json;
using core::detail::Fields;
using core::detail::read_struct;

constexpr auto GATEWAY_KIND_WIRE = std::to_array<core::Wire<GatewayKind>>({
    {GatewayKind::OpenTimeout, "open_timeout"},
    {GatewayKind::TotalTimeout, "total_timeout"},
    {GatewayKind::IdleTimeout, "idle_timeout"},
    {GatewayKind::Transport, "transport"},
    {GatewayKind::Decode, "decode"},
    {GatewayKind::Config, "config"},
    {GatewayKind::ChainExhausted, "chain_exhausted"},
});

AttemptFailure gateway_failure(std::string_view task, std::string_view model, GatewayKind kind,
                               std::string message) {
  GatewayError gateway{
      .task = std::string{task},
      .model = std::string{model},
      .kind = kind,
      .message = std::move(message),
  };
  return AttemptFailure{std::move(gateway)};
}

AttemptFailure upstream_failure(std::string_view task, std::string_view model,
                                std::uint16_t http_status, const openrouter::ParsedErrorBody& body,
                                std::optional<std::uint32_t> retry_after) {
  UpstreamAttempt attempt{
      .task = std::string{task},
      .model = std::string{model},
      .http_status = http_status,
      .provider_code = body.code,
      .error_type = body.error_type,
      .upstream_provider_code = body.provider_code,
      .retry_after_s = retry_after,
      .message = body.message,
  };
  return AttemptFailure{std::move(attempt)};
}

// `j` read as a `T`, or nothing when serde refuses it.
template <class T> std::optional<T> try_read(const Json& j) {
  try {
    return j.get<T>();
  } catch (const Json::exception&) {
    return std::nullopt;
  }
}

} // namespace

void to_json(Json& j, GatewayKind value) { core::enum_to_json(j, value, GATEWAY_KIND_WIRE); }

void from_json(const Json& j, GatewayKind& value) {
  core::enum_from_json(j, value, GATEWAY_KIND_WIRE);
}

void to_json(Json& j, const UpstreamAttempt& value) {
  j = Json::object();
  j["task"] = value.task;
  j["model"] = value.model;
  j["http_status"] = value.http_status;
  core::detail::put_optional(j, "provider_code", value.provider_code);
  core::detail::put_optional(j, "error_type", value.error_type);
  core::detail::put_optional(j, "upstream_provider_code", value.upstream_provider_code);
  core::detail::put_optional(j, "retry_after_s", value.retry_after_s);
  j["message"] = value.message;
}

void from_json(const Json& j, UpstreamAttempt& value) {
  value = read_struct(j, [](Fields& fields) {
    return UpstreamAttempt{
        .task = fields.required<std::string>("task"),
        .model = fields.required<std::string>("model"),
        .http_status = fields.required<std::uint16_t>("http_status"),
        .provider_code = fields.defaulted_option<std::string>("provider_code"),
        .error_type = fields.defaulted_option<std::string>("error_type"),
        .upstream_provider_code = fields.defaulted_option<std::string>("upstream_provider_code"),
        .retry_after_s = fields.defaulted_option<std::uint32_t>("retry_after_s"),
        .message = fields.required<std::string>("message"),
    };
  });
}

void to_json(Json& j, const GatewayError& value) {
  j = Json::object();
  j["task"] = value.task;
  core::detail::put_optional(j, "model", value.model);
  j["kind"] = value.kind;
  j["message"] = value.message;
}

void from_json(const Json& j, GatewayError& value) {
  value = read_struct(j, [](Fields& fields) {
    return GatewayError{
        .task = fields.required<std::string>("task"),
        .model = fields.defaulted_option<std::string>("model"),
        .kind = fields.required<GatewayKind>("kind"),
        .message = fields.required<std::string>("message"),
    };
  });
}

void to_json(Json& j, const AttemptFailure& value) {
  std::visit([&j](const auto& failure) { j = failure; }, value.value);
}

// Untagged: the variants are tried in order and the first that reads wins.
void from_json(const Json& j, AttemptFailure& value) {
  if (auto upstream = try_read<UpstreamAttempt>(j)) {
    value = AttemptFailure{std::move(*upstream)};
    return;
  }
  if (auto gateway = try_read<GatewayError>(j)) {
    value = AttemptFailure{std::move(*gateway)};
    return;
  }
  core::detail::bad_value(j, "data did not match any variant of untagged enum AttemptFailure");
}

bool is_upstream_status(std::uint16_t status) { return status >= 500 && status < 600; }

bool is_retryable_status(std::uint16_t status) {
  return is_upstream_status(status) || status == 408 || status == 429;
}

std::uint16_t response_status_for(const AttemptFailure& f) {
  struct Status {
    std::uint16_t operator()(const UpstreamAttempt& attempt) const {
      return attempt.http_status >= 400 ? attempt.http_status : std::uint16_t{502};
    }
    std::uint16_t operator()(const GatewayError& gateway) const {
      switch (gateway.kind) {
      case GatewayKind::OpenTimeout:
      case GatewayKind::TotalTimeout:
      case GatewayKind::IdleTimeout:
        return 504;
      case GatewayKind::Transport:
      case GatewayKind::Decode:
      case GatewayKind::Config:
      case GatewayKind::ChainExhausted:
        break;
      }
      return 502;
    }
  };
  return std::visit(Status{}, f.value);
}

std::string to_string(const AttemptFailure& f) {
  return std::visit([](const auto& failure) { return failure.message; }, f.value);
}

AttemptFailure AttemptFailure::from_llm_error(std::string_view task, std::string_view model,
                                              const error::LlmError& e) {
  using error::LlmError;
  struct Classify {
    std::string_view task;
    std::string_view model;
    const LlmError& error;

    // The failure of the gateway layer, whose message is the error's own text.
    [[nodiscard]] AttemptFailure gateway(GatewayKind kind) const {
      return gateway_failure(task, model, kind, to_string(error));
    }

    AttemptFailure operator()(const LlmError::Status& status) const {
      return upstream_failure(task, model, status._0, status._1, status._2);
    }
    // A 200 body that carried an error envelope, or a stream that ended with finish_reason=error:
    // the provider spoke, the status line just was not where it said so.
    AttemptFailure operator()(const LlmError::Provider& provider) const {
      return upstream_failure(task, model, 200, provider._0, std::nullopt);
    }
    AttemptFailure operator()(const LlmError::Stream& stream) const {
      if (stream._0.contains(openrouter::STREAM_IDLE_TIMEOUT_MSG)) {
        return gateway(GatewayKind::IdleTimeout);
      }
      return gateway(GatewayKind::Transport);
    }
    AttemptFailure operator()(const LlmError::Http& /*http*/) const {
      return gateway(GatewayKind::Transport);
    }
    // `StreamParse` carries up to 256 raw bytes of the `data:` frame that failed to decode: it can
    // hold generated reply text, and on an echoing provider, the user's own prompt. The payload
    // stays in the log; the recorded message says only what broke.
    AttemptFailure operator()(const LlmError::StreamParse& /*streamparse*/) const {
      return gateway_failure(task, model, GatewayKind::Decode,
                             "openrouter stream parse error: undecodable delta envelope");
    }
    AttemptFailure operator()(const LlmError::Decode& /*decode*/) const {
      return gateway(GatewayKind::Decode);
    }
    AttemptFailure operator()(const LlmError::Config& /*config*/) const {
      return gateway(GatewayKind::Config);
    }
    AttemptFailure operator()(const LlmError::TomlDecode& /*tomldecode*/) const {
      return gateway(GatewayKind::Config);
    }
    AttemptFailure operator()(const LlmError::Io& /*io*/) const {
      return gateway(GatewayKind::Config);
    }
    // A garble is a content verdict; `should_record` keeps it out of the columns.
    AttemptFailure operator()(const LlmError::Garbled& /*garbled*/) const {
      return gateway(GatewayKind::Decode);
    }
    AttemptFailure operator()(const LlmError::Chain& chain) const {
      if (chain.failures.empty()) {
        return gateway(GatewayKind::ChainExhausted);
      }
      return chain.failures.back();
    }
  };
  return std::visit(Classify{.task = task, .model = model, .error = e}, e.value);
}

bool AttemptFailure::should_record(const error::LlmError& e) {
  return !std::holds_alternative<error::LlmError::Garbled>(e.value);
}

} // namespace eros::llm::failure
