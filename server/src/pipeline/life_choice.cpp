// SPDX-License-Identifier: MIT
#include "pipeline/life_choice.hpp"

#include "app_state.hpp"
#include "error.hpp"
#include "log.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/proactive.hpp"
#include "pipeline/proactive_cue.hpp"
#include "prompt/holiday.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/debug_str.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/life_choices.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline::life_choice {

namespace asio = boost::asio;

namespace {

namespace affinity_repo = store::repo::affinity;
namespace events = store::repo::events;
namespace life_choices = store::repo::life_choices;
using core::AffinityLine;
using core::Duration;
using core::EventKind;
using core::RelationshipStatus;
using core::StatusAsk;
using log::kTarget;

// Positive line growth while a cold war lasts.
constexpr double SLOWED_GROWTH = 0.5;
// A judged turn is warm when its warmth and its patience are both above this; `confess` reads its
// warmth alone and `partner_up` its patience alone.
constexpr double WARM = 0.7;
// How many of the newest judged turns a sleep ask, a trip and a formal dinner want warm.
constexpr std::size_t WARM_STREAK = 3;
constexpr std::uint8_t CONFESS_MIN_CHEM_TIER = 3;
constexpr std::uint8_t PARTNER_MIN_BOND_TIER = 3;
// Days `confess` and `partner_up` wait after a status change and after the kind's last answer.
constexpr std::int64_t STATUS_COOLDOWN_DAYS = 14;
constexpr std::int64_t PROPOSE_COOLDOWN_DAYS = 14;
constexpr std::int64_t PROPOSE_WINDOW = 8;
constexpr std::uint8_t TRAVEL_MIN_BOND_TIER = 3;
constexpr std::int64_t TRAVEL_COOLDOWN_DAYS = 14;
// A bath wants `BATHE_HITS` turns of the window at `BATHE_WARMTH` or more, an everyday meal as many
// at `EAT_WARMTH`.
constexpr std::int64_t BATHE_WINDOW = 7;
constexpr std::int64_t BATHE_HITS = 3;
constexpr double BATHE_WARMTH = 0.5;
constexpr std::int64_t BATHE_COOLDOWN_DAYS = 7;
constexpr std::uint8_t EAT_MIN_BOND_TIER = 2;
constexpr double EAT_WARMTH = 0.45;
constexpr std::int64_t EAT_COOLDOWN_DAYS = 3;
constexpr std::uint8_t FORMAL_DINNER_MIN_CHEM_TIER = 3;
constexpr std::int64_t FORMAL_DINNER_COOLDOWN_DAYS = 14;
// Minutes after a police event started in which she can still say she was arrested.
constexpr std::int64_t BAIL_WINDOW_MINUTES = 60;
// How much of a time zone that does not parse the log shows.
constexpr std::size_t MAX_RAW_LEN = 64;

template <class T> using Checked = asio::awaitable<std::expected<T, AppError>>;

// The `?` of a repository call.
template <class T> std::expected<T, AppError> lift(std::expected<T, store::Error> read) {
  return std::move(read).transform_error(AppError::sqlx);
}

// The turn the checks run after.
struct Judged {
  AppState state;
  core::Uuid session_id;
  core::Uuid user_id;
  core::Uuid instance_id;
  core::CompanionPersona persona;
};
using Turn = std::shared_ptr<const Judged>;

// An ask that is due, the streak anchor its check read, and the check's moment.
struct Ask {
  LifeChoiceKind kind{};
  std::optional<core::Timestamp> anchor_seen;
  core::Timestamp now = {};
};
using Due = std::optional<Ask>;

// Whether she is apart from the user, by a separation she agreed to or because she was taken away:
// at `at_message`'s `sent_at`, or at `now` without one.
Checked<bool> separated(store::Pool pool, core::Uuid instance_id,
                        std::optional<core::Uuid> at_message, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto current =
      lift(co_await events::current(pool, instance_id, at_message, now, std::nullopt));
  if (!current) {
    co_return std::unexpected(current.error());
  }
  co_return current->foreground && (current->foreground->kind == EventKind::TakingSpace ||
                                    current->foreground->kind == EventKind::TakenAway);
}

// The session's affinity with its time decay applied and its endpoints refreshed. None without a
// row, and when the read fails, which is logged.
asio::awaitable<std::optional<core::Affinity>> load_decayed(Turn turn) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto affinity = lift(co_await affinity_repo::load(turn->state.pool, turn->session_id));
  if (!affinity) {
    log::warn(kTarget, std::format("life-choice affinity read failed: {} session_id={}",
                                   to_string(affinity.error()), turn->session_id.to_string()));
    co_return std::nullopt;
  }
  if (*affinity) {
    (*affinity)->apply_time_decay();
    (*affinity)->refresh_endpoints(turn->state.config->affinity_tuning);
  }
  co_return *std::move(affinity);
}

