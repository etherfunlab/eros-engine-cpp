// SPDX-License-Identifier: MIT
#pragma once

// What the route tests share: an `AppState` over a test pool, a bearer token its verifier accepts,
// and raw requests and responses.

#include "app_state.hpp"
#include "auth/jwt.hpp"
#include "byok.hpp"
#include "config/env.hpp"
#include "pipeline/notify.hpp"
#include "support/http_server.hpp"

#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/system_executor.hpp>
#include <boost/asio/use_future.hpp>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::testing {

inline constexpr std::string_view kJwtSecret = "route-test-secret";

// Runs `task` on `io` until it has finished, and no further: a pool keeps work on the context it
// serves, so running the context out would never end while the pool lives.
template <class T> T run_until_done(boost::asio::io_context& io, boost::asio::awaitable<T> task) {
  auto result = boost::asio::co_spawn(io, std::move(task), boost::asio::use_future);
  io.restart();
  while (result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
    io.run_one();
  }
  return result.get();
}

inline std::string b64url(std::string_view bytes) {
  constexpr std::string_view kAlphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  std::uint32_t buffer = 0;
  int bits = 0;
  for (const char c : bytes) {
    buffer = (buffer << 8U) | static_cast<unsigned char>(c);
    bits += 8;
    while (bits >= 6) {
      bits -= 6;
      out += kAlphabet[(buffer >> static_cast<unsigned>(bits)) & 0x3FU];
    }
  }
  if (bits > 0) {
    out += kAlphabet[(buffer << static_cast<unsigned>(6 - bits)) & 0x3FU];
  }
  return out;
}

// An HS256 token for `user`, signed with `kJwtSecret`, without `exp`.
inline std::string bearer(const core::Uuid& user) {
  const std::string message = b64url(R"({"alg":"HS256","typ":"JWT"})") + "." +
                              b64url(std::format(R"({{"sub":"{}"}})", user.to_string()));
  std::array<unsigned char, EVP_MAX_MD_SIZE> mac{};
  unsigned int length = 0;
  HMAC(EVP_sha256(), kJwtSecret.data(), static_cast<int>(kJwtSecret.size()),
       reinterpret_cast<const unsigned char*>(message.data()), message.size(), mac.data(), &length);
  return message + "." + b64url({reinterpret_cast<const char*>(mac.data()), length});
}

// The state of a server over `pool`: the default configuration, a verifier of `kJwtSecret`, an
// empty model configuration and fresh stream slots. No provider client: the routes under test call
// none.
inline AppState
test_state(store::Pool pool,
           std::shared_ptr<const config::Env> env = std::make_shared<config::Env>()) {
  auto verifier = std::make_shared<auth::Verifier>();
  verifier->set_legacy_secret(std::string{kJwtSecret});
  auto model_config = llm::model_config::ModelConfig::from_toml_str("");
  if (!model_config) {
    throw std::runtime_error("empty model config refused");
  }
  auto byok = std::make_shared<byok::ByokRuntime>(env->byok_allow_private_network);
  return AppState{
      .config = std::move(env),
      .pool = std::move(pool),
      .auth = std::move(verifier),
      .openrouter = nullptr,
      .embed = nullptr,
      .model_config =
          std::make_shared<const llm::model_config::ModelConfig>(std::move(*model_config)),
      .output_regex = std::make_shared<const std::vector<llm::model_config::CompiledRegexRule>>(),
      .stream_slots = std::make_shared<StreamSlots>(),
      .byok = std::move(byok),
      .chat_queue_notify = std::make_shared<pipeline::Notify>(boost::asio::system_executor()),
      .world_configured = false,
      .stories_configured = false,
  };
}

// A `POST` of `body` to `path`, with `headers` (each line ending in CRLF) before the body's length.
inline std::string post(std::string_view path, std::string_view headers, std::string_view body) {
  return std::format("POST {} HTTP/1.1\r\nhost: localhost\r\n{}content-length: {}\r\n\r\n{}", path,
                     headers, body.size(), body);
}

// A JSON `POST` with `user`'s bearer token.
inline std::string post_json(std::string_view path, const core::Uuid& user, std::string_view body) {
  return post(path,
              "authorization: Bearer " + bearer(user) + "\r\ncontent-type: application/json\r\n",
              body);
}

struct Answer {
  // The head, its `date` written `<date>`.
  std::string head;
  std::string body;
};

// One response, with a `content-length` body or a chunked one, whose chunks are joined.
inline Answer read_answer(Client& client) {
  std::string head = client.read_head();
  if (head.contains("transfer-encoding: chunked\r\n")) {
    std::string body = dechunk(client.read_chunked());
    return Answer{.head = without_date(head), .body = std::move(body)};
  }
  const std::size_t at = head.find("content-length: ");
  std::size_t length = 0;
  if (at != std::string::npos) {
    length = std::stoul(head.substr(at + 16, head.find("\r\n", at) - at - 16));
  }
  std::string body = client.read(length);
  return Answer{.head = without_date(head), .body = std::move(body)};
}

} // namespace eros::server::testing
