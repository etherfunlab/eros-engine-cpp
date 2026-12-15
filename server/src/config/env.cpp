// SPDX-License-Identifier: MIT
#include "config/env.hpp"

#include "anyhow.hpp"
#include "log.hpp"
#include "rust_format.hpp"
#include "rust_parse.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/debug_str.hpp"
#include "eros/core/text.hpp"
#include "eros/core/tz.hpp"
#include "eros/store/options.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::config {

namespace {

using llm::detail::parse_f64;
using llm::detail::parse_i64;
using llm::detail::parse_usize;

// The target of upstream's `state.rs` events.
constexpr std::string_view kTarget = "eros_engine_cpp::state";

// Shortest secret the engine boots with: `MIN_SVC_SECRET_LEN`, `MIN_BYOK_CALLER_SECRET_LEN` and
// `MIN_BYOC_CALLER_SECRET_LEN`.
constexpr std::size_t kMinSecretLen = 32;

std::unexpected<AnyhowError> refuse(std::string message) {
  return std::unexpected(AnyhowError{.context = std::move(message), .causes = {}});
}

// `str::split(',')`: every piece, the empty ones included.
std::vector<std::string_view> split_commas(std::string_view text) {
  std::vector<std::string_view> pieces;
  std::size_t start = 0;
  for (std::size_t comma = text.find(','); comma != std::string_view::npos;
       start = comma + 1, comma = text.find(',', start)) {
    pieces.push_back(text.substr(start, comma - start));
  }
  pieces.push_back(text.substr(start));
  return pieces;
}

// `parse_bool_flag`: exactly `1` or `true`.
bool flag(const std::optional<std::string>& raw) { return raw == "1" || raw == "true"; }

// `raw.and_then(|v| v.parse::<u64>().ok())`.
std::optional<std::uint64_t> u64_of(const std::optional<std::string>& raw) {
  return raw ? parse_usize(*raw) : std::nullopt;
}

// `raw.and_then(|v| v.parse::<i64>().ok())`.
std::optional<std::int64_t> i64_of(const std::optional<std::string>& raw) {
  return raw ? parse_i64(*raw) : std::nullopt;
}

// The text of `parse_svc_secret` and its BYOK and BYOC twins: none when blank, else the trimmed
// secret, which must be long enough.
std::expected<std::optional<std::string>, AnyhowError>
secret(std::string_view name, const std::optional<std::string>& raw) {
  if (!raw) {
    return std::nullopt;
  }
  const std::string_view trimmed = core::trim(*raw);
  if (trimmed.empty()) {
    return std::nullopt;
  }
  if (trimmed.size() < kMinSecretLen) {
    return refuse(std::format("{} must be at least {} bytes", name, kMinSecretLen));
  }
  return std::string{trimmed};
}

// `affinity_tuning_from`: each knob domain-checked; a value out of its domain, or not finite, warns
// and keeps the default.
core::AffinityTuning affinity_tuning(const store::EnvLookup& env) {
  core::AffinityTuning t;
  const auto knob = [&env](std::string_view name, double& slot, auto ok) {
    const auto raw = var(env, name);
    if (!raw) {
      return;
    }
    const auto v = parse_f64(core::trim(*raw));
    if (v && std::isfinite(*v) && ok(*v)) {
      slot = *v;
    } else {
      log::warn(kTarget, std::format("invalid {}={}; keeping default {}", name,
                                     core::json::debug_str(*raw), llm::detail::f64_display(slot)));
    }
  };
  const auto non_negative = [](double v) { return v >= 0.0; };
  knob("AFFINITY_GRADE_UNIT_BOND", t.grade_unit_bond, non_negative);
  knob("AFFINITY_GRADE_UNIT_CHEM", t.grade_unit_chem, non_negative);
  knob("AFFINITY_NEG_FACTOR", t.neg_factor, non_negative);
  knob("AFFINITY_CROSS_PENALTY_RATIO", t.cross_penalty_ratio, non_negative);
  knob("AFFINITY_CROSS_PENALTY_START", t.cross_penalty_start,
       [](double v) { return v >= 0.0 && v < 1.0; });
  knob("AFFINITY_DELTA_THRESHOLD", t.delta_threshold, non_negative);
  knob("AFFINITY_DEMO_BOOST", t.demo_boost, non_negative);
  // At most 0.24 keeps the floor strictly below level 2's minimum.
  knob("AFFINITY_FLOOR_RATIO", t.floor_ratio, [](double v) { return v >= 0.0 && v <= 0.24; });
  knob("AFFINITY_TIME_DECAY_RATE", t.time_decay_rate, non_negative);
  knob("AFFINITY_TIME_DECAY_FLOOR", t.time_decay_floor,
       [](double v) { return v >= 0.0 && v <= 1.0; });
  knob("AFFINITY_ACTIVITY_TURN_SHARE", t.activity_turn_share, non_negative);

  const auto cap = [&env](std::string_view name, std::uint32_t& slot) {
    const auto raw = var(env, name);
    if (!raw) {
      return;
    }
    const auto v = parse_usize(core::trim(*raw));
    if (v && *v <= std::numeric_limits<std::uint32_t>::max()) {
      slot = static_cast<std::uint32_t>(*v);
    } else {
      log::warn(kTarget, std::format("invalid {}={}; keeping default {}", name,
                                     core::json::debug_str(*raw), slot));
    }
  };
  cap("AFFINITY_ACTIVITY_TURN_CAP_SHORT", t.activity_turn_cap_short);
  cap("AFFINITY_ACTIVITY_TURN_CAP_MID", t.activity_turn_cap_mid);

  if (const auto raw = var(env, "AFFINITY_TIER_DECAY")) {
    // `parse_tier_decay`: exactly five finite, non-negative values, or none of them.
    const auto fields = split_commas(*raw);
    std::array<double, 5> table{};
    bool valid = fields.size() == table.size();
    for (std::size_t i = 0; valid && i < table.size(); ++i) {
      const auto v = parse_f64(core::trim(fields[i]));
      valid = v && std::isfinite(*v) && *v >= 0.0;
      if (valid) {
        table.at(i) = *v;
      }
    }
    if (valid) {
      t.tier_decay = table;
    } else {
      log::warn(kTarget, std::format("invalid AFFINITY_TIER_DECAY={}; keeping default table",
                                     core::json::debug_str(*raw)));
    }
  }
  return t;
}

} // namespace