// Whether the session takes part in her choices and the cold war: a text session of a genome
// instance. Upstream goes on to look for a BYOC instance, which takes no part either.
Checked<bool> session_eligible(Turn turn) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto session =
      lift(co_await store::repo::chat::get_session(turn->state.pool, turn->session_id));
  if (!session) {
    co_return std::unexpected(session.error());
  }
  if (!*session || (*session)->channel != "text") {
    co_return false;
  }
  const auto genome =
      lift(co_await store::repo::persona::load_companion(turn->state.pool, turn->instance_id));
  if (!genome) {
    co_return std::unexpected(genome.error());
  }
  co_return genome->has_value();
}

// Whether she is free to put a choice to the user: nothing pending on the instance, no separation
// or date under way, and the session takes part.
Checked<bool> runway_clear(Turn turn, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto pending =
      lift(co_await life_choices::pending_for_instance(turn->state.pool, turn->instance_id, now));
  if (!pending) {
    co_return std::unexpected(pending.error());
  }
  if (*pending) {
    co_return false;
  }
  const auto apart = co_await separated(turn->state.pool, turn->instance_id, std::nullopt, now);
  if (!apart) {
    co_return std::unexpected(apart.error());
  }
  if (*apart) {
    co_return false;
  }
  const auto dating = lift(co_await store::repo::activity::date_on(
      turn->state.pool, turn->instance_id, std::nullopt, now));
  if (!dating) {
    co_return std::unexpected(dating.error());
  }
  if (*dating) {
    co_return false;
  }
  co_return co_await session_eligible(turn);
}

// `ask` when the runway is clear.
Checked<Due> when_clear(Turn turn, core::Timestamp now, Ask ask) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto clear = co_await runway_clear(turn, now);
  if (!clear) {
    co_return std::unexpected(clear.error());
  }
  if (!*clear) {
    co_return std::nullopt;
  }
  ask.now = now;
  co_return ask;
}

// The session's streak anchor, and its newest judged turns after it, newest first.
struct Streak {
  std::optional<core::Timestamp> since;
  std::vector<JudgedEndpoints> judged;

  // The judge's patience levels.
  [[nodiscard]] std::vector<std::int16_t> levels() const {
    std::vector<std::int16_t> out;
    out.reserve(judged.size());
    for (const JudgedEndpoints& turn : judged) {
      out.push_back(turn.patience_grade);
    }
    return out;
  }
};

Checked<Streak> streak_of(Turn turn, std::int64_t window) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto since = lift(co_await life_choices::streak_anchor(turn->state.pool, turn->session_id));
  if (!since) {
    co_return std::unexpected(since.error());
  }
  auto judged = lift(co_await affinity_repo::last_judged_endpoints(
      turn->state.pool, turn->session_id, *since, window));
  if (!judged) {
    co_return std::unexpected(judged.error());
  }
  co_return Streak{.since = *since, .judged = std::move(*judged)};
}

// Whether the scopes the session's newest reply recorded mark the pair as romantic.
Checked<bool> romance_recorded(Turn turn) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto scopes =
      lift(co_await store::repo::chat::latest_scopes(turn->state.pool, turn->session_id));
  if (!scopes) {
    co_return std::unexpected(scopes.error());
  }
  co_return *scopes&& core::romance_compatible((*scopes)->second);
}

bool is_warm(const JudgedEndpoints& e) { return e.warmth > WARM && e.patience > WARM; }

// Whether the newest `n` all pass; false when there are fewer.
template <class Pred>
bool newest_n(std::span<const JudgedEndpoints> endpoints, std::size_t n, Pred pred) {
  return endpoints.size() >= n && std::ranges::all_of(endpoints.first(n), pred);
}

// The text under `key` of a row's metadata.
std::optional<std::string> text_of(const std::optional<core::Value>& metadata,
                                   std::string_view key) {
  if (!metadata || !metadata->is_object()) {
    return std::nullopt;
  }
  const auto found = metadata->find(key);
  if (found == metadata->end() || !found->is_string()) {
    return std::nullopt;
  }
  return found->get<std::string>();
}

