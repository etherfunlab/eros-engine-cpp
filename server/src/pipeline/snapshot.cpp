// SPDX-License-Identifier: MIT
#include "pipeline/snapshot.hpp"

#include "app_state.hpp"
#include "cron.hpp"
#include "log.hpp"

#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/human_insight.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <chrono>
#include <format>
#include <string>
#include <string_view>

namespace eros::server::pipeline::snapshot {

namespace {

namespace asio = boost::asio;

constexpr std::string_view TARGET = "eros_engine_cpp::pipeline::snapshot";

// The wait until `next`, rounded up as tokio's clock rounds it, so that the search after the wake
// starts past `next`; a second when `next` has gone by.
std::chrono::microseconds wait_until(core::Timestamp next, core::Timestamp now) {
  if (next < now) {
    return std::chrono::seconds(1);
  }
  const auto wait = std::chrono::microseconds((next - now).num_microseconds().value_or(0));
  return std::chrono::floor<std::chrono::milliseconds>(wait) + std::chrono::milliseconds(1);
}

// chrono's Display of a `DateTime<Utc>`.
std::string shown(core::Timestamp at) {
  std::string text = core::format_rfc3339(at);
  text.replace(text.find('T'), 1, " ");
  text.replace(text.size() - 1, 1, " UTC");
  return text;
}

} // namespace

asio::awaitable<void> sweeper(AppState state) {
  const config::SnapshotConfig& cfg = state.config->snapshot;
  const auto schedule = cron::Schedule::parse(cfg.cron);
  if (!schedule) {
    log::error(TARGET,
               std::format("snapshot: invalid SNAPSHOT_CRON; sweeper disabled cron={} error={}",
                           cfg.cron, schedule.error()));
    co_return;
  }
  log::info(TARGET,
            std::format("snapshot sweeper starting cron={} tz={}", cfg.cron, cfg.tz.name()));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  asio::steady_timer timer(executor);
  while (true) {
    const auto next = schedule->next_after(cfg.tz, core::utc_now());
    if (!next) {
      log::error(TARGET, "snapshot cron yielded no upcoming fire; exiting");
      co_return;
    }
    timer.expires_after(wait_until(*next, core::utc_now()));
    co_await timer.async_wait(asio::use_awaitable);

    const core::Timestamp fire_at = core::utc_now();
    const auto written =
        co_await store::repo::human_insight::snapshot_all_users(state.pool, fire_at);
    if (written) {
      log::info(TARGET, std::format("snapshot: fire complete written={} fire_at={}", *written,
                                    shown(fire_at)));
    } else {
      log::warn(TARGET, "snapshot: fire failed; retrying next tick error=" +
                            store::to_string(written.error()));
    }
  }
}

} // namespace eros::server::pipeline::snapshot