std::optional<std::string> var(const store::EnvLookup& env, std::string_view name) {
  auto value = env(name);
  if (!value || !core::is_valid_utf8(*value)) {
    return std::nullopt;
  }
  return value;
}

std::expected<std::string, AnyhowError> required(const store::EnvLookup& env,
                                                 std::string_view name) {
  auto value = env(name);
  if (value && core::is_valid_utf8(*value)) {
    return std::move(*value);
  }
  return std::unexpected(AnyhowError{
      .context = std::format("{} is required", name),
      .causes = {value ? not_unicode_text(*value) : "environment variable not found"},
  });
}

std::vector<std::string_view> Env::keys(Gate gate) const {
  std::vector<std::string_view> keys;
  const auto own = [&keys](const std::optional<std::string>& secret) {
    if (secret) {
      keys.emplace_back(*secret);
    }
  };
  switch (gate) {
  case Gate::Caller:
    keys.assign(caller_secrets.begin(), caller_secrets.end());
    break;
  case Gate::Byok:
    own(byok_caller_secret);
    break;
  case Gate::Byoc:
    own(byoc_caller_secret);
    break;
  case Gate::InsightsExport:
    own(insights_export_secret);
    break;
  case Gate::FactsExport:
    own(facts_export_secret);
    break;
  case Gate::UserErase:
    own(user_erase_secret);
    break;
  case Gate::GenomeWrite:
    own(genome_write_secret);
    break;
  }
  if (gate == Gate::Caller && keys.empty()) {
    return keys;
  }
  own(super_secret);
  if (gate != Gate::UserErase) {
    own(admin_secret);
  }
  return keys;
}

