// SPDX-License-Identifier: MIT
#include "eros/store/repo/error_handling.hpp"

#include "eros/core/json.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <random>
#include <string>
#include <utility>

namespace eros::store::repo::error_handling {

namespace {

namespace asio = boost::asio;

// `rand::thread_rng()`: a generator per thread, seeded from the operating system.
std::mt19937_64& thread_rng() {
  thread_local std::mt19937_64 rng = [] {
    std::random_device device;
    const std::uint64_t seed = (std::uint64_t{device()} << 32U) | device();
    return std::mt19937_64{seed};
  }();
  return rng;
}

} // namespace

asio::awaitable<std::expected<std::optional<std::string>, Error>>
pick_chat_stream_fallback_phrase(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  auto payload = co_await query_scalar<core::Value>(
                     "SELECT payload FROM engine.error_handling_config WHERE kind = "
                     "'chat_stream_failure_fallback_phrases'")
                     .fetch_optional(**connection);
  if (!payload) {
    co_return std::unexpected(std::move(payload.error()));
  }
  if (!*payload || !(*payload)->is_array() || (*payload)->empty()) {
    co_return std::optional<std::string>{};
  }
  const core::Value& phrases = **payload;
  const std::size_t index =
      std::uniform_int_distribution<std::size_t>{0, phrases.size() - 1}(thread_rng());
  const core::Value& phrase = phrases[index];
  if (!phrase.is_string()) {
    co_return std::optional<std::string>{};
  }
  co_return std::optional<std::string>{phrase.get<std::string>()};
}

} // namespace eros::store::repo::error_handling