// Her words on an occasion, through the proactive path. The locale and the tier are the ones the
// newest user row recorded. An ask is written under the scopes the pair's replies recorded, a pair
// with none reading as romance-compatible; the cold-war message under the defaults. True when it
// was written: a reply that is blank or strips to nothing writes nothing. An ask is made again on a
// later turn that calls for it; the cold-war message is not, its flag already committed.
Checked<bool> speak(Turn turn, core::Timestamp now, proactive::Occasion occasion) {
  const store::Pool& pool = turn->state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto read = lift(co_await store::repo::chat::latest_user_message(pool, turn->session_id));
  if (!read) {
    co_return std::unexpected(read.error());
  }
  const std::optional<store::repo::chat::ChatMessage>& latest = *read;
  const std::optional<core::Value> recorded = latest ? latest->metadata : std::nullopt;
  const auto timezone = text_of(recorded, "user_timezone");
  const auto country = text_of(recorded, "user_country");
  const auto region = text_of(recorded, "user_region");
  core::Value metadata = core::Value::object();
  holiday::record_raw(metadata, timezone, country, region);

  core::MemoryScope memory_scope = core::MemoryScope_default();
  core::AffinityScope affinity_scope = core::AffinityScope::bond();
  if (std::holds_alternative<proactive::Occasion::LifeChoice>(occasion.value)) {
    affinity_scope = core::AffinityScope::full();
    const auto scopes = lift(co_await store::repo::chat::latest_scopes(pool, turn->session_id));
    if (!scopes) {
      co_return std::unexpected(scopes.error());
    }
    if (*scopes) {
      std::tie(memory_scope, affinity_scope) = **scopes;
    }
  }

  // Upstream draws from its thread's source.
  ThreadRng rng;
  const auto spoken = co_await proactive::greet(
      turn->state,
      proactive::Greeting{
          .session_id = turn->session_id,
          .user_id = turn->user_id,
          .instance_id = turn->instance_id,
          .persona = turn->persona,
          .now = prompt::NowContext::for_user(
              holiday::UserLocale::resolve(timezone, country, region), now),
          .occasion = std::move(occasion),
          .recall_query = latest ? handlers::recall_query_text(*latest) : std::string{},
          .since = now,
          .tier = text_of(recorded, "tier"),
          .memory_scope = memory_scope,
          .affinity_scope = affinity_scope,
          .metadata = std::move(metadata),
      },
      &rng);
  if (!spoken) {
    co_return std::unexpected(spoken.error());
  }
  co_return spoken->has_value();
}

// `try_bail`: a persona who loves stealing, whose newest police event started within the hour and
// ends in an arrest, once for that event; not while she is with the user.
Checked<Due> try_bail(Turn turn) {
  if (!turn->state.model_config->pde_ghosting_enabled() ||
      !prompt::persona_traits(turn->persona).loves_stealing) {
    co_return std::nullopt;
  }
  const store::Pool& pool = turn->state.pool;
  const core::Timestamp now = core::utc_now();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto recent = lift(co_await events::recent(pool, turn->instance_id,
                                                   now - Duration::minutes(BAIL_WINDOW_MINUTES)));
  if (!recent) {
    co_return std::unexpected(recent.error());
  }
  const auto police = std::ranges::find_if(*recent, [now](const events::EventRecord& e) {
    return e.kind == EventKind::PoliceEncounter && e.started_at <= now;
  });
  if (police == recent->end() || !arrested(police->id)) {
    co_return std::nullopt;
  }
  const auto current =
      lift(co_await events::current(pool, turn->instance_id, std::nullopt, now, std::nullopt));
  if (!current) {
    co_return std::unexpected(current.error());
  }
  if ((current->foreground && core::is_shared(current->foreground->kind)) ||
      (current->background && current->background->kind == EventKind::TravelingTogether)) {
    co_return std::nullopt;
  }
  const auto asked = lift(co_await life_choices::asked_since(
      pool, turn->instance_id, LifeChoiceKind::BailOut, police->started_at));
  if (!asked) {
    co_return std::unexpected(asked.error());
  }
  if (*asked) {
    co_return std::nullopt;
  }
  const auto clear = co_await runway_clear(turn, now);
  if (!clear) {
    co_return std::unexpected(clear.error());
  }
  if (!*clear) {
    co_return std::nullopt;
  }
  const auto anchor = lift(co_await life_choices::streak_anchor(pool, turn->session_id));
  if (!anchor) {
    co_return std::unexpected(anchor.error());
  }
  co_return Ask{.kind = LifeChoiceKind::BailOut, .anchor_seen = *anchor, .now = now};
}

// `try_cold_war`: starts or ends the session's cold war on the judge's patience levels. The flag is
// committed before she speaks. True when it was written.
Checked<bool> try_cold_war(Turn turn, core::Affinity affinity) {
  const core::Timestamp now = core::utc_now();
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto streak = co_await streak_of(turn, static_cast<std::int64_t>(core::COLD_WAR_WINDOW));
  if (!streak) {
    co_return std::unexpected(streak.error());
  }
  const std::vector<std::int16_t> levels = streak->levels();
  const bool on = affinity.relationship.cold_war();
  const bool moves = on ? core::cold_war_ends(levels, prompt::persona_avoidant(turn->persona))
                        : core::cold_war_starts(levels);
  if (!moves) {
    co_return false;
  }
  const auto eligible = co_await session_eligible(turn);
  if (!eligible) {
    co_return std::unexpected(eligible.error());
  }
  if (!*eligible) {
    co_return false;
  }
  const auto written =
      lift(co_await affinity_repo::set_cold_war(turn->state.pool, turn->session_id, !on, now));
  if (!written) {
    co_return std::unexpected(written.error());
  }
  if (!*written) {
    co_return false;
  }
  const std::string session = turn->session_id.to_string();
  if (on) {
    log::info(kTarget, std::format("the cold war ended session_id={}", session));
    co_return true;
  }
  log::info(kTarget, std::format("a cold war started session_id={}", session));
  const auto said = co_await speak(turn, now, proactive::Occasion::ColdWar{});
  if (!said) {
    log::warn(kTarget, std::format("the cold war started, its message failed: {} session_id={}",
                                   to_string(said.error()), session));
  } else if (!*said) {
    log::warn(kTarget,
              std::format("the cold war started with nothing said session_id={}", session));
  }
  co_return true;
}

