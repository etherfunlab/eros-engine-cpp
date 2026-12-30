// SPDX-License-Identifier: MIT
#include "openrouter_internal.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::llm::openrouter {

namespace {

using core::Value;
using core::json::JsonReader;

// What `parse_error_body` reads from an envelope. serde reads `Option<T>` fields: `null` is none.
struct ErrBody {
  // `error.code`, any JSON value.
  std::optional<Value> code;
  std::optional<std::string> message;
  // The OpenAI-compatible family name (Venice), `type` on the wire.
  std::optional<std::string> ty;
  std::optional<Value> metadata;
};

std::optional<Value> read_optional_value(JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return reader.read_value();
}

std::optional<std::string> read_optional_string(JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return reader.read_string();
}

// `ErrBody`, which serde reads from a map or, field by field, from a sequence. It is read out of
// the buffer an untagged enum makes of its input, so a field it does not know is read, strictly,
// and dropped, and a repeated field is an error.
ErrBody read_err_body(JsonReader& reader) {
  ErrBody body;
  if (reader.begin_struct("struct ErrBody")) {
    bool code = false;
    bool message = false;
    bool ty = false;
    bool metadata = false;
    const auto once = [&reader](bool& seen, std::string_view field) {
      if (seen) {
        reader.duplicate_field(field);
      }
      seen = true;
    };
    while (const auto key = reader.next_key()) {
      if (*key == "code") {
        once(code, "code");
        body.code = read_optional_value(reader);
      } else if (*key == "message") {
        once(message, "message");
        body.message = read_optional_string(reader);
      } else if (*key == "type") {
        once(ty, "type");
        body.ty = read_optional_string(reader);
      } else if (*key == "metadata") {
        once(metadata, "metadata");
        body.metadata = read_optional_value(reader);
      } else {
        reader.read_value();
      }
    }
    return body;
  }
  if (!reader.next_element()) {
    return body;
  }
  body.code = read_optional_value(reader);
  if (!reader.next_element()) {
    return body;
  }
  body.message = read_optional_string(reader);
  if (!reader.next_element()) {
    return body;
  }
  body.ty = read_optional_string(reader);
  if (!reader.next_element()) {
    return body;
  }
  body.metadata = read_optional_value(reader);
  reader.end_array();
  return body;
}

// `ErrField`, untagged: Venice's bare string, or the envelope body.
ErrBody read_err_field(JsonReader& reader) {
  const auto first = reader.peek_value();
  if (first == '"') {
    ErrBody body;
    body.message = reader.read_string();
    return body;
  }
  if (first == '{' || first == '[') {
    return read_err_body(reader);
  }
  reader.fail("data did not match any variant of untagged enum ErrField");
}

// `Env`: `{"error": ErrField}`, which serde also reads from a sequence of its one field.
ErrBody read_env(JsonReader& reader) {
  if (reader.begin_struct("struct Env")) {
    std::optional<ErrBody> error;
    while (const auto key = reader.next_key()) {
      if (*key == "error") {
        if (error) {
          reader.duplicate_field("error");
        }
        error = read_err_field(reader);
      } else {
        reader.skip_value();
      }
    }
    if (!error) {
      reader.missing_field("error");
    }
    return *std::move(error);
  }
  if (!reader.next_element()) {
    reader.invalid_length(0, "struct Env with 1 element");
  }
  ErrBody body = read_err_field(reader);
  reader.end_array();
  return body;
}

// `metadata[key]` when `metadata` is an object holding a string there.
std::optional<std::string> metadata_string(const Value* metadata, std::string_view key) {
  if (metadata == nullptr) {
    return std::nullopt;
  }
  const Value* field = core::detail::find_field(*metadata, key);
  if (field == nullptr || !field->is_string()) {
    return std::nullopt;
  }
  return field->get<std::string>();
}

} // namespace

std::string body_preview(std::string_view s) {
  std::string flat;
  for (const char c : core::trim(s)) {
    if (c == '\r') {
      flat += "\\r";
    } else if (c == '\n') {
      flat += "\\n";
    } else {
      flat += c;
    }
  }
  if (core::char_count(flat) <= ERROR_PREVIEW_MAX) {
    return flat;
  }
  std::size_t end = 0;
  for (std::size_t kept = 0; kept < ERROR_PREVIEW_MAX; ++kept) {
    core::next_char(flat, end);
  }
  return flat.substr(0, end) + "…";
}

