// SPDX-License-Identifier: MIT
#include "pipeline/dreaming.hpp"

#include "app_state.hpp"
#include "log.hpp"

#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/scan_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::pipeline::dreaming {

namespace {

namespace asio = boost::asio;
namespace journal = store::repo::journal;
namespace scan_state = store::repo::scan_state;

void warn(core::Uuid instance_id, std::string_view what, const store::Error& error) {
  log::warn(log::kTarget, std::format("dreaming: {} failed: {} instance_id={}", what,
                                      store::to_string(error), instance_id.to_string()));
}

// When the user row was sent, while its session is not archived.
asio::awaitable<std::expected<std::optional<core::Timestamp>, store::Error>>
sent_at_of(store::Pool pool, core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  co_return co_await store::query_scalar<core::Timestamp>(
      "SELECT m.sent_at FROM engine.chat_messages m JOIN engine.chat_sessions s ON s.id = "
      "m.session_id WHERE m.id = $1 AND NOT s.archived")
      .bind(user_message_id)
      .fetch_optional(**connection);
}

// Journals the first meeting unless it is journaled already: dated by the pair's earliest chat
// row, else by `fallback`.
asio::awaitable<void> journal_first_meet(store::Pool pool, core::Uuid instance_id,
                                         core::Timestamp fallback,
                                         std::optional<core::tz::Zone> tz) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto on = co_await journal::first_meet_date(pool, instance_id, tz);
  if (!on) {
    warn(instance_id, "first-meeting date read", on.error());
  }
  const core::NaiveDate date = on && *on ? **on : journal::local_date(fallback, tz);
  const auto written = co_await journal::insert(pool, journal::first_meet(instance_id, date));
  if (!written) {
    warn(instance_id, "first-meeting journal write", written.error());
  }
}

} // namespace

asio::awaitable<std::optional<scan_state::Bumped>>
bump_relationship(store::Pool pool, core::Uuid instance_id, core::Uuid user_message_id,
                  std::optional<core::tz::Zone> user_timezone) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto sent_at = co_await sent_at_of(pool, user_message_id);
  if (!sent_at) {
    warn(instance_id, "user row read", sent_at.error());
    co_return std::nullopt;
  }
  if (!*sent_at) {
    co_return std::nullopt;
  }
  std::optional<std::string> zone;
  if (user_timezone) {
    zone = user_timezone->name();
  }
  const auto bumped = co_await scan_state::bump(pool, instance_id, **sent_at, zone);
  if (!bumped) {
    warn(instance_id, "turn count", bumped.error());
    co_return std::nullopt;
  }
  if (*bumped && ((*bumped)->created || (*bumped)->pending_turns == 1)) {
    co_await journal_first_meet(pool, instance_id, **sent_at, user_timezone);
  }
  co_return *bumped;
}

void scan_if_due(const AppState& state, core::Uuid instance_id, const scan_state::Bumped& bumped) {
  if (state.config->dreaming_tick == config::Seconds::zero() ||
      bumped.pending_turns < scan_state::SCAN_K || !state.model_config->resolve_dreaming_scan()) {
    return;
  }
  log::warn(log::kTarget,
            std::format("dreaming: the inline scan is not available yet instance_id={}",
                        instance_id.to_string()));
}

} // namespace eros::server::pipeline::dreaming
