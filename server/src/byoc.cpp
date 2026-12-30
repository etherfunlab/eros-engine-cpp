// SPDX-License-Identifier: MIT
#include "byoc.hpp"

#include "byok.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"

#include <boost/asio/awaitable.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <format>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::byoc {

namespace {

namespace asio = boost::asio;
namespace persona = store::repo::persona;

// The longest sealed string accepted.
constexpr std::size_t MAX_SEALED_LEN = 98'304;
constexpr std::size_t KEY_LEN = 32;
constexpr std::size_t NONCE_LEN = 12;
constexpr std::size_t TAG_LEN = 16;
// What a ticket signs before the user and the key.
constexpr std::string_view TICKET_CONTEXT = "eros-byoc-init-v1";

constexpr std::array<std::string_view, 13> SPEC_VERSIONS{
    "1",     "1.1",   "1.2", "1.3",   "1.4",   "1.5",   "1.6",
    "1.6.1", "1.6.2", "1.7", "1.7.1", "1.7.2", "1.7.3",
};

AppError invalid_payload(std::string message) {
  return byok::pre_error(400, "invalid_payload", std::move(message));
}

AppError forbidden(std::string_view message) {
  return byok::pre_error(403, "byoc_forbidden", std::string{message});
}

std::string_view chars_of(std::span<const std::uint8_t> bytes) {
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
unsigned char* bytes_of(std::string& text) { return reinterpret_cast<unsigned char*>(text.data()); }
const unsigned char* bytes_of(std::string_view text) {
  return reinterpret_cast<const unsigned char*>(text.data());
}

// `Map::get(key)`.
const core::Value* get(const core::Value& object, std::string_view key) {
  const auto found = object.find(key);
  return found == object.end() ? nullptr : &*found;
}

// `Value::as_str`.
const std::string* as_str(const core::Value* value) {
  return value == nullptr ? nullptr : value->get_ptr<const std::string*>();
}

// The string `field` of `data`, unless it is blank.
const std::string* non_blank(const core::Value& data, std::string_view field) {
  const std::string* text = as_str(get(data, field));
  return text == nullptr || core::trim(*text).empty() ? nullptr : text;
}

// Whether every key of `object` is one of `known`.
bool only_keys(const core::Value& object, std::span<const std::string_view> known) {
  return std::ranges::all_of(
      object.get_ref<const core::Value::object_t&>(),
      [known](const auto& member) { return std::ranges::contains(known, member.first); });
}

} // namespace

std::string b64_encode(std::span<const std::uint8_t> bytes) {
  return core::base64::encode(chars_of(bytes), core::base64::URL_SAFE_ANY_PAD);
}

std::optional<std::string> b64_decode(std::string_view text) {
  auto bytes = core::base64::decode(text, core::base64::URL_SAFE_ANY_PAD);
  return bytes ? std::optional(std::move(*bytes)) : std::nullopt;
}

std::expected<std::string_view, AppError> admit(std::span<const std::string_view> keys,
                                                const boost::beast::http::request_header<>& head) {
  if (keys.empty()) {
    return std::unexpected(forbidden("byoc is not enabled on this deployment"));
  }
  const auto found = head.find(CALLER_SECRET_HEADER);
  std::string_view sent;
  if (found != head.end()) {
    sent = found->value();
  }
  const auto key = byok::admitted_key(keys, sent);
  if (!key) {
    return std::unexpected(forbidden("byoc caller secret missing or wrong"));
  }
  return *key;
}

AppError unsupported(std::string_view route) {
  return byok::pre_error(400, "byoc_unsupported",
                         std::format("{} does not serve a BYOC instance", route));
}

std::array<std::uint8_t, 32> mint_key() {
  std::array<std::uint8_t, 32> key{};
  if (RAND_priv_bytes(key.data(), static_cast<int>(key.size())) != 1) {
    throw std::runtime_error("no random bytes for a key");
  }
  return key;
}

std::array<std::uint8_t, 32> ticket(std::string_view secret, const core::Uuid& user_id,
                                    std::span<const std::uint8_t> key) {
  std::string message{TICKET_CONTEXT};
  message += chars_of(user_id.as_bytes());
  message += chars_of(key);
  std::array<std::uint8_t, 32> tag{};
  if (HMAC(EVP_sha256(), secret.data(), static_cast<int>(secret.size()), bytes_of(message),
           message.size(), tag.data(), nullptr) == nullptr) {
    throw std::runtime_error("HMAC-SHA256 failed");
  }
  return tag;
}

bool verify_ticket(std::string_view secret, const core::Uuid& user_id,
                   std::span<const std::uint8_t> key, std::span<const std::uint8_t> presented) {
  const auto expected = ticket(secret, user_id, key);
  return presented.size() == expected.size() &&
         CRYPTO_memcmp(expected.data(), presented.data(), expected.size()) == 0;
}

std::expected<Card, std::string_view> parse_card_v1(std::string_view plaintext) {
  const auto doc = core::json::parse_value_slice(plaintext);
  if (!doc) {
    return std::unexpected("not valid JSON");
  }
  if (!doc->is_object()) {
    return std::unexpected("not a JSON object");
  }
  if (const std::string* spec = as_str(get(*doc, "spec"));
      spec == nullptr || *spec != "eros-character") {
    return std::unexpected("spec must be \"eros-character\"");
  }
  if (const std::string* version = as_str(get(*doc, "spec_version"));
      version == nullptr || !std::ranges::contains(SPEC_VERSIONS, *version)) {
    return std::unexpected("unsupported spec_version");
  }
  static constexpr std::array<std::string_view, 3> kTopLevel{"spec", "spec_version", "data"};
  if (!only_keys(*doc, kTopLevel)) {
    return std::unexpected("unknown top-level field");
  }
  const core::Value* data = get(*doc, "data");
  if (data == nullptr || !data->is_object()) {
    return std::unexpected("data must be an object");
  }
  static constexpr std::array<std::string_view, 4> kData{"name", "system_prompt", "tip_personality",
                                                         "art_metadata"};
  if (!only_keys(*data, kData)) {
    return std::unexpected("unknown field in data");
  }
  const std::string* name = non_blank(*data, "name");
  if (name == nullptr) {
    return std::unexpected("data.name must be a non-blank string");
  }
  const std::string* system_prompt = non_blank(*data, "system_prompt");
  if (system_prompt == nullptr) {
    return std::unexpected("data.system_prompt must be a non-blank string");
  }
  Card card{
      .name = *name,
      .system_prompt = *system_prompt,
      .tip_personality = std::nullopt,
      .art_metadata = core::Value::object(),
  };
  if (const core::Value* tip = get(*data, "tip_personality"); tip != nullptr && !tip->is_null()) {
    const std::string* text = as_str(tip);
    if (text == nullptr) {
      return std::unexpected("data.tip_personality must be a string or null");
    }
    card.tip_personality = *text;
  }
  if (const core::Value* art = get(*data, "art_metadata"); art != nullptr && !art->is_null()) {
    if (!art->is_object()) {
      return std::unexpected("data.art_metadata must be an object or null");
    }
    card.art_metadata = *art;
  }
  return card;
}

std::optional<std::string> aes_256_gcm_open(std::span<const std::uint8_t> key,
                                            std::string_view nonce, std::string_view sealed) {
  if (key.size() != KEY_LEN || nonce.size() != NONCE_LEN || sealed.size() < TAG_LEN) {
    return std::nullopt;
  }
  const std::string_view ciphertext = sealed.substr(0, sealed.size() - TAG_LEN);
  std::string tag{sealed.substr(ciphertext.size())};
  std::string plaintext(ciphertext.size(), '\0');
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
      EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
  if (!context) {
    throw std::bad_alloc();
  }
  // The nonce and the tag are of GCM's default lengths. The last call checks the tag and writes
  // nothing.
  int written = 0;
  if (EVP_DecryptInit_ex(context.get(), EVP_aes_256_gcm(), nullptr, key.data(), bytes_of(nonce)) !=
          1 ||
      EVP_DecryptUpdate(context.get(), bytes_of(plaintext), &written, bytes_of(ciphertext),
                        static_cast<int>(ciphertext.size())) != 1 ||
      EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(TAG_LEN),
                          tag.data()) != 1 ||
      EVP_DecryptFinal_ex(context.get(), bytes_of(plaintext) + written, &written) != 1) {
    return std::nullopt;
  }
  return plaintext;
}

