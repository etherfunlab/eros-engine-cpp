// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ScanEventRepo` (`scan_event.rs`): the relationship scanner's readout, one
// `engine.relationship_scan_events` row per scan or arc attempt, counts and ids only.

#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace eros::store::repo::scan_event {

// `ScanEventInsert`.
struct ScanEventInsert {
  std::optional<core::Uuid> instance_id = std::nullopt;
  // `scan`, `arc` or `backfill`.
  std::string kind;
  // `ok`, `empty`, `parse_error`, `rejected` or `failed`.
  std::string status;
  // The configured chain entry that served the call.
  std::optional<std::string> model = std::nullopt;
  // Whether a fallback hop, not the primary, served the call.
  bool served_fallback = false;
  std::int32_t rows_covered = 0;
  std::int32_t memories_written = 0;
  bool episode_written = false;
  std::int32_t journal_written = 0;
  std::optional<std::string> generation_id = std::nullopt;
};

// `record`: append one row. Upstream's raises nothing: it logs the error as a warning,
// `relationship scan event persist failed: {e}` with the row's `instance_id`, `kind` and `status`.
// The store has no log, so the caller does that and goes on, for a lost readout row must not undo
// the scan it describes.
boost::asio::awaitable<std::expected<void, Error>> record(Pool pool, ScanEventInsert ev);

} // namespace eros::store::repo::scan_event
