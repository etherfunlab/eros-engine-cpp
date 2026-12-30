// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `SupabaseJwtValidator` (`auth/supabase.rs`) over jsonwebtoken 10.4.0 with its
// `rust_crypto` provider: a bearer token's header picks the key (HS256 the legacy shared secret,
// any other algorithm a JWKS key by `kid`), then `decode` checks the algorithm, the signature and
// the claims with upstream's `Validation` (no required claim, audience not checked, `exp` checked
// when present), and upstream checks `exp` again without leeway and reads `sub` as a UUID.
//
// The token's header, its claims and the JWKS are read as serde reads jsonwebtoken's types: what
// serde refuses (a duplicate field, a field of the wrong type) the port refuses too, and nothing
// else. The signatures are checked with OpenSSL; the key checks of the RustCrypto crates come first
// where OpenSSL would take a key they refuse.

#include "anyhow.hpp"

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/options.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::auth {

// Upstream's `AuthError`, as `validate` maps jsonwebtoken's errors onto it. The client never sees
// which: every failure answers 401.
enum class AuthFailure : std::uint8_t { Malformed, Expired, BadSignature, MissingSub };

// jsonwebtoken's `Algorithm`.
enum class Algorithm : std::uint8_t {
  HS256,
  HS384,
  HS512,
  ES256,
  ES384,
  RS256,
  RS384,
  RS512,
  PS256,
  PS384,
  PS512,
  EdDSA,
};

// jsonwebtoken's `DecodingKey`: its family and what `from_jwk` or `from_secret` decoded.
struct DecodingKey {
  enum class Family : std::uint8_t { Hmac, Rsa, Ec, Ed };
  Family family = Family::Hmac;
  // The secret, the EC point `0x04 || x || y`, or the Ed25519 `x`.
  std::string bytes;
  // An RSA key's modulus and exponent, big-endian.
  std::string n;
  std::string e;
};

class Verifier {
public:
  // `SupabaseJwtValidator::new()`: no source, so every token is refused.
  Verifier() = default;

  // `with_legacy_secret`: the HS256 shared secret.
  void set_legacy_secret(std::string secret);

  // `with_jwks_url` once the document has arrived: every key with a `kid` and an algorithm of
  // ES256, RS256 or EdDSA, by its `kid` (a later key replaces an earlier one of the same `kid`);
  // the others are skipped with a warning. Then the `loaded <n> asymmetric jwt key(s) from <url>`
  // line. A document serde refuses is `std::nullopt` in the error (upstream's `parse jwks`); a key
  // whose parameters are not base64url is `decode jwk kid=<kid>: Base64 error: <why>`.
  std::expected<void, std::optional<std::string>> add_jwks(std::string_view document,
                                                           std::string_view url);

  // `validate`: the user id `token` names, at `now`.
  [[nodiscard]] std::expected<core::Uuid, AuthFailure> verify(std::string_view token,
                                                              core::Timestamp now) const;

private:
  struct AsymmetricKey {
    Algorithm alg;
    DecodingKey key;
  };

  // kid → key.
  std::map<std::string, AsymmetricKey, std::less<>> asymmetric_;
  std::optional<DecodingKey> legacy_hs256_;
};

// What upstream's `build_auth` reads: the JWKS URL (`SUPABASE_JWKS_URL`, else derived from
// `SUPABASE_URL`) and the legacy secret (`SUPABASE_JWT_SECRET`, empty counting as unset).
struct AuthSources {
  std::optional<std::string> jwks_url;
  std::optional<std::string> jwt_secret;
};

AuthSources auth_sources(const store::EnvLookup& env);

// `build_auth`: the boot error when neither source is set; else the JWKS fetched once, with
// reqwest's default client as `reqwest::get` builds it, and the legacy secret. A fetch or parse
// failure refuses boot as upstream's `failed to load Supabase JWKS from <url>`.
boost::asio::awaitable<std::expected<std::shared_ptr<const Verifier>, AnyhowError>>
build_verifier(AuthSources sources);

} // namespace eros::server::auth