std::expected<Card, AppError> open_card(std::span<const std::uint8_t> key,
                                        std::string_view sealed) {
  const auto raw = sealed.size() <= MAX_SEALED_LEN ? b64_decode(sealed) : std::nullopt;
  if (!raw || raw->size() < NONCE_LEN + TAG_LEN) {
    return std::unexpected(
        invalid_payload("character must be a base64url sealed card of at most 96 KiB"));
  }
  const std::string_view bytes = *raw;
  const auto plaintext = aes_256_gcm_open(key, bytes.substr(0, NONCE_LEN), bytes.substr(NONCE_LEN));
  if (!plaintext) {
    return std::unexpected(byok::pre_error(403, "byoc_card_rejected",
                                           "character does not open under this instance's key"));
  }
  if (plaintext->size() > MAX_PLAINTEXT_LEN) {
    return std::unexpected(invalid_payload("character plaintext exceeds 64 KiB"));
  }
  auto card = parse_card_v1(*plaintext);
  if (!card) {
    return std::unexpected(invalid_payload(std::format("character: {}", card.error())));
  }
  return std::move(*card);
}

core::Uuid LoadedInstance::owner_uid() const {
  if (const persona::ByocInstance* instance = byoc()) {
    return instance->owner_uid;
  }
  return std::get<core::CompanionPersona>(value).instance.owner_uid;
}

