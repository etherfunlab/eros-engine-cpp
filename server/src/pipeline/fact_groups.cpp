// SPDX-License-Identifier: MIT
#include "pipeline/fact_groups.hpp"

#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/interval.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/embedding.hpp"
#include "eros/llm/error.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/human_fact.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::fact_groups {

namespace {

namespace asio = boost::asio;
namespace human_fact = store::repo::human_fact;

constexpr std::string_view TARGET = "eros_engine_cpp::pipeline::fact_groups";

} // namespace

asio::awaitable<std::expected<PlaceTally, std::string>> place_batch(AppState state) {
  const config::FactGroupingConfig& cfg = state.config->fact_grouping;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto facts = co_await human_fact::unplaced(state.pool, cfg.batch);
  if (!facts) {
    co_return std::unexpected("reading unplaced facts failed: " + store::to_string(facts.error()));
  }
  PlaceTally tally{.read = facts->size()};
  if (facts->empty()) {
    co_return tally;
  }
  std::vector<std::string> texts;
  texts.reserve(facts->size());
  for (const human_fact::UnplacedFact& fact : *facts) {
    texts.push_back(fact.content);
  }
  auto vectors = co_await state.embed->embed_documents(std::move(texts));
  if (!vectors) {
    co_return std::unexpected("embedding failed: " + to_string(vectors.error()));
  }
  std::set<core::Uuid> held_back;
  for (std::size_t i = 0; i < std::min(facts->size(), vectors->size()); ++i) {
    const human_fact::UnplacedFact& fact = (*facts)[i];
    if (held_back.contains(fact.user_id)) {
      ++tally.failed;
      continue;
    }
    const auto placed =
        co_await human_fact::place(state.pool, fact, std::move((*vectors)[i]), cfg.threshold);
    if (!placed) {
      log::warn(TARGET, std::format("fact groups: placing a fact failed: {} fact_id={}",
                                    store::to_string(placed.error()), fact.id.to_string()));
      ++tally.failed;
      held_back.insert(fact.user_id);
      continue;
    }
    switch (*placed) {
    case human_fact::Placement::Joined:
      ++tally.joined;
      break;
    case human_fact::Placement::Alone:
      ++tally.alone;
      break;
    case human_fact::Placement::Skipped:
      ++tally.skipped;
      break;
    }
  }
  co_return tally;
}

asio::awaitable<PlaceTally> drain(AppState state) {
  PlaceTally total;
  bool more = true;
  while (more) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto batch = co_await place_batch(state);
    if (!batch) {
      log::warn(TARGET, "fact groups: " + batch.error());
      break;
    }
    total.read += batch->read;
    total.joined += batch->joined;
    total.alone += batch->alone;
    total.skipped += batch->skipped;
    total.failed += batch->failed;
    more = std::cmp_equal(batch->read, state.config->fact_grouping.batch) && batch->failed == 0 &&
           batch->joined + batch->alone > 0;
  }
  co_return total;
}

asio::awaitable<void> sweeper(AppState state) {
  const config::FactGroupingConfig& cfg = state.config->fact_grouping;
  log::info(TARGET, std::format("fact-group sweeper starting tick={}s batch={} threshold={}",
                                cfg.tick.count(), cfg.batch,
                                core::json::value_text(core::Value(cfg.threshold))));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  Interval interval(executor, cfg.tick);
  while (true) {
    co_await interval.tick();
    const PlaceTally total = co_await drain(state);
    if (total.read > 0) {
      log::info(TARGET,
                std::format("fact groups: facts placed read={} joined={} alone={} "
                            "skipped={} failed={}",
                            total.read, total.joined, total.alone, total.skipped, total.failed));
    }
  }
}

} // namespace eros::server::pipeline::fact_groups