// `try_break_up`: a breakable status in a cold war, and the newest three levels since the streak
// anchor all the lowest.
Checked<Due> try_break_up(Turn turn, core::Affinity affinity) {
  const core::Timestamp now = core::utc_now();
  if (!affinity.relationship.cold_war() || !core::is_breakable(affinity.relationship.status)) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto streak = co_await streak_of(turn, static_cast<std::int64_t>(core::COLD_WAR_WINDOW));
  if (!streak) {
    co_return std::unexpected(streak.error());
  }
  if (!core::wants_break_up(streak->levels())) {
    co_return std::nullopt;
  }
  co_return co_await when_clear(turn, now,
                                {.kind = LifeChoiceKind::BreakUp, .anchor_seen = streak->since});
}

// `status_ask_waits`: whether the session's status changed, or `kind` was answered in any way,
// within the cooldown.
Checked<bool> status_ask_waits(Turn turn, LifeChoiceKind kind, core::Timestamp now) {
  const core::Timestamp cooled = now - Duration::days(STATUS_COOLDOWN_DAYS);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto changed =
      lift(co_await affinity_repo::latest_status_change(turn->state.pool, turn->session_id));
  if (!changed) {
    co_return std::unexpected(changed.error());
  }
  if (*changed && **changed > cooled) {
    co_return true;
  }
  co_return lift(
      co_await life_choices::answered_since(turn->state.pool, turn->session_id, kind, cooled));
}

// The rest of `try_confess` and `try_partner_up`: the newest judged turns all with `axis` above
// `WARM`, the cooldown over and the runway clear.
Checked<Due> status_ask(Turn turn, LifeChoiceKind kind, double JudgedEndpoints::* axis) {
  const core::Timestamp now = core::utc_now();
  const std::size_t wanted = core::status_ask_streak(prompt::persona_avoidant(turn->persona));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto streak = co_await streak_of(turn, static_cast<std::int64_t>(wanted));
  if (!streak) {
    co_return std::unexpected(streak.error());
  }
  if (!newest_n(streak->judged, wanted,
                [axis](const JudgedEndpoints& e) { return e.*axis > WARM; })) {
    co_return std::nullopt;
  }
  const auto waits = co_await status_ask_waits(turn, kind, now);
  if (!waits) {
    co_return std::unexpected(waits.error());
  }
  if (*waits) {
    co_return std::nullopt;
  }
  co_return co_await when_clear(turn, now, {.kind = kind, .anchor_seen = streak->since});
}

// `try_confess`: a compatible pair whose chemistry leads.
Checked<Due> try_confess(Turn turn, core::Affinity affinity) {
  if (affinity.relationship.cold_war() ||
      !core::asked_from(StatusAsk::Confess, affinity.relationship.status) ||
      core::leading_line(affinity) != AffinityLine::Chemistry ||
      affinity.chem_tier() < CONFESS_MIN_CHEM_TIER) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto romance = co_await romance_recorded(turn);
  if (!romance) {
    co_return std::unexpected(romance.error());
  }
  if (!*romance) {
    co_return std::nullopt;
  }
  co_return co_await status_ask(turn, LifeChoiceKind::Confess, &JudgedEndpoints::warmth);
}

// `try_partner_up`: a pair whose bond leads, whatever its scopes.
Checked<Due> try_partner_up(Turn turn, core::Affinity affinity) {
  if (affinity.relationship.cold_war() ||
      !core::asked_from(StatusAsk::PartnerUp, affinity.relationship.status) ||
      core::leading_line(affinity) != AffinityLine::Bond ||
      affinity.bond_tier() < PARTNER_MIN_BOND_TIER) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await status_ask(turn, LifeChoiceKind::PartnerUp, &JudgedEndpoints::patience);
}

