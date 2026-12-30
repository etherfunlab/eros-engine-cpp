// SPDX-License-Identifier: MIT
// Upstream's `ServerConfig::from_env` and its parsers (`state.rs`), and `std::env::var` with
// anyhow's context.
#include "config/env.hpp"
#include "log.hpp"

#include "eros/core/affinity.hpp"
#include "eros/store/options.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using eros::server::render;
using eros::server::config::Env;
using eros::server::config::Gate;
using eros::server::config::read_env;
using eros::server::config::required;
using eros::server::config::Seconds;

using Variables = std::map<std::string, std::string, std::less<>>;

eros::store::EnvLookup variables(Variables values) {
  return [values = std::move(values)](std::string_view name) -> std::optional<std::string> {
    const auto found = values.find(name);
    if (found == values.end()) {
      return std::nullopt;
    }
    return found->second;
  };
}

// The configuration `values` give; the log lines it wrote go to `logged`.
Env env_of(Variables values, std::ostringstream* logged = nullptr) {
  std::ostringstream sink;
  std::ostringstream err;
  eros::server::log::init(variables({}), logged != nullptr ? *logged : sink, err);
  auto env = read_env(variables(std::move(values)));
  if (!env) {
    FAIL(render(env.error()));
  }
  return std::move(*env);
}

// The text `read_env` refuses `values` with.
std::string refusal(Variables values) {
  std::ostringstream sink;
  std::ostringstream err;
  eros::server::log::init(variables({}), sink, err);
  const auto env = read_env(variables(std::move(values)));
  REQUIRE_FALSE(env.has_value());
  REQUIRE(env.error().causes.empty());
  return env.error().context;
}

} // namespace

TEST_CASE("env::defaults_match_upstream") {
  const Env env = env_of({});
  const eros::core::AffinityTuning tuning;
  CHECK(env.affinity_tuning.grade_unit_bond == tuning.grade_unit_bond);
  CHECK(env.affinity_tuning.tier_decay == tuning.tier_decay);
  CHECK(env.affinity_tuning.activity_turn_cap_mid == tuning.activity_turn_cap_mid);
  CHECK(env.bind_addr == "0.0.0.0:8080");
  CHECK(env.dreaming_tick == Seconds{300});
  CHECK(env.dreaming_idle_threshold == Seconds{3600});
  CHECK(env.dreaming_claim_stale_threshold == Seconds{600});
  CHECK_FALSE(env.dreaming_voice_disabled);
  CHECK(env.openrouter_usage_hidden_keys.empty());
  CHECK_FALSE(env.snapshot.disabled);
  CHECK(env.snapshot.cron == "0 0 23 * * *");
  CHECK(env.snapshot.tz.name() == "Asia/Singapore");
  CHECK_FALSE(env.prompt_log_dir.has_value());
  CHECK_FALSE(env.chat_echo_cancellation_disabled);
  CHECK_FALSE(env.chat_noise_cancellation_disabled);
  CHECK_FALSE(env.world.disabled);
  CHECK_FALSE(env.world.prompt_disabled);
  CHECK_FALSE(env.world.town_disabled);
  CHECK_FALSE(env.world.stories_disabled);
  CHECK_FALSE(env.world.stories_prompt_disabled);
  CHECK(env.world.tick == Seconds{300});
  CHECK_FALSE(env.chat_queue.disabled);
  CHECK(env.chat_queue.tick == Seconds{5});
  CHECK(env.chat_queue.concurrency == 4);
  CHECK(env.chat_queue.claim_stale == Seconds{300});
  CHECK(env.chat_queue.max_attempts == 3);
  CHECK(env.chat_queue.pending_cap == 20);
  CHECK(env.chat_queue.generation_timeout == Seconds{300});
  CHECK_FALSE(env.reaction_emoji.has_value());
  CHECK_FALSE(env.byok_caller_secret.has_value());
  CHECK_FALSE(env.byok_allow_private_network);
  CHECK_FALSE(env.byoc_caller_secret.has_value());
  CHECK(env.caller_secrets.empty());
  CHECK_FALSE(env.insights_export_secret.has_value());
  CHECK_FALSE(env.facts_export_secret.has_value());
  CHECK_FALSE(env.user_erase_secret.has_value());
  CHECK_FALSE(env.genome_write_secret.has_value());
  CHECK_FALSE(env.super_secret.has_value());
  CHECK_FALSE(env.admin_secret.has_value());
  CHECK(env.profile_rebuild.tick == Seconds{300});
  CHECK(env.profile_rebuild.idle == Seconds{3600});
  CHECK(env.profile_rebuild.claim_stale == Seconds{600});
  CHECK(env.profile_rebuild.batch == 20);
  CHECK(env.fact_grouping.tick == Seconds{60});
  CHECK(env.fact_grouping.batch == 500);
  CHECK(env.fact_grouping.threshold == 0.96);
}

