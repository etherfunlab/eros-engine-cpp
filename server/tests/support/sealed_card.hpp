// SPDX-License-Identifier: MIT
#pragma once

// A downstream's side of a BYOC card: the card document, and sealing it under an instance's key.

#include "byoc.hpp"

#include "eros/core/json.hpp"

#include <openssl/evp.h>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::testing {

// `base64url(nonce ‖ ciphertext ‖ tag)` of `plaintext` under AES-256-GCM, with a fixed nonce.
inline std::string seal(std::span<const std::uint8_t> key, std::string_view plaintext) {
  constexpr std::array<std::uint8_t, 12> kNonce{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
      EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
  std::vector<std::uint8_t> sealed(kNonce.begin(), kNonce.end());
  sealed.resize(kNonce.size() + plaintext.size() + 16);
  std::uint8_t* const ciphertext = sealed.data() + kNonce.size();
  int written = 0;
  if (key.size() != 32 ||
      EVP_EncryptInit_ex(context.get(), EVP_aes_256_gcm(), nullptr, key.data(), kNonce.data()) !=
          1 ||
      EVP_EncryptUpdate(context.get(), ciphertext, &written,
                        reinterpret_cast<const unsigned char*>(plaintext.data()),
                        static_cast<int>(plaintext.size())) != 1 ||
      EVP_EncryptFinal_ex(context.get(), ciphertext + written, &written) != 1 ||
      EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_GET_TAG, 16, ciphertext + plaintext.size()) !=
          1) {
    throw std::runtime_error("cannot seal the card");
  }
  return byoc::b64_encode(sealed);
}

// A card of version `1`.
inline std::string card_json(std::string_view name, std::string_view system_prompt,
                             core::Value art_metadata = core::Value::object()) {
  core::Value card = {
      {"spec", "eros-character"},
      {"spec_version", "1"},
      {"data", {{"name", name}, {"system_prompt", system_prompt}}},
  };
  card["data"]["art_metadata"] = std::move(art_metadata);
  return card.dump();
}

} // namespace eros::server::testing