// `on_period`: whether her period is under way, a late-period scare left out.
Checked<bool> on_period(Turn turn, core::Timestamp now) {
  const auto health = prompt::persona_traits(turn->persona).cycle_health();
  if (!health) {
    co_return false;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto current = lift(
      co_await events::current(turn->state.pool, turn->instance_id, std::nullopt, now, health));
  if (!current) {
    co_return std::unexpected(current.error());
  }
  co_return current->cycle && current->cycle->kind == EventKind::Period;
}

// `intimate_now`: whether the pair is in the water or in bed.
Checked<bool> intimate_now(Turn turn, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto current = lift(co_await events::current(turn->state.pool, turn->instance_id,
                                                     std::nullopt, now, std::nullopt));
  if (!current) {
    co_return std::unexpected(current.error());
  }
  co_return current->foreground&& std::ranges::contains(core::EventKind_HOLDS_BACK_INTIMATE_ASKS,
                                                        current->foreground->kind);
}

// Whether her period, or what the pair is doing, holds an intimate ask back.
Checked<bool> intimacy_held_back(Turn turn, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto period = co_await on_period(turn, now);
  if (!period || *period) {
    co_return period;
  }
  co_return co_await intimate_now(turn, now);
}

// `try_romance`: a proposal, or her sleep ask in the form the status gives it.
Checked<Due> try_romance(Turn turn, core::Affinity affinity) {
  const core::Timestamp now = core::utc_now();
  if (affinity.relationship.cold_war()) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto romance = co_await romance_recorded(turn);
  if (!romance) {
    co_return std::unexpected(romance.error());
  }
  if (!*romance) {
    co_return std::nullopt;
  }
  const auto streak = co_await streak_of(turn, PROPOSE_WINDOW);
  if (!streak) {
    co_return std::unexpected(streak.error());
  }
  const store::Pool& pool = turn->state.pool;
  const auto slept =
      lift(co_await life_choices::settled(pool, turn->session_id, LifeChoiceKind::SleepTogether));
  if (!slept) {
    co_return std::unexpected(slept.error());
  }
  const auto fell_asleep = lift(
      co_await life_choices::settled(pool, turn->session_id, LifeChoiceKind::FallAsleepTogether));
  if (!fell_asleep) {
    co_return std::unexpected(fell_asleep.error());
  }
  const auto cooling =
      lift(co_await life_choices::settled_since(pool, turn->session_id, LifeChoiceKind::Propose,
                                                now - Duration::days(PROPOSE_COOLDOWN_DAYS)));
  if (!cooling) {
    co_return std::unexpected(cooling.error());
  }
  const auto kind = romantic_kind(affinity.chem_tier(), affinity.bond_tier(),
                                  affinity.relationship.status, streak->judged, *slept,
                                  *fell_asleep, *cooling, prompt::persona_avoidant(turn->persona));
  if (!kind) {
    co_return std::nullopt;
  }
  // Only the ask for sex waits for her period or the bath to be over.
  if (*kind == LifeChoiceKind::SleepTogether) {
    const auto held = co_await intimacy_held_back(turn, now);
    if (!held) {
      co_return std::unexpected(held.error());
    }
    if (*held) {
      co_return std::nullopt;
    }
  }
  co_return co_await when_clear(turn, now, {.kind = *kind, .anchor_seen = streak->since});
}

// `try_bathe`.
Checked<Due> try_bathe(Turn turn, core::Affinity affinity) {
  const core::Timestamp now = core::utc_now();
  if (affinity.relationship.cold_war()) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto romance = co_await romance_recorded(turn);
  if (!romance) {
    co_return std::unexpected(romance.error());
  }
  if (!*romance) {
    co_return std::nullopt;
  }
  const auto streak = co_await streak_of(turn, BATHE_WINDOW);
  if (!streak) {
    co_return std::unexpected(streak.error());
  }
  if (!bathe_qualifies(affinity.chem_tier(), prompt::persona_traits(turn->persona).hygienic,
                       streak->judged)) {
    co_return std::nullopt;
  }
  const auto cooling = lift(co_await life_choices::settled_since(
      turn->state.pool, turn->session_id, LifeChoiceKind::BatheTogether,
      now - Duration::days(BATHE_COOLDOWN_DAYS)));
  if (!cooling) {
    co_return std::unexpected(cooling.error());
  }
  if (*cooling) {
    co_return std::nullopt;
  }
  const auto held = co_await intimacy_held_back(turn, now);
  if (!held) {
    co_return std::unexpected(held.error());
  }
  if (*held) {
    co_return std::nullopt;
  }
  co_return co_await when_clear(
      turn, now, {.kind = LifeChoiceKind::BatheTogether, .anchor_seen = streak->since});
}

// `try_travel`: whatever the pair's scopes, and not while a background event is under way.
Checked<Due> try_travel(Turn turn, core::Affinity affinity) {
  const core::Timestamp now = core::utc_now();
  if (affinity.relationship.cold_war()) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto streak = co_await streak_of(turn, static_cast<std::int64_t>(WARM_STREAK));
  if (!streak) {
    co_return std::unexpected(streak.error());
  }
  if (!travel_qualifies(affinity.bond_tier(), streak->judged)) {
    co_return std::nullopt;
  }
  const auto cooling = lift(co_await life_choices::settled_since(
      turn->state.pool, turn->session_id, LifeChoiceKind::TravelTogether,
      now - Duration::days(TRAVEL_COOLDOWN_DAYS)));
  if (!cooling) {
    co_return std::unexpected(cooling.error());
  }
  if (*cooling) {
    co_return std::nullopt;
  }
  const auto current = lift(co_await events::current(turn->state.pool, turn->instance_id,
                                                     std::nullopt, now, std::nullopt));
  if (!current) {
    co_return std::unexpected(current.error());
  }
  if (current->background) {
    co_return std::nullopt;
  }
  co_return co_await when_clear(
      turn, now, {.kind = LifeChoiceKind::TravelTogether, .anchor_seen = streak->since});
}

// `her_local_hour`: the user's time zone is the one the latest user row recorded.
Checked<int> her_local_hour(Turn turn, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto latest =
      lift(co_await store::repo::chat::latest_user_message(turn->state.pool, turn->session_id));
  if (!latest) {
    co_return std::unexpected(latest.error());
  }
  std::optional<std::string_view> user_tz;
  if (*latest && (*latest)->metadata) {
    const core::Value& metadata = *(*latest)->metadata;
    const auto found = metadata.find("user_timezone");
    if (found != metadata.end() && found->is_string()) {
      user_tz = found->get_ref<const std::string&>();
    }
  }
  co_return local_hour(prompt::meta_str(turn->persona, "timezone"), user_tz, now);
}

// `meal_held_back`: a together event in the foreground, or a background other than a trip together.
Checked<bool> meal_held_back(Turn turn, core::Timestamp now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto current = lift(co_await events::current(turn->state.pool, turn->instance_id,
                                                     std::nullopt, now, std::nullopt));
  if (!current) {
    co_return std::unexpected(current.error());
  }
  co_return (current->foreground && core::together_group(current->foreground->kind)) ||
      (current->background && current->background->kind != EventKind::TravelingTogether);
}

// `try_meal`: `kind` is `FormalDinner`, for a compatible pair, or `EatTogether`, for any.
Checked<Due> try_meal(Turn turn, core::Affinity affinity, LifeChoiceKind kind) {
  const core::Timestamp now = core::utc_now();
  if (affinity.relationship.cold_war()) {
    co_return std::nullopt;
  }
  const bool formal = kind == LifeChoiceKind::FormalDinner;
  if (formal) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto romance = co_await romance_recorded(turn);
    if (!romance) {
      co_return std::unexpected(romance.error());
    }
    if (!*romance) {
      co_return std::nullopt;
    }
  }
  const std::int64_t window = formal ? static_cast<std::int64_t>(WARM_STREAK) : BATHE_WINDOW;
  const auto streak = co_await streak_of(turn, window);
  if (!streak) {
    co_return std::unexpected(streak.error());
  }
  const bool qualifies = formal ? formal_dinner_qualifies(affinity.chem_tier(), streak->judged)
                                : eat_together_qualifies(affinity.bond_tier(), streak->judged);
  if (!qualifies) {
    co_return std::nullopt;
  }
  const std::int64_t days = formal ? FORMAL_DINNER_COOLDOWN_DAYS : EAT_COOLDOWN_DAYS;
  const auto cooling = lift(co_await life_choices::answered_since(
      turn->state.pool, turn->session_id, kind, now - Duration::days(days)));
  if (!cooling) {
    co_return std::unexpected(cooling.error());
  }
  if (*cooling) {
    co_return std::nullopt;
  }
  const auto hour = co_await her_local_hour(turn, now);
  if (!hour) {
    co_return std::unexpected(hour.error());
  }
  if (!meal_hours_open(kind, *hour)) {
    co_return std::nullopt;
  }
  const auto held = co_await meal_held_back(turn, now);
  if (!held) {
    co_return std::unexpected(held.error());
  }
  if (*held) {
    co_return std::nullopt;
  }
  co_return co_await when_clear(turn, now, {.kind = kind, .anchor_seen = streak->since});
}

