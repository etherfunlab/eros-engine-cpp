// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `byoc.rs`, bring your own character: the admission of a caller, the ticket `init`
// signs for a new instance's key, and opening a sealed `eros-character` card under that key.
//
// No error built here quotes the sealed string, the key or any card text.

#include "app_state.hpp"
#include "error.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/message.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

namespace eros::server::byoc {

// The request header carrying the deployment's caller secret.
inline constexpr std::string_view CALLER_SECRET_HEADER = "x-byoc-caller-secret";

// The longest card plaintext accepted.
inline constexpr std::size_t MAX_PLAINTEXT_LEN = 65'536;

// base64url, no padding written, any or none read.
std::string b64_encode(std::span<const std::uint8_t> bytes);
std::optional<std::string> b64_decode(std::string_view text);

// `admit`: the key the caller presented, which signs its tickets, or 403 `byoc_forbidden`.
std::expected<std::string_view, AppError> admit(std::span<const std::string_view> keys,
                                                const boost::beast::http::request_header<>& head);

// `unsupported`: 400 `byoc_unsupported` for a route that cannot serve a BYOC instance.
AppError unsupported(std::string_view route);

// `mint_key`: 32 bytes of OpenSSL's generator for secrets; throws when it has none to give.
std::array<std::uint8_t, 32> mint_key();

// `ticket`: HMAC-SHA256 under `secret` over `"eros-byoc-init-v1"`, the user's 16 bytes and `key`.
std::array<std::uint8_t, 32> ticket(std::string_view secret, const core::Uuid& user_id,
                                    std::span<const std::uint8_t> key);

// `verify_ticket`, compared in constant time.
bool verify_ticket(std::string_view secret, const core::Uuid& user_id,
                   std::span<const std::uint8_t> key, std::span<const std::uint8_t> presented);

// `Card`: the four genome fields of an opened card.
struct Card {
  std::string name;
  std::string system_prompt;
  std::optional<std::string> tip_personality;
  core::Value art_metadata;
};

// `parse_card_v1`: the card `plaintext` holds. The error is one of a few fixed texts.
std::expected<Card, std::string_view> parse_card_v1(std::string_view plaintext);

// aes-gcm's `Aes256Gcm::decrypt` without associated data: the plaintext of `sealed`, a ciphertext
// and its 16-byte tag. None when they do not open, or `key` is not 32 bytes or `nonce` not 12.
std::optional<std::string> aes_256_gcm_open(std::span<const std::uint8_t> key,
                                            std::string_view nonce, std::string_view sealed);

// `open_card`: the card in `sealed`, base64url of a nonce, a ciphertext and its tag. 400
// `invalid_payload` for a malformed string or card, 403 `byoc_card_rejected` when `key` does not
// open it.
std::expected<Card, AppError> open_card(std::span<const std::uint8_t> key, std::string_view sealed);

// `LoadedInstance`: what a session's instance is, a genome persona ready for a turn or a BYOC
// instance that needs its card first.
struct LoadedInstance {
  std::variant<core::CompanionPersona, store::repo::persona::ByocInstance> value;

  // The BYOC instance, or null for a genome one.
  [[nodiscard]] const store::repo::persona::ByocInstance* byoc() const {
    return std::get_if<store::repo::persona::ByocInstance>(&value);
  }
  [[nodiscard]] core::Uuid owner_uid() const;

  // `into_persona`: the persona a turn runs with. A genome instance takes no card, a BYOC instance
  // exactly one, opened under its own key; 400 `invalid_payload` otherwise.
  std::expected<core::CompanionPersona, AppError>
  into_persona(const std::optional<std::string>& character) &&;
};

// `load_instance`: the active instance of either kind; none for an archived one or an unknown id.
boost::asio::awaitable<std::expected<std::optional<LoadedInstance>, AppError>>
load_instance(AppState state, core::Uuid instance_id);

} // namespace eros::server::byoc