std::expected<core::CompanionPersona, AppError>
LoadedInstance::into_persona(const std::optional<std::string>& character) && {
  if (auto* genome = std::get_if<core::CompanionPersona>(&value)) {
    if (character) {
      return std::unexpected(invalid_payload("character is only accepted for a BYOC instance"));
    }
    return std::move(*genome);
  }
  if (!character) {
    return std::unexpected(invalid_payload("character is required for a BYOC instance"));
  }
  auto& instance = std::get<persona::ByocInstance>(value);
  auto card = open_card(instance.key, *character);
  if (!card) {
    return std::unexpected(std::move(card.error()));
  }
  auto items = core::merge_items(card->art_metadata, std::move(instance.items));
  return core::CompanionPersona{
      .instance_id = instance.instance_id,
      .genome =
          {
              .id = std::nullopt,
              .name = std::move(card->name),
              .system_prompt = std::move(card->system_prompt),
              .tip_personality = std::move(card->tip_personality),
              .art_metadata = std::move(card->art_metadata),
          },
      .instance =
          {
              .id = instance.instance_id,
              .genome_id = std::nullopt,
              .owner_uid = instance.owner_uid,
              .status = "active",
          },
      .items = std::move(items),
  };
}

asio::awaitable<std::expected<std::optional<LoadedInstance>, AppError>>
load_instance(AppState state, core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto genome = co_await persona::load_companion(state.pool, instance_id);
  if (!genome) {
    co_return std::unexpected(AppError::sqlx(genome.error()));
  }
  if (*genome) {
    co_return LoadedInstance{.value = std::move(**genome)};
  }
  auto byoc = co_await persona::load_byoc_instance(state.pool, instance_id);
  if (!byoc) {
    co_return std::unexpected(AppError::sqlx(byoc.error()));
  }
  if (!*byoc) {
    co_return std::nullopt;
  }
  co_return LoadedInstance{.value = std::move(**byoc)};
}

} // namespace eros::server::byoc