// The log lines of one check. The line of an ask that was written names its kind where the check
// has several; the line of a failure where the caller chose the kind.
struct Lines {
  std::string_view failed;
  std::string_view asked;
  bool names_kind = false;
  std::optional<LifeChoiceKind> chosen = std::nullopt;
};

std::string kind_field(LifeChoiceKind kind) {
  return " kind=" + core::json::debug_str(life_choices::as_str(kind));
}

// Runs one check and speaks the ask it finds due.
asio::awaitable<void> put(Turn turn, Checked<Due> check, Lines lines) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto due = co_await std::move(check);
  std::expected<bool, AppError> written = false;
  if (!due) {
    written = std::unexpected(due.error());
  } else if (*due) {
    const Ask& ask = **due;
    const proactive::LifeChoiceCue::Ask cue{.kind = ask.kind, .anchor_seen = ask.anchor_seen};
    written = co_await speak(turn, ask.now, proactive::Occasion::LifeChoice{cue});
  }
  if (!written) {
    log::warn(kTarget, std::format("{}: {} session_id={}{}", lines.failed,
                                   to_string(written.error()), turn->session_id.to_string(),
                                   lines.chosen ? kind_field(*lines.chosen) : std::string{}));
    co_return;
  }
  if (*due && *written) {
    log::info(kTarget, std::format("{} session_id={}{}", lines.asked, turn->session_id.to_string(),
                                   lines.names_kind ? kind_field((*due)->kind) : std::string{}));
  }
}