TEST_CASE("env::missing_database_url_is_anyhow_text") {
  const auto got = required(variables({}), "DATABASE_URL");
  REQUIRE_FALSE(got.has_value());
  CHECK(render(got.error()) ==
        "Error: DATABASE_URL is required\n\nCaused by:\n    environment variable not found\n");
  CHECK(required(variables({{"DATABASE_URL", "postgres://x"}}), "DATABASE_URL") == "postgres://x");
}

TEST_CASE("env::value_not_utf8_is_unset_or_not_unicode") {
  const auto got = required(variables({{"DATABASE_URL", "post\xff'\"x"}}), "DATABASE_URL");
  REQUIRE_FALSE(got.has_value());
  CHECK(render(got.error()) == "Error: DATABASE_URL is required\n\nCaused by:\n    environment "
                               "variable was not valid unicode: \"post\\xFF\\'\\\"x\"\n");
  // `std::env::var(..).ok()` reads it as unset.
  CHECK(env_of({{"BIND_ADDR", "\xff"}}).bind_addr == "0.0.0.0:8080");
}

TEST_CASE("env::flags_are_exactly_1_or_true") {
  CHECK(env_of({{"DREAMING_VOICE_DISABLED", "1"}}).dreaming_voice_disabled);
  CHECK(env_of({{"DREAMING_VOICE_DISABLED", "true"}}).dreaming_voice_disabled);
  CHECK_FALSE(env_of({{"DREAMING_VOICE_DISABLED", "TRUE"}}).dreaming_voice_disabled);
  CHECK_FALSE(env_of({{"DREAMING_VOICE_DISABLED", "yes"}}).dreaming_voice_disabled);
  CHECK(env_of({{"WORLD_TOWN_DISABLED", "true"}}).world.town_disabled);
  CHECK(env_of({{"CHAT_QUEUE_DISABLED", "1"}}).chat_queue.disabled);
  CHECK(env_of({{"BYOK_ALLOW_PRIVATE_NETWORK", "true"}}).byok_allow_private_network);
  // `SNAPSHOT_DISABLED` takes `1` only.
  CHECK(env_of({{"SNAPSHOT_DISABLED", "1"}}).snapshot.disabled);
  CHECK_FALSE(env_of({{"SNAPSHOT_DISABLED", "true"}}).snapshot.disabled);
  // A disabling flag zeroes the sweeper's tick.
  CHECK(env_of({{"DREAMING_DISABLED", "true"}, {"DREAMING_TICK_SECS", "9"}}).dreaming_tick ==
        Seconds{0});
  CHECK(env_of({{"PROFILE_REBUILD_DISABLED", "1"}}).profile_rebuild.tick == Seconds{0});
  CHECK(env_of({{"FACT_GROUPING_DISABLED", "true"}}).fact_grouping.tick == Seconds{0});
}

