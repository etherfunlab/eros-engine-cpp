// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt.rs`: the companion's system prompt (`build_prompt` over `render_prompt`) and
// its helpers, the persona readers of `art_metadata`, the per-turn nudge dice, the affinity
// evaluator's and feeling summariser's prompts, and the texts of her state the turn renders
// (lingering gives, needs, events, reactions, the engine's clothing lines), which
// `prompt/state.cpp` holds. The other tones' prompts are in tone.hpp, a user action's texts in
// action.hpp, her clothing when it comes off in clothing.hpp, and the prompts of the side calls in
// judge.hpp, insight.hpp and arc.hpp.

#include "prompt/holiday.hpp"
#include "rng.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/events.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/tz.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/events.hpp"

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

using holiday::Holidays;

// Everything `[now]` renders: the instant, the user's time zone (the persona clock's fallback), and
// the holidays in the user's local window. A value-initialised one is upstream's `Default`: the
// Unix epoch, no time zone, no holiday line.
struct NowContext {
  core::Timestamp now;
  std::optional<core::tz::Zone> user_timezone = std::nullopt;
  // GCC and Clang warn when a designated initialiser skips a member with no initialiser.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  Holidays holidays{};

  // What a turn of a user with `locale` renders at `now`.
  static NowContext for_user(const holiday::UserLocale& locale, core::Timestamp now);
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

// Her local date, weekday, time and day-part on the persona clock:
// 「2026-11-28（周六）21:05，傍晚」.
std::string persona_local_time(const core::CompanionPersona& persona, const NowContext& now);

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

// ── Her state (prompt/state.cpp) ──────────────────────────────────────────────────────────────

// What a `give` hands over, without its verb: 「3 杯「威士忌」」「1 支烟」. The user-supplied name
// is quoted with 「」.
std::string given_phrase(core::GivenItem item, std::optional<std::string_view> name,
                         std::uint8_t quantity);

// How strong an effect feels, by item and level 1-4 (clamped); empty for a valuable.
std::string_view effect_word(core::GivenItem item, std::uint8_t level);

// Which way an effect is going.
std::string_view effect_direction(core::EffectPhase phase);

// The persona's lingering state: 「3 杯「威士忌」，微醺，还在往上走；1
// 支烟，烟劲很足，正在劲头上」. nullopt when nothing is at work.
std::optional<std::string> body_state(std::span<const core::ActiveEffect> effects);

// The persona's needs as the reply reads them: the levels that are not `mid`, joined by `；`.
// `indulgence` speaks only when high, and names one habit that is `true`, chosen by `pick` (uniform
// in [0, 1)); with none it is a general urge. nullopt when nothing is said.
std::optional<std::string> needs_line(const core::Needs& n, const core::Habits& habits,
                                      double pick);

// A row's `metadata.action` without its stored `response`; anything that does not parse reads as
// no action.
std::optional<core::UserAction> action_from_metadata(const core::Value* meta);

// The decided response stored on a row's `metadata.action`, if any.
std::optional<core::ActionResponse> action_response_from_metadata(const core::Value* meta);

// The last turns' `metadata` (newest first) folded into the active effects: a turn counts only
// with an accepted action.
std::vector<core::ActiveEffect>
effects_from_metadata(std::span<const std::optional<core::Value>> rows);

// The suffixes the user's `fkk` adds: naked; half undressed on the reply's lines; half undressed
// on the judge's lines.
inline constexpr std::string_view FKK_NAKED = "（天体，两人都不穿衣服）";
inline constexpr std::string_view FKK_HALF = "（天体）";
inline constexpr std::string_view FKK_HALF_ASKED = "（天体，衣服还穿着，只解开一半）";

// The words `undress` adds on the reply's lines; empty for nullopt.
std::string_view fkk_suffix(std::optional<core::Undress> undress);

// The words `undress` adds on the judge's lines; empty for nullopt.
std::string_view fkk_asked(std::optional<core::Undress> undress);

// The undress a picture's lines word: a naked one only.
std::optional<core::Undress> picture_undress(std::optional<core::Undress> undress);

// What the persona calls an event.
std::string_view event_label(core::EventKind kind);

// Upstream's `Doing`: an event as her state reads it, its kind, the user's words, and how far the
// user's `fkk` undresses the pair. `text` borrows.
struct Doing {
  core::EventKind kind;
  std::optional<std::string_view> text = std::nullopt;
  std::optional<core::Undress> undress = std::nullopt;
};

// What she calls an event she is in, with its words when it has them, and the reply's suffix of
// `undress`.
std::string doing_label(core::EventKind kind, std::optional<std::string_view> text,
                        std::optional<core::Undress> undress);

// What she is doing as the image composer reads it: the background, her cycle, then the
// foreground, joined by `；`; nullopt when none is.
std::optional<std::string> current_state(std::optional<core::EventKind> background,
                                         std::optional<core::EventKind> cycle,
                                         std::optional<Doing> foreground);

// A span: under an hour; whole hours, rounded, under 48; whole days, rounded, from 48.
std::string span_text(core::Duration d);

// When an event ends: 「不到 1 小时后结束」, 「约 3 小时后结束」.
std::string ends_text(core::Duration ends_in);

// How long ago an event started and when it ends or how long it lasted: 「3 天前开始，约 2
// 天后结束」, 「3 天前开始，持续 2 小时」.
std::string event_when_text(core::Timestamp started_at, core::Timestamp ends_at,
                            core::Timestamp now);

// `[近期事件]`, the judge's line of her events: what is under way, an unexplained offline stretch,
// a returned separation, a false alarm, the date they are back from. nullopt when nothing is.
std::optional<std::string>
events_judge_text(const store::repo::events::CurrentEvents& c,
                  const store::repo::events::EventRecord* offline,
                  const std::pair<store::repo::events::EventRecord, bool>* separation,
                  const store::repo::events::EventRecord* scare,
                  const store::repo::activity::ActivityRecord* date_back, bool romance_compatible);

// `正在经历`: the background, her cycle, then the foreground under way; nullopt when none.
std::optional<std::string> events_reply_text(const store::repo::events::CurrentEvents& c,
                                             bool romance_compatible,
                                             std::optional<std::string_view> music_taste);

// `events_reply_text` with the event `starting` this moment in its slot, replacing what `c`
// holds there: 「和对方一起泡温泉（刚开始）」.
std::optional<std::string> events_reply_text_starting(const store::repo::events::CurrentEvents& c,
                                                      std::optional<Doing> starting,
                                                      bool romance_compatible,
                                                      std::optional<std::string_view> music_taste);

// The `约会` line of a date turn.
std::string date_line(std::string_view place, std::string_view content);

// What she says of an ended offline stretch or false alarm; nullopt for any other kind.
std::optional<std::string_view> aftermath_text(core::EventKind kind);

// `刚才`: the offline text, the separation's, the false alarm's, then the date they are back from,
// joined by `；`; nullopt when there is none.
std::optional<std::string>
just_now_text(const store::repo::events::EventRecord* offline,
              const std::pair<store::repo::events::EventRecord, bool>* separation,
              const store::repo::events::EventRecord* scare,
              const store::repo::activity::ActivityRecord* date_back);

// One reacted message as `[reactions]` renders it. The views borrow.
struct ReactionLine {
  std::string_view content;
  // The row carries a picture: hers, or the one the user sent.
  bool is_image = false;
  // The row carries a user action. Read on a `by_her` line only.
  bool is_action = false;
  std::string_view emoji;
  // The row is the user's and the reaction hers.
  bool by_her = false;
  // On a `by_her` line in a group, the other member who reacted; nullopt reads as her own.
  std::optional<std::string_view> by_other = std::nullopt;
};

// The per-turn `[reactions]` fragment; empty when there is nothing to say.
std::string reactions_context(std::span<const ReactionLine> lines);

// The persona's gender as the swimming clothing reads it.
enum class Wearer : std::uint8_t { Female, Male, Other };

// `art_metadata.gender` exactly `female` or `male`; anything else is `Other`.
Wearer wearer(const core::CompanionPersona& persona);

// The chemistry at and above which she swims with nothing on.
inline constexpr double SWIM_NAKED_CHEMISTRY = 0.95;

// The engine's line for a persona with nothing on.
inline constexpr std::string_view NOTHING_ON = "什么都没穿";

// The engine's clothing line of her world: `NOTHING_ON` in a world without clothes.
std::optional<std::string> world_clothing(const core::CompanionPersona& persona);

// What the water clothing reads besides the kind.
struct WaterWear {
  bool romance_compatible = false;
  Wearer wearer = Wearer::Other;
  bool virgin = false;
  double chemistry = 0.0;
  // Picks tier 1's swimsuit.
  bool coin = false;
  // The card's `fear_cold`.
  bool cold = false;
  // The card's `decorum`.
  core::Taste decorum = core::Taste_default();