std::optional<std::uint32_t> retry_after_secs(const http::HeaderMap& headers) {
  const std::string* value = headers.get("retry-after");
  if (value == nullptr) {
    return std::nullopt;
  }
  // `HeaderValue::to_str`: visible ASCII and tab only.
  if (!std::ranges::all_of(*value, [](char c) {
        const auto b = static_cast<unsigned char>(c);
        return (b >= 32 && b < 127) || b == '\t';
      })) {
    return std::nullopt;
  }
  // `u32::from_str`: an optional `+`, then digits that fit.
  std::string_view digits = core::trim(*value);
  if (digits.starts_with('+')) {
    digits.remove_prefix(1);
  }
  if (digits.empty()) {
    return std::nullopt;
  }
  std::uint64_t seconds = 0;
  for (const char c : digits) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    seconds = (seconds * 10) + static_cast<std::uint64_t>(c - '0');
    if (seconds > std::numeric_limits<std::uint32_t>::max()) {
      return std::nullopt;
    }
  }
  return static_cast<std::uint32_t>(seconds);
}

ParsedErrorBody ParsedErrorBody::message_only(std::string_view s) {
  return ParsedErrorBody{.message = std::string{s}};
}

std::string to_string(const ParsedErrorBody& body) { return body.message; }

ParsedErrorBody parse_error_body(std::string_view raw) {
  auto env = core::json::from_str<ErrBody>(raw, read_env);
  if (!env) {
    return ParsedErrorBody{.message = body_preview(raw)};
  }
  ErrBody& body = *env;

  std::optional<std::string> code;
  if (body.code) {
    code = core::json::value_text(*body.code);
  }
  const Value* metadata = body.metadata ? &*body.metadata : nullptr;
  std::optional<std::string> error_type = metadata_string(metadata, "error_type");
  if (!error_type) {
    error_type = body.ty;
  }
  std::optional<std::string> provider_code = metadata_string(metadata, "provider_code");

  // Assemble the human-readable parts, then run the whole string through `body_preview` once.
  // `provider_name` and `reasons` are provider-controlled and could carry newlines or be
  // arbitrarily long, so the single final flatten and cap is what keeps every field bounded and on
  // one line. `flagged_input` is the user's own prompt excerpt and is never read.
  std::string out = "code=" + code.value_or("?") + ": " + body.message.value_or("");
  if (const auto provider_name = metadata_string(metadata, "provider_name")) {
    out += " [provider=" + *provider_name + "]";
  }
  if (metadata != nullptr) {
    const Value* reasons = core::detail::find_field(*metadata, "reasons");
    if (reasons != nullptr && reasons->is_array()) {
      std::string joined;
      bool any = false;
      for (const Value& reason : *reasons) {
        if (reason.is_string()) {
          joined += (any ? "," : "") + reason.get<std::string>();
          any = true;
        }
      }
      if (any) {
        out += " [moderation_reasons=" + joined + "]";
      }
    }
  }
  return ParsedErrorBody{
      .code = std::move(code),
      .error_type = std::move(error_type),
      .provider_code = std::move(provider_code),
      .message = body_preview(out),
  };
}

error::LlmError decode_or_api_error(std::string_view body, core::json::DecodeError err) {
  const auto parsed = core::json::parse_value(body);
  if (parsed && parsed->is_object() && parsed->contains("error")) {
    const std::string message = "openrouter 200 error body: " + to_string(parse_error_body(body));
    return error::LlmError{error::LlmError::Provider{ParsedErrorBody::message_only(message)}};
  }
  return error::LlmError{error::LlmError::Decode{std::move(err)}};
}

ParsedErrorBody mid_stream_error_body(const Value* code, std::string_view message) {
  std::optional<std::string> code_text;
  if (code != nullptr) {
    code_text = core::json::value_text(*code);
  }
  const std::string text =
      "mid-stream error: code=" + code_text.value_or("?") + ": " + std::string{message};
  return ParsedErrorBody{
      .code = std::move(code_text),
      .message = body_preview(text),
  };
}

} // namespace eros::llm::openrouter