TEST_CASE("env::numbers_parse_as_rust_and_fall_back") {
  CHECK(env_of({{"DREAMING_TICK_SECS", "+7"}}).dreaming_tick == Seconds{7});
  CHECK(env_of({{"DREAMING_TICK_SECS", " 7"}}).dreaming_tick == Seconds{300});
  CHECK(env_of({{"DREAMING_TICK_SECS", "-1"}}).dreaming_tick == Seconds{300});
  CHECK(env_of({{"DREAMING_TICK_SECS", "0"}}).dreaming_tick == Seconds{0});
  CHECK(env_of({{"WORLD_TICK_SECS", "18446744073709551615"}}).world.tick ==
        Seconds{18446744073709551615U});
  CHECK(env_of({{"WORLD_TICK_SECS", "18446744073709551616"}}).world.tick == Seconds{300});
  // The queue's seconds, attempts and cap need at least 1; its concurrency may be 0.
  const Env queue = env_of({
      {"CHAT_QUEUE_TICK_SECS", "0"},
      {"CHAT_QUEUE_CONCURRENCY", "0"},
      {"CHAT_QUEUE_CLAIM_STALE_SECS", "x"},
      {"CHAT_QUEUE_MAX_ATTEMPTS", "0"},
      {"CHAT_QUEUE_PENDING_CAP", "-5"},
      {"CHAT_QUEUE_GEN_TIMEOUT_SECS", "12"},
  });
  CHECK(queue.chat_queue.tick == Seconds{5});
  CHECK(queue.chat_queue.concurrency == 0);
  CHECK(queue.chat_queue.claim_stale == Seconds{300});
  CHECK(queue.chat_queue.max_attempts == 3);
  CHECK(queue.chat_queue.pending_cap == 20);
  CHECK(queue.chat_queue.generation_timeout == Seconds{12});
  CHECK(env_of({{"CHAT_QUEUE_MAX_ATTEMPTS", "-2"}}).chat_queue.max_attempts == 3);
  CHECK(env_of({{"CHAT_QUEUE_MAX_ATTEMPTS", "7"}}).chat_queue.max_attempts == 7);
  // Profile batches are at least 1; fact batches are clamped to 1..=1000.
  CHECK(env_of({{"PROFILE_REBUILD_BATCH", "-3"}}).profile_rebuild.batch == 1);
  CHECK(env_of({{"PROFILE_REBUILD_BATCH", "x"}}).profile_rebuild.batch == 20);
  CHECK(env_of({{"FACT_GROUPING_BATCH", "5000"}}).fact_grouping.batch == 1000);
  CHECK(env_of({{"FACT_GROUPING_BATCH", "0"}}).fact_grouping.batch == 1);
  // A threshold must lie in (0, 1].
  CHECK(env_of({{"FACT_GROUPING_THRESHOLD", "1"}}).fact_grouping.threshold == 1.0);
  CHECK(env_of({{"FACT_GROUPING_THRESHOLD", ".5"}}).fact_grouping.threshold == 0.5);
  CHECK(env_of({{"FACT_GROUPING_THRESHOLD", "0"}}).fact_grouping.threshold == 0.96);
  CHECK(env_of({{"FACT_GROUPING_THRESHOLD", "NaN"}}).fact_grouping.threshold == 0.96);
  CHECK(env_of({{"FACT_GROUPING_THRESHOLD", "0x1p-1"}}).fact_grouping.threshold == 0.96);
  CHECK(env_of({{"FACT_GROUPING_THRESHOLD", "9e-1"}}).fact_grouping.threshold == 0.9);
}

TEST_CASE("env::text_values") {
  const Env env = env_of({
      {"BIND_ADDR", "localhost:9"},
      {"OPENROUTER_USAGE_HIDDEN_KEYS", " cost , ,is_byok,cost"},
      {"PROMPT_LOG_DIR", "/tmp/prompts"},
      {"SNAPSHOT_CRON", "bogus"},
      {"SNAPSHOT_TZ", "Europe/Dublin"},
      {"CHAT_REACTION_EMOJI", "❤,👍"},
  });
  CHECK(env.bind_addr == "localhost:9");
  CHECK(env.openrouter_usage_hidden_keys == std::set<std::string, std::less<>>{"cost", "is_byok"});
  CHECK(env.prompt_log_dir == "/tmp/prompts");
  CHECK(env.snapshot.cron == "bogus");
  CHECK(env.snapshot.tz.name() == "Europe/Dublin");
  CHECK(env.reaction_emoji.transform([](const auto& allowlist) {
    return std::vector<std::string_view>(allowlist.listing().begin(), allowlist.listing().end());
  }) == std::vector<std::string_view>{"\u2764\uFE0F", "👍"});
  // An empty directory is no directory; a zone chrono-tz refuses keeps the default.
  CHECK_FALSE(env_of({{"PROMPT_LOG_DIR", ""}}).prompt_log_dir.has_value());
  CHECK(env_of({{"SNAPSHOT_TZ", "europe/dublin"}}).snapshot.tz.name() == "Asia/Singapore");
}