std::expected<Env, AnyhowError> read_env(const store::EnvLookup& env) {
  const auto get = [&env](std::string_view name) { return var(env, name); };
  Env out;

  const bool dreaming_disabled = flag(get("DREAMING_DISABLED"));
  out.dreaming_voice_disabled = flag(get("DREAMING_VOICE_DISABLED"));
  out.dreaming_tick =
      Seconds{dreaming_disabled ? 0 : u64_of(get("DREAMING_TICK_SECS")).value_or(300)};
  out.dreaming_idle_threshold = Seconds{u64_of(get("DREAMING_IDLE_SECS")).value_or(3600)};
  out.dreaming_claim_stale_threshold =
      Seconds{u64_of(get("DREAMING_CLAIM_STALE_SECS")).value_or(600)};

  // `parse_snapshot_config`.
  out.snapshot.disabled = get("SNAPSHOT_DISABLED") == "1";
  if (auto cron = get("SNAPSHOT_CRON")) {
    out.snapshot.cron = std::move(*cron);
  }
  if (const auto tz = get("SNAPSHOT_TZ")) {
    if (auto zone = core::tz::Zone::from_name(*tz)) {
      out.snapshot.tz = *zone;
    }
  }

  // The fields of the `Self { .. }` literal, in the order Rust evaluates them.
  out.affinity_tuning = affinity_tuning(env);
  out.bind_addr = get("BIND_ADDR").value_or("0.0.0.0:8080");
  // `parse_usage_hidden_keys`.
  if (const auto raw = get("OPENROUTER_USAGE_HIDDEN_KEYS")) {
    for (const std::string_view piece : split_commas(*raw)) {
      if (const std::string_view key = core::trim(piece); !key.empty()) {
        out.openrouter_usage_hidden_keys.emplace(key);
      }
    }
  }
  if (auto dir = get("PROMPT_LOG_DIR"); dir && !dir->empty()) {
    out.prompt_log_dir = std::move(*dir);
  }
  out.chat_echo_cancellation_disabled = flag(get("CHAT_ECHO_CANCELLATION_DISABLED"));
  out.chat_noise_cancellation_disabled = flag(get("CHAT_NOISE_CANCELLATION_DISABLED"));

  // `parse_world_config`.
  out.world.disabled = flag(get("WORLD_DISABLED"));
  out.world.prompt_disabled = flag(get("WORLD_PROMPT_DISABLED"));
  out.world.town_disabled = flag(get("WORLD_TOWN_DISABLED"));
  out.world.stories_disabled = flag(get("WORLD_STORIES_DISABLED"));
  out.world.stories_prompt_disabled = flag(get("WORLD_STORIES_PROMPT_DISABLED"));
  out.world.tick = Seconds{u64_of(get("WORLD_TICK_SECS")).value_or(300)};

  // `parse_chat_queue_config`: zero falls back like a value that does not parse, except for the
  // concurrency, where 0 claims nothing.
  const auto at_least_one = [](std::optional<std::uint64_t> v, std::uint64_t fallback) {
    return Seconds{v && *v >= 1 ? *v : fallback};
  };
  out.chat_queue.disabled = flag(get("CHAT_QUEUE_DISABLED"));
  out.chat_queue.tick = at_least_one(u64_of(get("CHAT_QUEUE_TICK_SECS")), 5);
  out.chat_queue.concurrency = u64_of(get("CHAT_QUEUE_CONCURRENCY")).value_or(4);
  out.chat_queue.claim_stale = at_least_one(u64_of(get("CHAT_QUEUE_CLAIM_STALE_SECS")), 300);
  if (const auto attempts = i64_of(get("CHAT_QUEUE_MAX_ATTEMPTS"));
      attempts && *attempts >= 1 && *attempts <= std::numeric_limits<std::int32_t>::max()) {
    out.chat_queue.max_attempts = static_cast<std::int32_t>(*attempts);
  }
  if (const auto cap = i64_of(get("CHAT_QUEUE_PENDING_CAP")); cap && *cap >= 1) {
    out.chat_queue.pending_cap = *cap;
  }
  out.chat_queue.generation_timeout = at_least_one(u64_of(get("CHAT_QUEUE_GEN_TIMEOUT_SECS")), 300);

  auto reaction_emoji = reaction::ReactionAllowlist::parse(get("CHAT_REACTION_EMOJI"));
  if (!reaction_emoji) {
    return std::unexpected(AnyhowError{.context = std::move(reaction_emoji.error()), .causes = {}});
  }
  out.reaction_emoji = std::move(*reaction_emoji);

  auto byok = secret("BYOK_CALLER_SECRET", get("BYOK_CALLER_SECRET"));
  if (!byok) {
    return std::unexpected(std::move(byok.error()));
  }
  out.byok_caller_secret = std::move(*byok);
  out.byok_allow_private_network = flag(get("BYOK_ALLOW_PRIVATE_NETWORK"));
  auto byoc = secret("BYOC_CALLER_SECRET", get("BYOC_CALLER_SECRET"));
  if (!byoc) {
    return std::unexpected(std::move(byoc.error()));
  }
  out.byoc_caller_secret = std::move(*byoc);

  // `caller_secret_env`, then `parse_caller_secret_config`.
  if (const auto raw = env("CALLER_SECRET")) {
    if (!core::is_valid_utf8(*raw)) {
      return refuse("CALLER_SECRET is not valid UTF-8");
    }
    if (const std::string_view trimmed = core::trim(*raw); !trimmed.empty()) {
      for (const std::string_view piece : split_commas(trimmed)) {
        if (const std::string_view entry = core::trim(piece); !entry.empty()) {
          out.caller_secrets.emplace_back(entry);
        }
      }
      if (out.caller_secrets.empty()) {
        return refuse("CALLER_SECRET is set but holds no secret");
      }
      if (std::ranges::any_of(out.caller_secrets,
                              [](const std::string& s) { return s.size() < kMinSecretLen; })) {
        return refuse(
            std::format("CALLER_SECRET entries must each be at least {} bytes", kMinSecretLen));
      }
    }
  }

  for (const auto& [name, slot] :
       std::array<std::pair<std::string_view, std::optional<std::string>*>, 4>{
           {
               {"INSIGHTS_EXPORT_SECRET", &out.insights_export_secret},
               {"FACTS_EXPORT_SECRET", &out.facts_export_secret},
               {"USER_ERASE_SECRET", &out.user_erase_secret},
               {"GENOME_WRITE_SECRET", &out.genome_write_secret},
           },
       }) {
    auto parsed = secret(name, get(name));
    if (!parsed) {
      return std::unexpected(std::move(parsed.error()));
    }
    *slot = std::move(*parsed);
  }

  // `parse_master_secrets`: `ADMIN_SECRET` must not open the erase route under another name.
  auto super_secret = secret("SUPER_SECRET", get("SUPER_SECRET"));
  if (!super_secret) {
    return std::unexpected(std::move(super_secret.error()));
  }
  auto admin_secret = secret("ADMIN_SECRET", get("ADMIN_SECRET"));
  if (!admin_secret) {
    return std::unexpected(std::move(admin_secret.error()));
  }
  if (*admin_secret) {
    if (*super_secret == *admin_secret) {
      return refuse("ADMIN_SECRET must differ from SUPER_SECRET");
    }
    if (const auto erase = get("USER_ERASE_SECRET");
        erase && core::trim(*erase) == **admin_secret) {
      return refuse("ADMIN_SECRET must differ from USER_ERASE_SECRET");
    }
  }
  out.super_secret = std::move(*super_secret);
  out.admin_secret = std::move(*admin_secret);

  // `parse_profile_rebuild_config`.
  out.profile_rebuild.tick = Seconds{flag(get("PROFILE_REBUILD_DISABLED"))
                                         ? 0
                                         : u64_of(get("PROFILE_REBUILD_TICK_SECS")).value_or(300)};
  out.profile_rebuild.idle = Seconds{u64_of(get("PROFILE_REBUILD_IDLE_SECS")).value_or(3600)};
  out.profile_rebuild.batch =
      std::max<std::int64_t>(i64_of(get("PROFILE_REBUILD_BATCH")).value_or(20), 1);

  // `parse_fact_grouping_config`.
  out.fact_grouping.tick = Seconds{flag(get("FACT_GROUPING_DISABLED"))
                                       ? 0
                                       : u64_of(get("FACT_GROUPING_TICK_SECS")).value_or(60)};
  out.fact_grouping.batch =
      std::clamp<std::int64_t>(i64_of(get("FACT_GROUPING_BATCH")).value_or(500), 1, 1000);
  if (const auto raw = get("FACT_GROUPING_THRESHOLD")) {
    if (const auto threshold = parse_f64(*raw);
        threshold && *threshold > 0.0 && *threshold <= 1.0) {
      out.fact_grouping.threshold = *threshold;
    }
  }
  return out;
}