// `UserLocale::resolve`'s time zone: one that does not parse is treated as absent.
std::optional<core::tz::Zone> parse_timezone(std::optional<std::string_view> text) {
  const std::string_view name = text ? core::trim(*text) : std::string_view{};
  if (name.empty()) {
    return std::nullopt;
  }
  if (auto zone = core::tz::Zone::from_name(name)) {
    return *zone;
  }
  std::size_t end = 0;
  for (std::size_t i = 0; i < MAX_RAW_LEN && end < name.size(); ++i) {
    core::next_char(name, end);
  }
  log::warn(kTarget, std::format("unparseable user_timezone; treated as absent user_timezone={}",
                                 core::json::debug_str(name.substr(0, end))));
  return std::nullopt;
}

} // namespace

asio::awaitable<double> growth_scale_for(store::Pool pool, core::Uuid session_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto affinity = co_await affinity_repo::load(pool, session_id);
  if (!affinity) {
    log::warn(kTarget, std::format("cold war read failed: {} session_id={}",
                                   store::to_string(affinity.error()), session_id.to_string()));
    co_return 1.0;
  }
  co_return *affinity && (*affinity)->relationship.cold_war() ? SLOWED_GROWTH : 1.0;
}

asio::awaitable<std::expected<bool, AppError>> convert_ignored_ask(AppState state,
                                                                   core::Uuid session_id,
                                                                   core::Uuid instance_id,
                                                                   core::Uuid user_message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto message =
      co_await store::repo::chat::message_by_id_in_session(state.pool, session_id, user_message_id);
  if (!message) {
    co_return std::unexpected(AppError::sqlx(message.error()));
  }
  if (!*message) {
    co_return false;
  }
  const core::Timestamp sent_at = (*message)->sent_at;
  const auto choice = co_await life_choices::pending(state.pool, session_id, sent_at);
  if (!choice) {
    co_return std::unexpected(AppError::sqlx(choice.error()));
  }
  if (!*choice || (*choice)->asked_at > sent_at) {
    co_return false;
  }
  const auto apart = co_await separated(state.pool, instance_id, user_message_id, sent_at);
  if (!apart) {
    co_return std::unexpected(apart.error());
  }
  if (*apart) {
    co_return false;
  }
  const auto resolved =
      co_await life_choices::resolve(state.pool, (*choice)->id, "ignored", sent_at);
  if (!resolved) {
    co_return std::unexpected(AppError::sqlx(resolved.error()));
  }
  if (!*resolved) {
    co_return false;
  }
  log::info(kTarget, std::format("her ask was answered in words session_id={} choice_id={}",
                                 session_id.to_string(), (*choice)->id.to_string()));
  co_return true;
}