TEST_CASE("env::secrets_are_trimmed_and_blank_is_unset") {
  const std::string kSecret(32, 's');
  const std::string kOther(32, 'o');
  const Env env = env_of({
      {"BYOK_CALLER_SECRET", "  " + kSecret + "\t"},
      {"BYOC_CALLER_SECRET", "   "},
      {"INSIGHTS_EXPORT_SECRET", kSecret},
      {"CALLER_SECRET", " " + kSecret + " , ," + kOther},
  });
  CHECK(env.byok_caller_secret == kSecret);
  CHECK_FALSE(env.byoc_caller_secret.has_value());
  CHECK(env.insights_export_secret == kSecret);
  CHECK(env.caller_secrets == std::vector<std::string>{kSecret, kOther});
  CHECK(env_of({{"CALLER_SECRET", "  "}}).caller_secrets.empty());
}

TEST_CASE("env::secrets_that_refuse_boot") {
  const std::string kSecret(32, 's');
  CHECK(refusal({{"BYOK_CALLER_SECRET", "short"}}) ==
        "BYOK_CALLER_SECRET must be at least 32 bytes");
  CHECK(refusal({{"BYOC_CALLER_SECRET", "short"}}) ==
        "BYOC_CALLER_SECRET must be at least 32 bytes");
  CHECK(refusal({{"CALLER_SECRET", "\xff"}}) == "CALLER_SECRET is not valid UTF-8");
  CHECK(refusal({{"CALLER_SECRET", " , ,"}}) == "CALLER_SECRET is set but holds no secret");
  CHECK(refusal({{"CALLER_SECRET", kSecret + ",short"}}) ==
        "CALLER_SECRET entries must each be at least 32 bytes");
  for (const std::string_view name : {
           "INSIGHTS_EXPORT_SECRET",
           "FACTS_EXPORT_SECRET",
           "USER_ERASE_SECRET",
           "GENOME_WRITE_SECRET",
           "SUPER_SECRET",
           "ADMIN_SECRET",
       }) {
    CHECK(refusal({{std::string{name}, "short"}}) ==
          std::string{name} + " must be at least 32 bytes");
  }
  CHECK(refusal({{"SUPER_SECRET", kSecret}, {"ADMIN_SECRET", kSecret}}) ==
        "ADMIN_SECRET must differ from SUPER_SECRET");
  CHECK(refusal({{"USER_ERASE_SECRET", " " + kSecret}, {"ADMIN_SECRET", kSecret}}) ==
        "ADMIN_SECRET must differ from USER_ERASE_SECRET");
  // The first field in upstream's order refuses: BYOK comes before the caller gate, the caller
  // gate before the service secrets, and those before the master keys.
  CHECK(refusal({{"CALLER_SECRET", "short"}, {"BYOK_CALLER_SECRET", "short"}}) ==
        "BYOK_CALLER_SECRET must be at least 32 bytes");
  CHECK(refusal({{"SUPER_SECRET", "short"}, {"CALLER_SECRET", "short"}}) ==
        "CALLER_SECRET entries must each be at least 32 bytes");
  CHECK(refusal({{"ADMIN_SECRET", "short"}, {"GENOME_WRITE_SECRET", "short"}}) ==
        "GENOME_WRITE_SECRET must be at least 32 bytes");
}

// `ReactionAllowlist::parse` refuses boot with the entry's `{:?}`; a value that is not UTF-8 is
// unset, and allows every emoji.
TEST_CASE("env::reaction_emoji_that_refuses_boot") {
  CHECK(refusal({{"CHAT_REACTION_EMOJI", "👍, nope"}}) ==
        R"(CHAT_REACTION_EMOJI: "nope" is not a single standard emoji)");
  CHECK(refusal({{"CHAT_REACTION_EMOJI", "👍👍"}}) ==
        R"(CHAT_REACTION_EMOJI: "👍👍" is not a single standard emoji)");
  CHECK(refusal({{"CHAT_REACTION_EMOJI", "👍\u200D,🔥"}}) ==
        R"(CHAT_REACTION_EMOJI: "👍\u{200d}" is not a single standard emoji)");
  CHECK_FALSE(env_of({{"CHAT_REACTION_EMOJI", "\xff"}}).reaction_emoji.has_value());
  CHECK_FALSE(env_of({{"CHAT_REACTION_EMOJI", " , ,"}}).reaction_emoji.has_value());
}

