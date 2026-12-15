// SPDX-License-Identifier: MIT
#pragma once

// Crate-wide error type for the LLM and embedding HTTP clients and the TOML config loader.

#include "eros/core/json_error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/http_error.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace eros::llm::error {

struct LlmError {
  // `http transport error: {0}`.
  struct Http {
    http::HttpError _0;
  };
  // `non-success status {0}: {1}`; `_2` is the `Retry-After` in seconds when the provider sent
  // one: recorded and passed downstream, never acted on.
  struct Status {
    std::uint16_t _0;
    openrouter::ParsedErrorBody _1;
    std::optional<std::uint32_t> _2;
  };
  // `response decode error: {0}`.
  struct Decode {
    core::json::DecodeError _0;
  };
  // `toml parse error: {0}`; the text is the TOML library's message.
  struct TomlDecode {
    std::string _0;
  };
  // `io error: {0}`; the text is the I/O error's message.
  struct Io {
    std::string _0;
  };
  // `config error: {0}`.
  struct Config {
    std::string _0;
  };
  // `provider error: {0}`.
  struct Provider {
    openrouter::ParsedErrorBody _0;
  };
  // A mid-stream parse failure (a `data:` line that did not decode as an OpenRouter-compatible
  // delta envelope); the string is the raw payload trimmed to a size fit for logs.
  // `openrouter stream parse error: {0}`.
  struct StreamParse {
    std::string _0;
  };
  // A transport-level interruption while reading the SSE body (connection reset, TLS error after
  // the response headers arrived). `openrouter stream transport error: {0}`.
  struct Stream {
    std::string _0;
  };
  // A completion that came back as byte-level-BPE garble. Carries the model id, the raw text (so
  // the candidate walk can repair it as a last resort once the chain is exhausted) and the
  // upstream `finish_reason`, so that a safety signal survives the salvage.
  struct Garbled {
    std::string model;
    std::string raw;
    std::optional<std::string> finish_reason;
  };
  // Every candidate in the chain failed; carries the whole walk. Its text names the count and the
  // last failure.
  struct Chain {
    std::vector<failure::AttemptFailure> failures;
  };

  std::variant<Http, Status, Decode, TomlDecode, Io, Config, Provider, StreamParse, Stream, Garbled,
               Chain>
      value;
};

// The text of the error, as the `#[error]` strings write it.
std::string to_string(const LlmError& e);

} // namespace eros::llm::error

namespace eros::llm {
using error::LlmError;
} // namespace eros::llm
