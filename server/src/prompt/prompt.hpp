// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt.rs`, the part a plain turn reaches: the companion's system prompt
// (`build_prompt` over `render_prompt`) and its helpers, the persona readers of `art_metadata`, the
// per-turn nudge dice, and the affinity evaluator's and feeling summariser's prompts.

#include "rng.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/events.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/tz.hpp"
#include "eros/store/repo/character_insight.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::prompt {

// World-memories injection payload: the persona's resident digest plus recalled script fragments.
struct WorldContext {
  std::string digest;
  std::vector<std::string> fragments;
};

// World-stories injection payload: the persona's own-life digest plus recalled story episodes.
struct StoriesContext {
  std::string digest;
  std::vector<std::string> episodes;
};

// Per-turn nudge probabilities. The model never sees a quota, only a won die's directive.
inline constexpr double NUDGE_AFFIRM_P = 0.33;
inline constexpr double NUDGE_SHARE_P = 0.13;
inline constexpr double NUDGE_QUESTION_P = 0.05;

// Holidays in the user's local window, as `(days ahead, names)`.
using Holidays = std::vector<std::pair<std::uint8_t, std::vector<std::string>>>;

// Everything `[now]` renders: the instant, the user's time zone (the persona clock's fallback), and
// the holidays in the user's local window. A value-initialised one is upstream's `Default`: the
// Unix epoch, no time zone, no holiday line.
struct NowContext {
  core::Timestamp now;
  std::optional<core::tz::Zone> user_timezone = std::nullopt;
  // GCC and Clang warn when a designated initialiser skips a member with no initialiser.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  Holidays holidays{};
};

// What the reply hears of the persona's events, each line under `[now]` when set.
struct EventLines {
  // `此刻所在`: where the scene director places her in this turn.
  std::optional<std::string> scene = std::nullopt;
  // `刚才所在`: the place stored before the turn that a reply without a director's scene carries.
  std::optional<std::string> last_scene = std::nullopt;
  // `正在经历`: the background, her cycle and the foreground under way.
  std::optional<std::string> under_way = std::nullopt;
  // `刚才`: an offline stretch, a returned separation, a false alarm or a date just back from.
  std::optional<std::string> just_now = std::nullopt;
  // `约会`: on a date turn, where the date is and what it is for.
  std::optional<std::string> date = std::nullopt;

  bool operator==(const EventLines&) const = default;
};

// One `[user_profile]` group: its label and bullets.
using ProfileGroup = std::pair<std::string, std::vector<std::string>>;

// chrono's `%Y-%m-%d` of a local time: years outside 0000 to 9999 carry a sign.
std::string ymd(const core::tz::LocalTime& local);

// The weekday as `[now]` names it; `weekday` counts from Monday, 0.
std::string_view weekday_cn(int weekday);

// Coarse day-part bucket from a local hour (0-23).
std::string_view period_cn(int hour);

// The user-side holiday line under `[now]`; nullopt when the window is empty.
std::optional<std::string> holiday_line(const Holidays& days);

// The persona-side birthday line under `[now]`, dated on the persona clock.
std::optional<std::string> birthday_line(const core::CompanionPersona& persona,
                                         const NowContext& now);

// How long ago a quoted line was said, in coarse buckets, from the current instant.
std::string relative_age(core::Timestamp sent_at);
std::string relative_age_from(core::Timestamp now, core::Timestamp sent_at);

// The persona clock's zone: the persona's own `timezone` when set and valid, else the user's, else
// Asia/Singapore.
core::tz::Zone persona_clock_tz(std::optional<std::string_view> timezone,
                                const std::optional<core::tz::Zone>& user_timezone);

// The `[now]` time line: the persona's local date, weekday, time and day-part on the persona clock.
std::string now_context_at(core::Timestamp now, std::optional<std::string_view> timezone,
                           const std::optional<core::tz::Zone>& user_timezone);

// Veto-then-roll: an axis the affinity already judged cold keeps its die out of the cup, and its
// draw is not made. Draws, in this order, each only when its die is not vetoed: affirm, share,
// question; each is one `gen_f64` compared below `NUDGE_*_P`.
core::TurnNudges roll_nudges(const core::Affinity* affinity, core::AffinityScope scope, Rng& rng);