// `Utf8Chunks::debug`, which `OsStr`'s `{:?}` writes on Unix.
std::string os_str_debug(std::string_view bytes) {
  const auto in = [](unsigned b, unsigned low, unsigned high) { return b >= low && b <= high; };
  std::string out = "\"";
  std::size_t valid_start = 0;
  const auto flush_valid = [&](std::size_t end) {
    const std::string quoted = core::json::debug_str(bytes.substr(valid_start, end - valid_start));
    // `escape_debug` escapes a single quote too, which the `{:?}` of a string does not.
    for (const char c : std::string_view{quoted}.substr(1, quoted.size() - 2)) {
      if (c == '\'') {
        out += "\\'";
      } else {
        out += c;
      }
    }
  };
  for (std::size_t i = 0; i < bytes.size();) {
    const auto lead = static_cast<unsigned char>(bytes[i]);
    std::size_t width = 0;
    unsigned low = 0x80U;
    unsigned high = 0xBFU;
    if (lead < 0x80U) {
      width = 1;
    } else if (in(lead, 0xC2U, 0xDFU)) {
      width = 2;
    } else if (in(lead, 0xE0U, 0xEFU)) {
      width = 3;
      low = lead == 0xE0U ? 0xA0U : 0x80U;
      high = lead == 0xEDU ? 0x9FU : 0xBFU;
    } else if (in(lead, 0xF0U, 0xF4U)) {
      width = 4;
      low = lead == 0xF0U ? 0x90U : 0x80U;
      high = lead == 0xF4U ? 0x8FU : 0xBFU;
    }
    // How many bytes from `i` on belong to a well-formed prefix of the sequence.
    std::size_t length = 1;
    while (length < width && i + length < bytes.size() &&
           in(static_cast<unsigned char>(bytes[i + length]), low, high)) {
      low = 0x80U;
      high = 0xBFU;
      ++length;
    }
    if (width != 0 && length == width) {
      i += length;
      continue;
    }
    flush_valid(i);
    for (std::size_t k = 0; k < length; ++k) {
      out += std::format("\\x{:02X}", static_cast<unsigned char>(bytes[i + k]));
    }
    i += length;
    valid_start = i;
  }
  flush_valid(bytes.size());
  out += '"';
  return out;
}

std::string not_unicode_text(std::string_view bytes) {
  return "environment variable was not valid unicode: " + os_str_debug(bytes);
}

} // namespace eros::server::config
