// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `ServerConfig::from_env` (`state.rs`): the variables `serve` reads once at boot, with
// upstream's defaults, its fallbacks for values it cannot use, and the errors that refuse boot.

#include "anyhow.hpp"
#include "eros/core/affinity.hpp"
#include "eros/core/tz.hpp"
#include "eros/store/options.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::config {

// `Duration::from_secs`.
using Seconds = std::chrono::duration<std::uint64_t>;

// `std::env::var(name).ok()`: the value when the variable is set and is UTF-8.
std::optional<std::string> var(const store::EnvLookup& env, std::string_view name);

// `std::env::var(name).context("<name> is required")`: the value, or the error whose cause is the
// Display of `VarError` (`environment variable not found`, or `environment variable was not valid
// unicode: <the value's {:?}>`).
std::expected<std::string, AnyhowError> required(const store::EnvLookup& env,
                                                 std::string_view name);

// An `OsStr`'s `{:?}` on Unix: the text quoted and escaped as `char::escape_debug` escapes it, each
// byte that is not UTF-8 written `\xNN`.
std::string os_str_debug(std::string_view bytes);

// The Display of `VarError::NotUnicode` for a value of `bytes`: `environment variable was not valid
// unicode: ` and `os_str_debug` of the value.
std::string not_unicode_text(std::string_view bytes);

// `SnapshotConfig`: `SNAPSHOT_DISABLED` (exactly `1`), `SNAPSHOT_CRON` (validated by the sweeper,
// not at boot), `SNAPSHOT_TZ` (a name chrono-tz refuses falls back to the default).
struct SnapshotConfig {
  bool disabled = false;
  std::string cron = "0 0 23 * * *";
  core::tz::Zone tz = core::tz::Zone::from_name("Asia/Singapore").value();
};

// `WorldConfig`: the `WORLD_*` flags and `WORLD_TICK_SECS`.
struct WorldConfig {
  bool disabled = false;
  bool prompt_disabled = false;
  bool town_disabled = false;
  bool stories_disabled = false;
  bool stories_prompt_disabled = false;
  Seconds tick{300};
};

// `ChatQueueConfig`: the `CHAT_QUEUE_*` variables.
struct ChatQueueConfig {
  bool disabled = false;
  Seconds tick{5};
  std::size_t concurrency = 4;
  Seconds claim_stale{300};
  std::int32_t max_attempts = 3;
  std::int64_t pending_cap = 20;
  Seconds generation_timeout{300};
};

// `ProfileRebuildConfig`: the `PROFILE_REBUILD_*` variables; a zero tick keeps the sweeper from
// starting.
struct ProfileRebuildConfig {
  Seconds tick{300};
  Seconds idle{3600};
  Seconds claim_stale{600};
  std::int64_t batch = 20;
};

// `FactGroupingConfig`: the `FACT_GROUPING_*` variables; a zero tick keeps the sweeper from
// starting.
struct FactGroupingConfig {
  Seconds tick{60};
  std::int64_t batch = 500;
  double threshold = 0.96;
};

// A place a secret admits a caller: upstream's `Gate`.
enum class Gate : std::uint8_t {
  Caller,
  Byok,
  Byoc,
  InsightsExport,
  FactsExport,
  UserErase,
  GenomeWrite,
};

// Upstream's `ServerConfig`. The secrets are trimmed; one that is blank is unset.
struct Env {
  core::AffinityTuning affinity_tuning;
  std::string bind_addr;
  // Zero when `DREAMING_DISABLED` is set.
  Seconds dreaming_tick{300};
  Seconds dreaming_idle_threshold{3600};
  Seconds dreaming_claim_stale_threshold{600};
  bool dreaming_voice_disabled = false;
  std::set<std::string, std::less<>> openrouter_usage_hidden_keys;
  SnapshotConfig snapshot;
  std::optional<std::string> prompt_log_dir;
  bool chat_echo_cancellation_disabled = false;
  bool chat_noise_cancellation_disabled = false;
  WorldConfig world;
  ChatQueueConfig chat_queue;
  // `CHAT_REACTION_EMOJI` as given. The allowlist it names is not read yet, so an entry that is not
  // one standard emoji does not refuse boot as it does upstream.
  std::optional<std::string> reaction_emoji;
  std::optional<std::string> byok_caller_secret;
  bool byok_allow_private_network = false;
  std::optional<std::string> byoc_caller_secret;
  // `CALLER_SECRET`'s entries; empty leaves the gate off.
  std::vector<std::string> caller_secrets;
  std::optional<std::string> insights_export_secret;
  std::optional<std::string> facts_export_secret;
  std::optional<std::string> user_erase_secret;
  std::optional<std::string> genome_write_secret;
  std::optional<std::string> super_secret;
  std::optional<std::string> admin_secret;
  ProfileRebuildConfig profile_rebuild;
  FactGroupingConfig fact_grouping;

  // `ServerConfig::keys`: the keys `gate` admits, its own secret first, then the master keys that
  // cover it. Empty means the feature is off. The caller gate is on only when `CALLER_SECRET` is
  // set; a master key passes it once it is.
  [[nodiscard]] std::vector<std::string_view> keys(Gate gate) const;
};

// `ServerConfig::from_env`, its fields read in upstream's order. An `AFFINITY_*` value out of its
// domain logs a warning and keeps the default. The first variable that refuses boot gives the
// error, its text alone, as upstream's `anyhow::Error::msg`.
std::expected<Env, AnyhowError> read_env(const store::EnvLookup& env);

} // namespace eros::server::config