asio::awaitable<void> maybe_ask(AppState state, core::Uuid session_id, core::Uuid user_id,
                                core::Uuid instance_id, core::CompanionPersona persona) {
  const Turn turn = std::make_shared<const Judged>(Judged{
      .state = std::move(state),
      .session_id = session_id,
      .user_id = user_id,
      .instance_id = instance_id,
      .persona = std::move(persona),
  });
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  std::optional<core::Affinity> affinity = co_await load_decayed(turn);
  if (!affinity) {
    co_return;
  }
  const auto moved = co_await try_cold_war(turn, *affinity);
  if (!moved) {
    log::warn(kTarget, std::format("cold war check failed: {} session_id={}",
                                   to_string(moved.error()), session_id.to_string()));
  } else if (*moved) {
    affinity = co_await load_decayed(turn);
    if (!affinity) {
      co_return;
    }
  }
  const core::Affinity a = *affinity;
  // A written ask is pending, which closes the runway for the next. The arrest goes first: it has
  // an hour.
  co_await put(turn, try_bail(turn),
               {.failed = "bail ask failed", .asked = "she asked to be bailed out"});
  co_await put(turn, try_break_up(turn, a),
               {.failed = "break-up ask failed", .asked = "she asked to break up"});
  co_await put(turn, try_confess(turn, a),
               {.failed = "confession failed", .asked = "she confessed"});
  co_await put(turn, try_partner_up(turn, a),
               {.failed = "partnership ask failed", .asked = "she offered a partnership"});
  co_await put(turn, try_romance(turn, a),
               {
                   .failed = "romantic choice failed",
                   .asked = "she made a romantic choice",
                   .names_kind = true,
               });
  co_await put(turn, try_bathe(turn, a),
               {.failed = "bath choice failed", .asked = "she asked for a bath together"});
  // The formal dinner before the trip, whose bar every pair at its own meets; the everyday meal
  // last, so that it starves neither.
  const auto meal = [](LifeChoiceKind kind) {
    return Lines{
        .failed = "meal choice failed",
        .asked = "she asked the user to a meal",
        .names_kind = true,
        .chosen = kind,
    };
  };
  co_await put(turn, try_meal(turn, a, LifeChoiceKind::FormalDinner),
               meal(LifeChoiceKind::FormalDinner));
  co_await put(turn, try_travel(turn, a),
               {.failed = "travel choice failed", .asked = "she suggested going away together"});
  co_await put(turn, try_meal(turn, a, LifeChoiceKind::EatTogether),
               meal(LifeChoiceKind::EatTogether));
}

bool arrested(const core::Uuid& police_event) {
  // 256 is 1 modulo 3, so the id is what the sum of its bytes is.
  unsigned sum = 0;
  for (const std::uint8_t byte : police_event.as_bytes()) {
    sum += byte;
  }
  return sum % 3 == 0;
}

std::optional<LifeChoiceKind> romantic_kind(std::uint8_t chem_tier, std::uint8_t bond_tier,
                                            RelationshipStatus status,
                                            std::span<const JudgedEndpoints> endpoints,
                                            bool settled_sleep, bool settled_fall_asleep,
                                            bool propose_cooling, std::optional<bool> avoidant) {
  if (core::asked_from(StatusAsk::Propose, status) && !propose_cooling && chem_tier >= 4 &&
      bond_tier >= 4 &&
      std::cmp_greater_equal(std::ranges::count_if(endpoints, is_warm),
                             core::propose_hits(avoidant))) {
    return LifeChoiceKind::Propose;
  }
  if (chem_tier < 3 || !newest_n(endpoints, WARM_STREAK, is_warm)) {
    return std::nullopt;
  }
  if (core::sleep_ask_is_sex(status, chem_tier)) {
    return settled_sleep ? std::nullopt : std::optional{LifeChoiceKind::SleepTogether};
  }
  return settled_fall_asleep ? std::nullopt : std::optional{LifeChoiceKind::FallAsleepTogether};
}

bool bathe_qualifies(std::uint8_t chem_tier, std::optional<bool> hygienic,
                     std::span<const JudgedEndpoints> endpoints) {
  if (hygienic == std::optional{false}) {
    return false;
  }
  const std::uint8_t floor = hygienic ? 2 : 3;
  return chem_tier >= floor && std::ranges::count_if(endpoints, [](const JudgedEndpoints& e) {
                                 return e.warmth >= BATHE_WARMTH;
                               }) >= BATHE_HITS;
}

bool travel_qualifies(std::uint8_t bond_tier, std::span<const JudgedEndpoints> endpoints) {
  return bond_tier >= TRAVEL_MIN_BOND_TIER && newest_n(endpoints, WARM_STREAK, is_warm);
}

bool eat_together_qualifies(std::uint8_t bond_tier, std::span<const JudgedEndpoints> endpoints) {
  return bond_tier >= EAT_MIN_BOND_TIER &&
         std::ranges::count_if(endpoints, [](const JudgedEndpoints& e) {
           return e.warmth >= EAT_WARMTH;
         }) >= BATHE_HITS;
}

bool formal_dinner_qualifies(std::uint8_t chem_tier, std::span<const JudgedEndpoints> endpoints) {
  return chem_tier >= FORMAL_DINNER_MIN_CHEM_TIER && newest_n(endpoints, WARM_STREAK, is_warm);
}

bool meal_hours_open(LifeChoiceKind kind, int local_hour) {
  const bool evening = local_hour >= 17 && local_hour < 21;
  if (kind == LifeChoiceKind::EatTogether) {
    return evening || (local_hour >= 11 && local_hour < 14);
  }
  return kind == LifeChoiceKind::FormalDinner && evening;
}

int local_hour(std::optional<std::string_view> persona_tz, std::optional<std::string_view> user_tz,
               core::Timestamp now) {
  return prompt::persona_clock_tz(persona_tz, parse_timezone(user_tz)).at(now).hour;
}

} // namespace eros::server::pipeline::life_choice