// The `[reply_length]` ceiling for the affinity-scope composite; `listen` drops one tier.
std::string_view length_rule(const core::Affinity* affinity, core::AffinityScope scope,
                             std::optional<core::ReplyMode> reply_mode);

// Iron rule ① per reply mode.
std::string_view rule_one(std::optional<core::ReplyMode> reply_mode);

// The `[mood]` block: cold-side bans and behaviour unlocks; empty when none applies.
std::string affinity_to_attitude_prompt(const core::Affinity& a, core::AffinityScope scope);

// The `[relationship]` block: who the user is to the persona, in up to four lines.
std::string relationship_ground(const core::Affinity* affinity, core::AffinityScope scope,
                                const core::CompanionPersona& persona);

// What the persona is to the user at `status`.
std::string_view status_noun(core::RelationshipStatus status,
                             const core::CompanionPersona& persona);

// The per-turn affinity evaluator's static system instruction.
std::string_view affinity_eval_system_prompt();

// Coarse band label of one line-axis value: 低 below 0.35, 中 below 0.65, else 高.
std::string_view axis_band_label(double v);

// The per-turn data block for the affinity evaluator.
std::string affinity_eval_user_payload(std::string_view persona_name,
                                       const core::Affinity& affinity, std::string_view user_msg,
                                       std::string_view assistant_msg);

// The feeling-clause summariser's static system instruction.
std::string_view affinity_summary_system_prompt();

// The data block for the feeling-clause summariser: in-scope axes as bands, then the recent judge
// reasons (newest first) when there are any.
std::string affinity_summary_user_payload(std::string_view persona_name,
                                          const core::Affinity& affinity, core::AffinityScope scope,
                                          std::span<const std::string> reasons);

// One of the persona's lists as a model reads it: 「摩托车」（对方送的）、「吉他」. nullopt when
// empty.
std::optional<std::string> item_list(const core::CompanionPersona& persona, core::ItemKind kind);

// A string field of `art_metadata`. The view is into `persona`.
std::optional<std::string_view> meta_str(const core::CompanionPersona& persona,
                                         std::string_view key);
std::optional<std::string_view> meta_str(const core::CompanionPersona&&, std::string_view) = delete;

// The persona's event settings, read leniently from `art_metadata`.
core::PersonaTraits persona_traits(const core::CompanionPersona& persona);

// Her habits: the boolean keys of `art_metadata`, `alcoholic` as her worlds read it.
core::Habits persona_habits(const core::CompanionPersona& persona);

// `art_metadata.moody` when it is a boolean.
std::optional<bool> persona_moody(const core::CompanionPersona& persona);

// `art_metadata.avoidant` when it is a boolean.
std::optional<bool> persona_avoidant(const core::CompanionPersona& persona);

// An `i32` field of `art_metadata`: a JSON integer, or a string holding one.
std::optional<std::int32_t> meta_i32(const core::CompanionPersona& persona, std::string_view key);

// A string-array field of `art_metadata`, its strings joined with `、`.
std::optional<std::string> meta_string_array_joined(const core::CompanionPersona& persona,
                                                    std::string_view key);

// The persona's gender as the identity line shows it; nullopt when absent or blank.
std::optional<std::string> gender_label(const core::CompanionPersona& persona);

// Whether the gender is `male` or `female`, which warrants iron rule ③.
bool is_binary_gender(const core::CompanionPersona& persona);

// `art_metadata.species` folded onto one line.
std::optional<std::string> species_word(const core::CompanionPersona& persona);

// Whether a species word names a machine.
bool is_machine_species(std::string_view word);

// The species as `(identity label, iron-rule label)`; nullopt for `human`, absent or blank.
std::optional<std::pair<std::string, std::string>>
species_labels(const core::CompanionPersona& persona);

// `art_metadata.lucky_color`, trimmed; nullopt when empty or not a string.
std::optional<std::string_view> lucky_color(const core::CompanionPersona& persona);
std::optional<std::string_view> lucky_color(const core::CompanionPersona&&) = delete;