  // The persona's gender, card virginity, `fear_cold` and `decorum`, the pair's compatibility and
  // chemistry as `pair` reads them, and a fair coin: one `gen_bool` of `rng`.
  static WaterWear of(const core::CompanionPersona& persona, core::PairRead pair, Rng& rng);

  // How far her foreground of `kind` undresses her, with the user's `fkk` on it.
  [[nodiscard]] std::optional<core::Undress> undress(core::EventKind kind, bool fkk) const;

  // Whether her sex history can change the line.
  [[nodiscard]] bool virginity_matters(std::optional<core::EventKind> foreground) const;

  // Whether her sex history can change the swimsuit.
  [[nodiscard]] bool could_be_virgin() const;
};

// What `[此刻穿着]` says when the foreground is naked or in the water with the user; nullopt for
// any other foreground.
std::optional<std::string_view> water_clothing(std::optional<core::EventKind> foreground,
                                               const WaterWear& wear);

// The sauna's ladder over the pair's chemistry tier.
std::string_view sauna_line(const WaterWear& wear);

// The towel she is asked into and the hot spring's fallback: loose for a romance-compatible pair.
std::string_view towel_line(bool romance_compatible);

// The swim ladder's line; nullopt for a gender it does not dress. Without `naked_top` it never
// answers 什么都没穿.
std::optional<std::string_view> swimsuit(const WaterWear& wear, bool naked_top);

// The user message of the facts-extraction call: just the turn, labelled.
std::string facts_user_message(std::string_view user_msg, std::string_view assistant_msg);

} // namespace eros::server::prompt