// The allowlist is read after the chat queue and before BYOK, so it refuses first.
TEST_CASE("env::reaction_emoji_refuses_before_byok") {
  CHECK(refusal({{"BYOK_CALLER_SECRET", "short"}, {"CHAT_REACTION_EMOJI", "nope"}}) ==
        R"(CHAT_REACTION_EMOJI: "nope" is not a single standard emoji)");
  CHECK(refusal({{"BYOK_CALLER_SECRET", "short"}, {"CHAT_REACTION_EMOJI", "👍"}}) ==
        "BYOK_CALLER_SECRET must be at least 32 bytes");
}

TEST_CASE("env::keys_follow_the_gate_rule") {
  const std::string kSecret(32, 's');
  const std::string kOther(32, 'o');
  const std::string kThird(32, 't');
  const Env none = env_of({});
  CHECK(none.keys(Gate::Caller).empty());
  CHECK(none.keys(Gate::Byok).empty());

  const Env masters = env_of({{"SUPER_SECRET", kSecret}, {"ADMIN_SECRET", kOther}});
  // A master key turns a feature on, but not the caller gate.
  CHECK(masters.keys(Gate::Caller).empty());
  CHECK(masters.keys(Gate::Byok) == std::vector<std::string_view>{kSecret, kOther});
  CHECK(masters.keys(Gate::UserErase) == std::vector<std::string_view>{kSecret});

  const Env all = env_of({
      {"SUPER_SECRET", kSecret},
      {"ADMIN_SECRET", kOther},
      {"CALLER_SECRET", kThird},
      {"GENOME_WRITE_SECRET", kThird},
  });
  CHECK(all.keys(Gate::Caller) == std::vector<std::string_view>{kThird, kSecret, kOther});
  CHECK(all.keys(Gate::GenomeWrite) == std::vector<std::string_view>{kThird, kSecret, kOther});
}

TEST_CASE("env::affinity_knobs_apply_in_domain_and_warn_outside") {
  std::ostringstream logged;
  const Env env = env_of(
      {
          {"AFFINITY_NEG_FACTOR", " 2.5 "},
          {"AFFINITY_FLOOR_RATIO", "0.5"},
          {"AFFINITY_CROSS_PENALTY_START", "1"},
          {"AFFINITY_TIME_DECAY_RATE", "inf"},
          {"AFFINITY_ACTIVITY_TURN_CAP_SHORT", "7"},
          {"AFFINITY_ACTIVITY_TURN_CAP_MID", "-1"},
          {"AFFINITY_TIER_DECAY", "1, 0.5,0.25,0.1,0"},
      },
      &logged);
  const eros::core::AffinityTuning defaults;
  CHECK(env.affinity_tuning.neg_factor == 2.5);
  CHECK(env.affinity_tuning.floor_ratio == defaults.floor_ratio);
  CHECK(env.affinity_tuning.cross_penalty_start == defaults.cross_penalty_start);
  CHECK(env.affinity_tuning.time_decay_rate == defaults.time_decay_rate);
  CHECK(env.affinity_tuning.activity_turn_cap_short == 7);
  CHECK(env.affinity_tuning.activity_turn_cap_mid == defaults.activity_turn_cap_mid);
  CHECK(env.affinity_tuning.tier_decay == std::array<double, 5>{1, 0.5, 0.25, 0.1, 0});
  const std::string text = logged.str();
  CHECK(text.contains(
      " WARN eros_engine_cpp::state: invalid AFFINITY_FLOOR_RATIO=\"0.5\"; keeping default 0.2\n"));
  CHECK(text.contains("invalid AFFINITY_CROSS_PENALTY_START=\"1\"; keeping default 0.35\n"));
  CHECK(text.contains("invalid AFFINITY_TIME_DECAY_RATE=\"inf\"; keeping default 0.02\n"));
  CHECK(text.contains("invalid AFFINITY_ACTIVITY_TURN_CAP_MID=\"-1\"; keeping default 32\n"));
  CHECK_FALSE(text.contains("AFFINITY_NEG_FACTOR"));

  std::ostringstream table;
  const Env four = env_of({{"AFFINITY_TIER_DECAY", "1,1,1,1"}}, &table);
  CHECK(four.affinity_tuning.tier_decay == defaults.tier_decay);
  CHECK(table.str().contains("invalid AFFINITY_TIER_DECAY=\"1,1,1,1\"; keeping default table\n"));
}