// `art_metadata.gaming` when it is one of its six words.
std::optional<std::string_view> gaming_taste(const core::CompanionPersona& persona);

// `art_metadata.love_animal` when it is one of its eleven words.
std::optional<std::string_view> love_animal(const core::CompanionPersona& persona);

// `art_metadata.music_taste`, trimmed; nullopt when empty or not a string.
std::optional<std::string_view> music_taste(const core::CompanionPersona& persona);
std::optional<std::string_view> music_taste(const core::CompanionPersona&&) = delete;

// The last of the trait sentences, for a persona with a world of the nature class.
inline constexpr std::string_view NATURE_SENTENCE =
    "你靠土地和时令过日子，看重实在的东西：收成、手艺、身边的人。";

// What the card says about her character, as the sentences after the identity sentence.
std::string trait_sentences(const core::CompanionPersona& persona);

// `来自 X 星，故乡是 Y。` from whichever of `planet` and `hometown` is set.
std::string origin_sentence(const core::CompanionPersona& persona);

// The `[user_profile]` and `[shared_memories]` recall sections; nullopt where the input has nothing
// to render.
std::pair<std::optional<std::string>, std::optional<std::string>>
render_recall_sections(std::span<const ProfileGroup> profile_groups,
                       std::span<const std::string> relationship_facts);

// `build_prompt`'s arguments, under upstream's names. Optional references are pointers. Every
// member but the two references has an initialiser, since GCC and Clang warn when a designated
// initialiser skips a member with none; the empty spans' initialisers are those.
struct PromptInputs {
  const core::CompanionPersona& persona;
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::span<const ProfileGroup> profile_groups = {};
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::span<const std::string> relationship_facts = {};
  const core::Affinity* affinity = nullptr;
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::span<const std::string> hints = {};
  // This turn's reply mode, driving iron rule ① and the `[reply_length]` listen downgrade.
  std::optional<core::ReplyMode> reply_mode = std::nullopt;
  // The outfit for this turn; nullopt or blank renders no outfit line.
  std::optional<std::string_view> clothing = std::nullopt;
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::span<const core::PromptTrait> prompt_traits = {};
  core::AffinityScope affinity_scope = {};
  // The previous turn's affinity-evaluation reason; empty omits `[emotional_context]`.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::span<const std::string> emotional_context = {};
  const WorldContext* world = nullptr;
  const StoriesContext* stories = nullptr;
  const core::QuotedMessage* quote = nullptr;
  const store::repo::character_insight::CharacterInsightsRow* character_state = nullptr;
  core::TurnNudges nudges = {};
  const NowContext& now;
  // The persona's lingering state from accepted gives; nullopt or blank renders no line.
  std::optional<std::string_view> body_state = std::nullopt;
  // The persona's needs that are not at `mid`; nullopt or blank renders no line.
  std::optional<std::string_view> needs = std::nullopt;
  const EventLines* event = nullptr;
  // The relationship part of `[shared_memories]` from `render_shared_memories`; nullopt renders
  // `relationship_facts` as plain lines, or the placeholder.
  std::optional<std::string_view> shared_memories = std::nullopt;
  // Anniversary lines, each its own line in `[now]` after the birthday line.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::span<const std::string> anniversaries = {};
};

// The `erotic` and `drowsy` tones' argument: the affinity and scope of their `[relationship]`
// block, and the one `[this_turn]` line. `affinity` is never null.
struct Erotic {
  const core::Affinity* affinity;
  core::AffinityScope scope;
  std::string_view line;
};

// The companion system prompt. `user_profile = false` leaves `[user_profile]` out; `focused`
// renders the `focused` or `mean` tone; `erotic` the `erotic` or `drowsy` tone's additions.
std::string render_prompt(const PromptInputs& in, bool user_profile = true,
                          std::optional<std::string_view> focused = std::nullopt,
                          std::optional<Erotic> erotic = std::nullopt);

// The default tone's system prompt.
std::string build_prompt(const PromptInputs& in);

} // namespace eros::server::prompt
