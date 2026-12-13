// SPDX-License-Identifier: MIT
#include "eros/core/pde.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/events.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "pde_internal.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace eros::core;

namespace {

Uuid uuid_of(std::string_view text) {
  const auto parsed = Uuid::parse(text);
  if (!parsed) {
    throw std::logic_error("not a uuid");
  }
  return *parsed;
}

// A user action of the variant `V`.
template <class V> UserAction act(V variant = V{}) { return UserAction{std::move(variant)}; }

std::string repeat(std::string_view unit, std::size_t times) {
  std::string out;
  for (std::size_t i = 0; i < times; ++i) {
    out += unit;
  }
  return out;
}

Event::UserMessage& message_of(Event& event) {
  auto* message = std::get_if<Event::UserMessage>(&event.value);
  if (message == nullptr) {
    throw std::logic_error("expected UserMessage");
  }
  return *message;
}

// The `Uuid::new_v4()` ids of upstream's helpers are never read by a test: fixed ones stand in.
CompanionPersona base_persona() {
  const Uuid iid = uuid_of("00000000-0000-4000-8000-000000000001");
  const Uuid gid = uuid_of("00000000-0000-4000-8000-000000000002");
  const Uuid oid = uuid_of("00000000-0000-4000-8000-000000000003");
  return CompanionPersona{
      .instance_id = iid,
      .genome =
          PersonaGenome{
              .id = gid,
              .name = "Mia",
              .system_prompt = "You are Mia.",
              .tip_personality = "normal",
              .art_metadata = Value::object(),
          },
      .instance =
          PersonaInstance{
              .id = iid,
              .genome_id = gid,
              .owner_uid = oid,
              .status = "active",
          },
      .items = {},
  };
}

Affinity base_affinity() {
  const Timestamp now = utc_now();
  return Affinity{
      .id = uuid_of("00000000-0000-4000-8000-000000000011"),
      .session_id = uuid_of("00000000-0000-4000-8000-000000000012"),
      .user_id = uuid_of("00000000-0000-4000-8000-000000000013"),
      .instance_id = uuid_of("00000000-0000-4000-8000-000000000014"),
      .warmth = 0.4,
      .trust = 0.3,
      .intrigue = 0.5,
      .intimacy = 0.2,
      .patience = 0.5,
      .tension = 0.1,
      .warmth_grade = 2,
      .patience_grade = 2,
      .ghost_streak = 0,
      .last_ghost_at = std::nullopt,
      .total_ghosts = 0,
      .feeling_clause = std::nullopt,
      .feeling_clause_at = std::nullopt,
      .relationship = Relationship(),
      .created_at = now,
      .updated_at = now,
  };
}

ConversationSignals base_signals() {
  return ConversationSignals{
      .message_count = 20,
      .hours_since_last_message = 1.0,
      .ghost_streak = 0,
      .hours_since_last_ghost = 10.0,
  };
}

Event user_msg(std::string content) {
  Event::UserMessage message{
      .content = std::move(content),
      .message_id = uuid_of("00000000-0000-4000-8000-000000000021"),
      .prompt_traits = {},
      .audit = std::nullopt,
      .tier = std::nullopt,
      .memory_scope = MemoryScope_default(),
      .affinity_scope = AffinityScope(),
      .quote = std::nullopt,
      .action = std::nullopt,
      .outfit = std::nullopt,
      .fkk = false,
  };
  return Event{std::move(message)};
}

DecisionInput test_decision_input() {
  return DecisionInput{
      .event = user_msg("hello"),
      .affinity = base_affinity(),
      .persona = base_persona(),
      .signals = base_signals(),
  };
}

Event action_msg(UserAction action) {
  Event::UserMessage message{
      .content = std::string(),
      .message_id = uuid_of("00000000-0000-4000-8000-000000000022"),
      .prompt_traits = {},
      .audit = std::nullopt,
      .tier = std::nullopt,
      .memory_scope = MemoryScope_default(),
      .affinity_scope = AffinityScope(),
      .quote = std::nullopt,
      .action = std::move(action),
      .outfit = std::nullopt,
      .fkk = false,
  };
  return Event{std::move(message)};
}

// A persona with these habits and nothing else set.
PersonaTraits with_habits(Habits habits) { return PersonaTraits{.habits = habits}; }

Event with_outfit(Event event, std::string_view outfit) {
  if (auto* message = std::get_if<Event::UserMessage>(&event.value)) {
    message->outfit = std::string(outfit);
  }
  return event;
}

// The event of `a` with the scopes given.
Event scoped(UserAction a, MemoryScope memory, AffinityScope affinity) {
  Event e = action_msg(std::move(a));
  Event::UserMessage& message = message_of(e);
  message.memory_scope = memory;
  message.affinity_scope = affinity;
  return e;
}

// The event of `a` from a pair whose scopes are romance-compatible, or the engine defaults.
Event scoped(UserAction a, bool compatible) {
  if (compatible) {
    return scoped(std::move(a), MemoryScope::Full, AffinityScope::full());
  }
  return scoped(std::move(a), MemoryScope_default(), AffinityScope());
}

DecisionInput input_of(Event event) {
  return DecisionInput{
      .event = std::move(event),
      .affinity = base_affinity(),
      .persona = base_persona(),
      .signals = base_signals(),
  };
}

// An action, the worlds that lack what it needs and the worlds that have it.
struct WorldsRow {
  UserAction action;
  std::vector<Setting> lacking;
  std::vector<Setting> having;
};

void check_worlds(const std::vector<WorldsRow>& rows) {
  for (const WorldsRow& row : rows) {
    for (const Setting s : row.lacking) {
      REQUIRE(world_ruled_out(action_msg(row.action), s));
    }
    for (const Setting s : row.having) {
      REQUIRE(!world_ruled_out(action_msg(row.action), s));
    }
  }
}

bool same_lines(std::span<const AffinityLine> a, std::span<const AffinityLine> b) {
  return std::ranges::equal(a, b);
}

// `Worlds::of(&[...])`: a span does not take a braced list before C++26.
Worlds worlds_of(std::initializer_list<Setting> settings) {
  return Worlds::of(std::span<const Setting>(settings.begin(), settings.size()));
}

bool has_style(const std::vector<WearStyle>& styles, WearStyle style) {
  return std::ranges::find(styles, style) != styles.end();
}

// A `give` of one `item`.
Event give_msg(GivenItem item) {
  return action_msg(act(UserAction::Give{.item = item, .name = std::nullopt, .quantity = 1}));
}

// An `ask_wear` of `style`, a `custom` one with a name.
Event wear_msg(std::optional<WearStyle> style) {
  return action_msg(act(UserAction::AskWear{
      .style = style,
      .name = style == WearStyle::Custom ? std::optional<std::string>{"白衬衫"} : std::nullopt,
  }));
}

} // namespace

TEST_CASE("pde::test_ghost_threshold_triggers_ghost_action") {
  Affinity affinity = base_affinity();
  affinity.intrigue = 0.05;
  affinity.patience = 0.05;
  affinity.tension = 0.5;

  const DecisionInput input{
      .event = user_msg("."),
      .affinity = affinity,
      .persona = base_persona(),
      .signals = base_signals(),
  };
  const ActionPlan plan = decide(input);
  REQUIRE(plan.action_type == ActionType::Ghost);
}

TEST_CASE("pde::test_new_relationship_never_ghosts") {
  Affinity affinity = base_affinity();
  affinity.intrigue = 0.05;
  affinity.patience = 0.05;
  affinity.tension = 0.5;

  ConversationSignals signals = base_signals();
  signals.message_count = 3; // within protection window

  const DecisionInput input{
      .event = user_msg("hello"),
      .affinity = affinity,
      .persona = base_persona(),
      .signals = signals,
  };
  const ActionPlan plan = decide(input);
  REQUIRE(plan.action_type == ActionType::ReplyText);
}

TEST_CASE("pde::test_long_message_predicts_positive_intrigue") {
  const DecisionInput input{
      .event = user_msg(repeat("deep content", 10)),
      .affinity = base_affinity(),
      .persona = base_persona(),
      .signals = base_signals(),
  };
  const ActionPlan plan = decide(input);
  REQUIRE(plan.affinity_deltas.intrigue > 0.0);
}

TEST_CASE("pde::test_long_absence_bumps_tension_not_patience") {
  // 4.0: patience is judge-owned and derived; the stale rule only nudges
  // tension now (absence cooling lives in the endpoint time decay).
  ConversationSignals signals = base_signals();
  signals.hours_since_last_message = 48.0;

  const DecisionInput input{
      .event = user_msg("hey"),
      .affinity = base_affinity(),
      .persona = base_persona(),
      .signals = signals,
  };
  const ActionPlan plan = decide(input);
  REQUIRE(plan.affinity_deltas.tension > 0.0);
  REQUIRE(plan.affinity_deltas.patience == 0.0);
}

TEST_CASE("pde::test_app_open_does_not_reply_and_has_zero_cost") {
  const DecisionInput input{
      .event = Event{Event::AppOpen{}},
      .affinity = base_affinity(),
      .persona = base_persona(),
      .signals = base_signals(),
  };
  const ActionPlan plan = decide(input);
  REQUIRE(plan.action_type == ActionType::Proactive);
  REQUIRE(plan.energy_cost == 0.0);
}

TEST_CASE("pde::test_rule_deltas_never_touch_patience") {
  // Even the old worst case (one-word message after a long gap) leaves
  // patience alone — no rule path writes it any more.
  ConversationSignals signals = base_signals();
  signals.hours_since_last_message = 48.0;
  const DecisionInput input{
      .event = user_msg("k"),
      .affinity = base_affinity(),
      .persona = base_persona(),
      .signals = signals,
  };
  const ActionPlan plan = decide(input);
  REQUIRE(plan.affinity_deltas.patience == 0.0);
}

TEST_CASE("pde::plan_for_reply_text_is_neutral_with_hints") {
  const DecisionInput input = test_decision_input();
  const ActionPlan plan = plan_for(input, ActionType::ReplyText, {"有点开心"}, std::nullopt,
                                   std::nullopt, ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(plan.action_type == ActionType::ReplyText);
  REQUIRE(plan.reply_style == ReplyStyle::Neutral);
  REQUIRE(plan.context_hints == std::vector<std::string>{"有点开心"});
  REQUIRE(plan.energy_cost == ENERGY_COST_REPLY);
}

TEST_CASE("pde::plan_for_ghost_is_cold_and_drops_hints") {
  const DecisionInput input = test_decision_input();
  const ActionPlan plan = plan_for(input, ActionType::Ghost, {"想躲"}, std::nullopt, std::nullopt,
                                   ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(plan.action_type == ActionType::Ghost);
  REQUIRE(plan.reply_style == ReplyStyle::Cold);
  REQUIRE(plan.context_hints.empty());
  REQUIRE(plan.energy_cost == ENERGY_COST_GHOST);
}

TEST_CASE("pde::plan_for_threads_image_prompt") {
  const DecisionInput input = test_decision_input();
  const ActionPlan plan = plan_for(input, ActionType::ReplyTextImage, {}, std::nullopt,
                                   std::nullopt, ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(plan.action_type == ActionType::ReplyTextImage);
  // no caption exists at decision time — the composer has not run
  REQUIRE(plan.image_caption == std::nullopt);

  const ActionPlan ghost = plan_for(input, ActionType::Ghost, {}, std::nullopt, std::nullopt,
                                    ImageRef::Face, std::nullopt, std::nullopt);
  // ghost carries no image prompt
  REQUIRE(ghost.image_caption == std::nullopt);
}

TEST_CASE("pde::plan_for_threads_image_ref_and_aspect") {
  const DecisionInput input =
      test_decision_input(); // reuse the helper the sibling plan_for tests use
  const ActionPlan plan = plan_for(input, ActionType::ReplyImage, {}, std::nullopt, std::nullopt,
                                   ImageRef::Previous, "9:16", std::nullopt);
  REQUIRE(plan.image_ref == ImageRef::Previous);
  REQUIRE(plan.aspect_ratio == std::optional<std::string>{"9:16"});

  // ghost discards image fields → defaults
  const ActionPlan ghost = plan_for(input, ActionType::Ghost, {}, std::nullopt, std::nullopt,
                                    ImageRef::Previous, "9:16", std::nullopt);
  REQUIRE(ghost.image_ref == ImageRef::Face);
  REQUIRE(ghost.aspect_ratio == std::nullopt);
}

TEST_CASE("pde::plan_for_keeps_mode_for_text_bearing_drops_for_image_and_ghost") {
  const DecisionInput input = test_decision_input();
  const std::optional<ReplyMode> mode = ReplyMode::Listen;

  const ActionPlan text = plan_for(input, ActionType::ReplyText, {}, mode, std::nullopt,
                                   ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(text.reply_mode == std::optional<ReplyMode>{ReplyMode::Listen});

  const ActionPlan text_image = plan_for(input, ActionType::ReplyTextImage, {}, mode, std::nullopt,
                                         ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(text_image.reply_mode == std::optional<ReplyMode>{ReplyMode::Listen});

  const ActionPlan image_only = plan_for(input, ActionType::ReplyImage, {}, mode, std::nullopt,
                                         ImageRef::Face, std::nullopt, std::nullopt);
  // bare image turn drops the mode
  REQUIRE(image_only.reply_mode == std::nullopt);

  const ActionPlan ghost = plan_for(input, ActionType::Ghost, {}, mode, std::nullopt,
                                    ImageRef::Face, std::nullopt, std::nullopt);
  // ghost carries no mode
  REQUIRE(ghost.reply_mode == std::nullopt);

  const ActionPlan qa = plan_for(input, ActionType::ProductQa, {}, mode, std::nullopt,
                                 ImageRef::Face, std::nullopt, std::nullopt);
  // product_qa carries no mode
  REQUIRE(qa.reply_mode == std::nullopt);
}

TEST_CASE("pde::plans_start_with_default_nudges") {
  const DecisionInput input = test_decision_input();
  const ActionPlan plan = plan_for(input, ActionType::ReplyText, {}, std::nullopt, std::nullopt,
                                   ImageRef::Face, std::nullopt, std::nullopt);
  // roll happens in the stream, not here
  REQUIRE(plan.nudges == TurnNudges());
  REQUIRE(decide(input).nudges == TurnNudges());
  REQUIRE(decide(input).reply_mode == std::nullopt);
}

TEST_CASE("pde::plan_for_keeps_clothing_for_text_bearing_drops_elsewhere") {
  const DecisionInput input = test_decision_input(); // the module's existing DecisionInput helper
  const std::optional<std::string> clothing = "米色针织开衫和短裤";

  const ActionPlan text = plan_for(input, ActionType::ReplyText, {}, std::nullopt, clothing,
                                   ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(text.clothing == std::optional<std::string>{"米色针织开衫和短裤"});

  const ActionPlan text_image = plan_for(input, ActionType::ReplyTextImage, {}, std::nullopt,
                                         clothing, ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(text_image.clothing == std::optional<std::string>{"米色针织开衫和短裤"});

  const ActionPlan image_only = plan_for(input, ActionType::ReplyImage, {}, std::nullopt, clothing,
                                         ImageRef::Face, std::nullopt, std::nullopt);
  // the composer dresses a bare image turn (spec 2026-10-12 §6.2)
  REQUIRE(image_only.clothing == std::optional<std::string>{"米色针织开衫和短裤"});

  const ActionPlan ghost = plan_for(input, ActionType::Ghost, {}, std::nullopt, clothing,
                                    ImageRef::Face, std::nullopt, std::nullopt);
  // ghost discards clothing like tone
  REQUIRE(ghost.clothing == std::nullopt);

  const ActionPlan qa = plan_for(input, ActionType::ProductQa, {}, std::nullopt, clothing,
                                 ImageRef::Face, std::nullopt, std::nullopt);
  // product_qa is an out-of-character aside
  REQUIRE(qa.clothing == std::nullopt);

  // Rule engine never dresses the character.
  REQUIRE(decide(input).clothing == std::nullopt);
}

TEST_CASE("pde::plan_for_product_qa_is_inert_out_of_character_plan") {
  const DecisionInput input = test_decision_input(); // the module's existing DecisionInput helper
  const ActionPlan plan = plan_for(input, ActionType::ProductQa, {"ignored"}, std::nullopt,
                                   std::nullopt, ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(plan.action_type == ActionType::ProductQa);
  REQUIRE(plan.reply_style == ReplyStyle::Neutral);
  // zero deltas — a product answer moves no relationship axis
  REQUIRE(plan.affinity_deltas.warmth == 0.0);
  REQUIRE(plan.affinity_deltas.trust == 0.0);
  REQUIRE(plan.affinity_deltas.intrigue == 0.0);
  REQUIRE(plan.affinity_deltas.intimacy == 0.0);
  REQUIRE(plan.affinity_deltas.patience == 0.0);
  REQUIRE(plan.affinity_deltas.tension == 0.0);
  REQUIRE(plan.energy_cost == 0.0);
  REQUIRE(plan.context_hints.empty()); // hints/mode dropped — no persona prompt
  REQUIRE(!plan.reply_mode.has_value());
  REQUIRE(!is_text_reply(ActionType::ProductQa));
}

TEST_CASE("pde::a_named_outfit_wins_over_the_judge_on_every_reply_plan") {
  const DecisionInput input = input_of(with_outfit(user_msg("hi"), "红色旗袍"));
  for (const ActionType action :
       {ActionType::ReplyText, ActionType::ReplyTextImage, ActionType::ReplyImage}) {
    const ActionPlan plan = plan_for(input, action, {}, std::nullopt, "运动服", ImageRef::Face,
                                     std::nullopt, std::nullopt);
    REQUIRE(plan.clothing == std::optional<std::string>{"红色旗袍"});
  }
  const ActionPlan ghost = plan_for(input, ActionType::Ghost, {}, std::nullopt, std::nullopt,
                                    ImageRef::Face, std::nullopt, std::nullopt);
  // a ghost has nobody to dress
  REQUIRE(ghost.clothing == std::nullopt);
  // the rule PDE wears it too
  REQUIRE(decide(input).clothing == std::optional<std::string>{"红色旗袍"});
}

TEST_CASE("pde::decide_dresses_an_action_turn_in_the_named_outfit") {
  const DecisionInput input = input_of(with_outfit(action_msg(act<UserAction::Hug>()), "红色旗袍"));
  REQUIRE(decide(input).clothing == std::optional<std::string>{"红色旗袍"});
}

TEST_CASE("pde::a_bare_image_turn_keeps_clothing_but_still_drops_the_reply_mode") {
  const DecisionInput input = test_decision_input();
  const ActionPlan plan = plan_for(input, ActionType::ReplyImage, {}, ReplyMode::Ask, "运动服",
                                   ImageRef::Face, std::nullopt, std::nullopt);
  REQUIRE(plan.clothing == std::optional<std::string>{"运动服"});
  REQUIRE(plan.reply_mode == std::nullopt);
}

TEST_CASE("pde::decide_on_an_action_turn_replies_and_accepts_even_when_ghost_signals_present") {
  // Same affinity that drives test_ghost_threshold_triggers_ghost_action.
  Affinity affinity = base_affinity();
  affinity.intrigue = 0.05;
  affinity.patience = 0.05;
  affinity.tension = 0.5;
  const DecisionInput input{
      .event = action_msg(act<UserAction::Kiss>()),
      .affinity = affinity,
      .persona = base_persona(),
      .signals = base_signals(),
  };
  const ActionPlan plan = decide(input);
  REQUIRE(plan.action_type == ActionType::ReplyText);
  REQUIRE(plan.action_response == std::optional<ActionResponse>{ActionResponse::Accept});
}

TEST_CASE("pde::decide_without_an_action_carries_no_response") {
  const DecisionInput input = input_of(user_msg("hi"));
  REQUIRE(decide(input).action_response == std::nullopt);
}

TEST_CASE("pde::plan_for_settles_the_response_on_action_turns_only") {
  const DecisionInput with_action = input_of(action_msg(act<UserAction::Hug>()));
  const auto text = [](const DecisionInput& input, std::optional<ActionResponse> r) {
    return plan_for(input, ActionType::ReplyText, {}, std::nullopt, std::nullopt, ImageRef::Face,
                    std::nullopt, r);
  };
  REQUIRE(text(with_action, ActionResponse::Refuse).action_response ==
          std::optional<ActionResponse>{ActionResponse::Refuse});
  // a judge that abstained falls back to accept
  REQUIRE(text(with_action, std::nullopt).action_response ==
          std::optional<ActionResponse>{ActionResponse::Accept});
  DecisionInput plain = with_action;
  plain.event = user_msg("hi");
  // a stray verdict on a turn without an action is ignored
  REQUIRE(text(plain, ActionResponse::Refuse).action_response == std::nullopt);
  // A forced image-only reply still answers the action.
  const ActionPlan image =
      plan_for(with_action, ActionType::ReplyImage, {}, std::nullopt, std::nullopt, ImageRef::Face,
               std::nullopt, ActionResponse::Refuse);
  REQUIRE(image.action_response == std::optional<ActionResponse>{ActionResponse::Refuse});
}

// A strip is ruled out before the judge for a pair whose scopes are not romance-compatible (spec
// 2026-11-08-strip-and-world-setting-design.md §2.1).
TEST_CASE("pde::strip_needs_a_compatible_pair") {
  const Event strip = action_msg(act<UserAction::Strip>());
  // engine defaults are not compatible
  REQUIRE(romance_ruled_out(strip, 0.0));
  Event romantic = strip;
  message_of(romantic).memory_scope = MemoryScope::Full;
  message_of(romantic).affinity_scope = AffinityScope::full();
  REQUIRE(!romance_ruled_out(romantic, 0.0));
  Event neutral_fallback = strip;
  message_of(neutral_fallback).memory_scope = MemoryScope::NeutralOnly;
  message_of(neutral_fallback).affinity_scope = AffinityScope::full();
  REQUIRE(!romance_ruled_out(neutral_fallback, 0.0));
  REQUIRE(!romance_ruled_out(action_msg(act<UserAction::Kiss>()), 0.0));
  REQUIRE(!romance_ruled_out(user_msg("hi"), 0.0));
}

// No naturism action is ruled out before the judge for romance compatibility: a shower, a bath and
// a sauna reach the judge on any scopes (spec 2026-11-27-together-action-groups-design.md §5.1).
TEST_CASE("pde::a_shower_or_a_bath_together_reaches_the_judge_on_any_scopes") {
  struct Scopes {
    MemoryScope memory;
    AffinityScope affinity;
    bool compatible;
  };
  const std::array<Scopes, 3> scopes{
      Scopes{.memory = MemoryScope_default(), .affinity = AffinityScope(), .compatible = false},
      Scopes{.memory = MemoryScope::Full, .affinity = AffinityScope::full(), .compatible = true},
      Scopes{
          .memory = MemoryScope::NeutralOnly,
          .affinity = AffinityScope::full(),
          .compatible = true,
      },
  };
  for (const UserAction& a : {act<UserAction::ShowerTogether>(), act<UserAction::BathTogether>()}) {
    for (const Scopes& s : scopes) {
      REQUIRE(!together_ruled_out(scoped(a, s.memory, s.affinity), false, 0.0));
    }
  }
  for (const Scopes& s : scopes) {
    REQUIRE(!together_ruled_out(scoped(act<UserAction::SaunaTogether>(), s.memory, s.affinity),
                                false, 0.0));
  }
  REQUIRE(!together_ruled_out(action_msg(act<UserAction::Strip>()), false, 0.0));
  REQUIRE(!together_ruled_out(action_msg(act<UserAction::Kiss>()), false, 0.0));
  REQUIRE(!together_ruled_out(user_msg("hi"), false, 0.0));
}

// A machine never goes to the toilet, and no naturism action is refused before the judge for
// romance compatibility (spec 2026-11-27-together-action-groups-design.md §5.1); `sex_together`'s
// gate is tested on its own.
TEST_CASE("pde::only_a_machines_toilet_is_ruled_out") {
  for (const UserAction& a : {
           act<UserAction::ShowerTogether>(),
           act<UserAction::BathTogether>(),
           act<UserAction::StreakTogether>(),
           act<UserAction::SkinnyDipTogether>(),
           act<UserAction::RideHorseNakedTogether>(),
           act<UserAction::YogaNakedTogether>(),
           act<UserAction::HikeNakedTogether>(),
           act<UserAction::HotSpringNakedTogether>(),
       }) {
    for (const bool compatible : {false, true}) {
      for (const bool machine : {false, true}) {
        REQUIRE(!together_ruled_out(scoped(a, compatible), machine, 0.0));
      }
    }
  }
  for (const bool compatible : {false, true}) {
    const Event toilet = scoped(act<UserAction::ToiletTogether>(), compatible);
    REQUIRE(together_ruled_out(toilet, true, 0.0));
    REQUIRE(!together_ruled_out(toilet, false, 0.0));
  }
  for (const UserAction& a : {
           act<UserAction::SaunaTogether>(),
           act<UserAction::FallAsleepTogether>(),
           act<UserAction::WalkTogether>(),
           act<UserAction::JogTogether>(),
           act<UserAction::YogaTogether>(),
           act<UserAction::StargazeTogether>(),
           act<UserAction::RideHorseTogether>(),
           act<UserAction::SmokeTogether>(),
           act<UserAction::SmokeWeedTogether>(),
           act<UserAction::DrinkTogether>(),
           act<UserAction::Propose>(),
       }) {
    for (const bool compatible : {false, true}) {
      REQUIRE(!together_ruled_out(scoped(a, compatible), true, 0.0));
    }
  }
}

TEST_CASE("pde::date_gate_by_duration_bond_and_offline") {
  const auto date = [](DateDuration duration) {
    return action_msg(act(UserAction::Date{
        .duration = duration,
        .place = "海边",
        .content = "看海",
    }));
  };
  const Event short_date = date(DateDuration::Short);
  REQUIRE(!date_ruled_out(short_date, 1, false));
  REQUIRE(date_ruled_out(short_date, 1, true));
  const Event mid = date(DateDuration::Mid);
  REQUIRE(date_ruled_out(mid, 1, false));
  REQUIRE(!date_ruled_out(mid, 2, false));
  REQUIRE(date_ruled_out(mid, 5, true));
  const Event kiss = action_msg(act<UserAction::Kiss>());
  for (std::uint8_t tier = 0; tier <= 5; ++tier) {
    for (const bool offline : {false, true}) {
      REQUIRE(!date_ruled_out(kiss, tier, offline));
    }
  }
  REQUIRE(!date_ruled_out(user_msg("hi"), 1, true));
}

// Spec 2026-11-23-twelve-together-actions-and-propose-design.md §5: a habit action is rolled as a
// give of its item is, and only when the persona's key is explicitly `false`.
TEST_CASE("pde::a_habit_action_is_rolled_as_a_give_of_its_item") {
  struct Case {
    UserAction action;
    Habits habits;
  };
  const std::vector<Case> cases{
      {.action = act<UserAction::SmokeTogether>(), .habits = Habits{.smoking = false}},
      {.action = act<UserAction::SmokeWeedTogether>(), .habits = Habits{.drug = false}},
      {.action = act<UserAction::DrinkTogether>(), .habits = Habits{.alcoholic = false}},
  };
  for (const Case& c : cases) {
    const Event e = action_msg(c.action);
    REQUIRE(!refuses_give(e, with_habits(c.habits), UNUSED_SUBSTANCE_ACCEPT - 1e-9));
    REQUIRE(refuses_give(e, with_habits(c.habits), UNUSED_SUBSTANCE_ACCEPT));
    REQUIRE(refuses_give(e, with_habits(c.habits), 0.99));
    // An unset key never rolls.
    REQUIRE(!refuses_give(e, with_habits(Habits()), 0.99));
  }
  const Habits all_true{.smoking = true, .alcoholic = true, .drug = true};
  const Habits all_false{
      .smoking = false,
      .alcoholic = false,
      .drug = false,
      .coffee = false,
      .gluttony = false,
  };
  for (const UserAction& a : {
           act<UserAction::SmokeTogether>(),
           act<UserAction::SmokeWeedTogether>(),
           act<UserAction::DrinkTogether>(),
       }) {
    REQUIRE(!refuses_give(action_msg(a), with_habits(all_true), 0.99));
  }
  // Not a habit action: never rolled, whatever she does not use.
  for (const UserAction& a : {
           act<UserAction::WalkTogether>(),
           UserAction::sex_together(),
           act<UserAction::Propose>(),
       }) {
    REQUIRE(!refuses_give(action_msg(a), with_habits(all_false), 0.99));
  }
}

// Spec 2026-11-23-hot-spring-fight-challenge-bet-design.md §4.
TEST_CASE("pde::a_fight_together_needs_a_fantasy_world") {
  const Event fight = action_msg(act<UserAction::FightTogether>());
  REQUIRE(world_ruled_out(fight, Setting::Modern));
  REQUIRE(world_ruled_out(fight, Setting_default()));
  REQUIRE(!world_ruled_out(fight, Setting::Fantasy));
  for (const UserAction& a : {
           act<UserAction::HotSpringTogether>(),
           act<UserAction::Challenge>(),
           act<UserAction::Bet>(),
           act<UserAction::SaunaTogether>(),
       }) {
    REQUIRE(!world_ruled_out(action_msg(a), Setting::Modern));
  }
  REQUIRE(!world_ruled_out(user_msg("hi"), Setting::Modern));
}

// Spec 2026-12-09-unclothed-world-battle-maidens-and-four-wear-styles-design.md §2.3.
TEST_CASE("pde::a_world_without_clothes_rules_out_the_clothing_actions") {
  std::vector<UserAction> clothing;
  clothing.reserve(WearStyle_ALL.size() + 4);
  for (const WearStyle style : WearStyle_ALL) {
    clothing.push_back(act(UserAction::AskWear{.style = style, .name = "x"}));
  }
  clothing.push_back(act(UserAction::AskWear{.style = std::nullopt, .name = std::nullopt}));
  clothing.push_back(act<UserAction::Strip>());
  clothing.push_back(act<UserAction::AskStrip>());
  clothing.push_back(act(UserAction::Gift{.kind = ItemKind::Clothing, .name = "红色旗袍"}));
  const std::array<UserAction, 4> other{
      act(UserAction::Gift{.kind = ItemKind::Item, .name = "摩托车"}),
      act(UserAction::Give{.item = GivenItem::Book, .name = std::nullopt, .quantity = 1}),
      act<UserAction::Kiss>(),
      act<UserAction::WalkTogether>(),
  };
  for (const UserAction& a : clothing) {
    REQUIRE(world_ruled_out(action_msg(a), Setting::Unclothed));
    for (const Setting s : {Setting::Modern, Setting::BattleMaidens, Setting::Fantasy}) {
      REQUIRE(!world_ruled_out(action_msg(a), s));
    }
  }
  for (const UserAction& a : other) {
    for (const Setting s : {Setting::Unclothed, Setting::Modern, Setting::BattleMaidens}) {
      REQUIRE(!world_ruled_out(action_msg(a), s));
    }
  }
}

// Spec 2026-12-11-ask-wear-accessory-four-worlds-removed-and-card-v1-7-1-design.md §4.2: no world
// refuses an accessory, a world without clothes or one that rules out kinds of clothes included,
// and no taste rolls it.
TEST_CASE("pde::an_accessory_is_not_about_clothes") {
  for (const Accessory accessory : Accessory_ALL) {
    const Event a = action_msg(act(UserAction::AskWearAccessory{.accessory = accessory}));
    for (const Setting s : {
             Setting::Unclothed,
             Setting::NoUnderwear,
             Setting::NoOuterwear,
             Setting::LeafClothes,
             Setting::Modern,
         }) {
      REQUIRE(!world_ruled_out(a, s));
    }
    const PersonaTraits p{.naturism = Taste::Dislike, .risky = Taste::Dislike};
    REQUIRE(taste_roll(a, p, 0.0) == std::nullopt);
  }
}

// §2.4: no naturism roll in a world without clothes.
TEST_CASE("pde::no_naturism_roll_in_a_world_without_clothes") {
  const Event dip = action_msg(act<UserAction::SkinnyDipTogether>());
  for (const Taste naturism : {Taste::Love, Taste::Dislike}) {
    const PersonaTraits p{.setting = Worlds(Setting::Unclothed), .naturism = naturism};
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(taste_roll(dip, p, roll) == std::nullopt);
    }
  }
}

// §3.2: in the battle maidens' world a neutral or absent `naturism` reads as `love`; `dislike`
// stays; the fears still lower it.
TEST_CASE("pde::battle_maidens_take_to_the_naturism_group") {
  const std::optional<ActionResponse> yes = ActionResponse::Accept;
  const std::optional<ActionResponse> no = ActionResponse::Refuse;
  const auto maiden = [](Taste naturism) {
    return PersonaTraits{.setting = Worlds(Setting::BattleMaidens), .naturism = naturism};
  };
  const Event dip = action_msg(act<UserAction::SkinnyDipTogether>());
  REQUIRE(taste_roll(dip, maiden(Taste::Neutral), 0.0) == yes);
  REQUIRE(taste_roll(dip, maiden(Taste::Neutral), 0.99) == std::nullopt);
  REQUIRE(taste_roll(dip, PersonaTraits{.setting = Worlds(Setting::BattleMaidens)}, 0.0) == yes);
  REQUIRE(taste_roll(dip, maiden(Taste::Dislike), 0.99) == no);
  REQUIRE(taste_roll(dip, maiden(Taste::Love), 0.0) == yes);
  const Event underwear = action_msg(act(UserAction::AskWear{
      .style = WearStyle::Underwear,
      .name = std::nullopt,
  }));
  REQUIRE(taste_roll(underwear, maiden(Taste::Neutral), 0.0) == yes);
  const Event leaf = action_msg(act(UserAction::AskWear{
      .style = WearStyle::Leaf,
      .name = std::nullopt,
  }));
  REQUIRE(taste_roll(leaf, maiden(Taste::Neutral), 0.0) == yes);
  for (const double roll : {0.0, 0.99}) {
    REQUIRE(taste_roll(leaf, PersonaTraits(), roll) == std::nullopt);
  }
  // `fear_heat` lowers love to neutral: no roll.
  const Event spring = action_msg(act<UserAction::HotSpringNakedTogether>());
  PersonaTraits hot = maiden(Taste::Neutral);
  hot.fear_heat = true;
  for (const double roll : {0.0, 0.99}) {
    REQUIRE(taste_roll(spring, hot, roll) == std::nullopt);
  }
  // In `modern` a neutral key makes no roll, as before.
  const PersonaTraits modern = PersonaTraits();
  for (const Event* e : {&dip, &underwear}) {
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(taste_roll(*e, modern, roll) == std::nullopt);
    }
  }
}

// Spec 2026-12-09-card-v1-6-1-design.md §5.5.
TEST_CASE("pde::the_underwear_key_reads_an_ask_wear_of_underwear_and_lingerie") {
  const auto ask = [](WearStyle style) {
    return action_msg(act(UserAction::AskWear{.style = style, .name = std::nullopt}));
  };
  const auto with = [](Taste underwear, Taste naturism) {
    return PersonaTraits{.naturism = naturism, .underwear = underwear};
  };
  const std::optional<ActionResponse> yes = ActionResponse::Accept;
  const std::optional<ActionResponse> no = ActionResponse::Refuse;
  const Event underwear = ask(WearStyle::Underwear);
  const Event lingerie = ask(WearStyle::Lingerie);
  // `love` and `dislike` decide both styles, ahead of `naturism`.
  for (const Event* e : {&underwear, &lingerie}) {
    REQUIRE(taste_roll(*e, with(Taste::Love, Taste::Dislike), 0.0) == yes);
    REQUIRE(taste_roll(*e, with(Taste::Dislike, Taste::Love), 0.99) == no);
  }
  // `neutral`: underwear is `naturism`'s, as before; lingerie is the judge's.
  REQUIRE(taste_roll(underwear, with(Taste::Neutral, Taste::Love), 0.0) == yes);
  REQUIRE(taste_roll(underwear, with(Taste::Neutral, Taste::Dislike), 0.99) == no);
  for (const Taste naturism : {Taste::Love, Taste::Neutral, Taste::Dislike}) {
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(taste_roll(lingerie, with(Taste::Neutral, naturism), roll) == std::nullopt);
    }
  }
  // No other style reads the key.
  for (const WearStyle style : {WearStyle::Swimsuit, WearStyle::Pajamas, WearStyle::Maid}) {
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(taste_roll(ask(style), with(Taste::Love, Taste::Neutral), roll) ==
              taste_roll(ask(style), with(Taste::Neutral, Taste::Neutral), roll));
    }
  }
}

// Spec 2026-12-09-card-v1-6-1-design.md §7.3.
TEST_CASE("pde::the_new_worlds_rule_out_what_they_lack") {
  using enum Setting;
  const std::vector<WorldsRow> rows{
      {
          .action = act<UserAction::FightTogether>(),
          .lacking = {Steampunk, IndustrialRevolution},
          .having =
              {
                  Cyberpunk,
                  Wasteland,
                  Digital,
                  MonsterTrainer,
                  Ancient,
                  Medieval,
                  Renaissance,
                  AgeOfDiscovery,
              },
      },
      {
          .action = act<UserAction::DiscoTogether>(),
          .lacking =
              {
                  Wasteland,
                  Steampunk,
                  Ancient,
                  Medieval,
                  Renaissance,
                  AgeOfDiscovery,
                  IndustrialRevolution,
                  Mmorpg,
                  Shang,
              },
          .having = {Cyberpunk, Digital},
      },
      {
          .action = act<UserAction::CycleTogether>(),
          .lacking = {Digital, AgeOfDiscovery, Mmorpg, Paleolithic, Shang},
          .having = {Cyberpunk, Wasteland, Steampunk, IndustrialRevolution},
      },
      {
          .action = act<UserAction::ViewHouseTogether>(),
          .lacking = {Wasteland, Digital, Ancient, Medieval},
          .having =
              {
                  Cyberpunk,
                  Steampunk,
                  Renaissance,
                  AgeOfDiscovery,
                  IndustrialRevolution,
              },
      },
      {
          .action = act<UserAction::HighSpeedRailTogether>(),
          .lacking = {Wasteland, Steampunk},
          .having = {Cyberpunk, Digital, MonsterTrainer},
      },
      {
          .action = act<UserAction::HikeTogether>(),
          .lacking = {},
          .having =
              {
                  Cyberpunk,
                  Wasteland,
                  Steampunk,
                  Digital,
                  MonsterTrainer,
                  Ancient,
                  Medieval,
                  Renaissance,
                  AgeOfDiscovery,
                  IndustrialRevolution,
              },
      },
  };
  check_worlds(rows);
}

// Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §6.1.
TEST_CASE("pde::the_v1_6_2_worlds_rule_out_what_they_lack") {
  using enum Setting;
  const std::vector<WorldsRow> rows{
      {
          .action = act<UserAction::FightTogether>(),
          .lacking = {Technocracy, Upheaval, Rebuilding, BoomYears},
          .having =
              {
                  WartimeSpy,
                  UncannyPowers,
                  Outbreak,
                  DrownedWorld,
                  LastTrain,
                  Frozen,
                  DawnOfCreation,
              },
      },
      {
          .action = act<UserAction::DiscoTogether>(),
          .lacking = {Upheaval, WartimeSpy, Rebuilding, Frozen, LastTrain, BodyCult},
          .having = {Technocracy, BoomYears},
      },
      {
          .action = act<UserAction::CycleTogether>(),
          .lacking = {DrownedWorld, LastTrain, WizardSchool, DawnOfCreation},
          .having = {Frozen, Upheaval, Outbreak},
      },
      {
          .action = act<UserAction::ViewHouseTogether>(),
          .lacking = {DrownedWorld, LastTrain, Frozen, WizardSchool},
          .having = {Renaissance, BodyCult, Rebuilding},
      },
      {
          .action = act<UserAction::BuyCarTogether>(),
          .lacking = {DrownedWorld, LastTrain, Renaissance, DawnOfCreation},
          .having = {Frozen, WartimeSpy, BoomYears},
      },
  };
  check_worlds(rows);
}

// Spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-design.md
// §5.5: a `toilet_together` is refused before the judge in `no_toilets`, which has no toilets, and
// nowhere else; alone, `no_toilets` rules out nothing else that `modern` has.
TEST_CASE("pde::a_toilet_together_needs_a_world_with_toilets") {
  const Event toilet = action_msg(act<UserAction::ToiletTogether>());
  for (const Setting s : Setting_ALL) {
    REQUIRE(world_ruled_out(toilet, s) == (s == Setting::NoToilets));
  }
  for (const UserAction& a : {
           act<UserAction::HikeTogether>(),
           act<UserAction::FightTogether>(),
           act<UserAction::SkinnyDipTogether>(),
           act<UserAction::Strip>(),
           act<UserAction::Bet>(),
       }) {
    REQUIRE(world_ruled_out(action_msg(a), Setting::NoToilets) ==
            world_ruled_out(action_msg(a), Setting::Modern));
  }
  REQUIRE(!world_ruled_out(user_msg("hi"), Setting::NoToilets));
}

// §6.2: in `body_cult` a neutral or absent `naturism` reads as `love`, as in the battle maidens'
// world; `dislike` stays. In every other world that has clothes a neutral key rolls nothing.
TEST_CASE("pde::body_cult_takes_to_the_naturism_group") {
  const std::optional<ActionResponse> yes = ActionResponse::Accept;
  const std::optional<ActionResponse> no = ActionResponse::Refuse;
  const Event dip = action_msg(act<UserAction::SkinnyDipTogether>());
  const auto devotee = [](Taste naturism) {
    return PersonaTraits{.setting = Worlds(Setting::BodyCult), .naturism = naturism};
  };
  REQUIRE(taste_roll(dip, devotee(Taste::Neutral), 0.0) == yes);
  REQUIRE(taste_roll(dip, devotee(Taste::Neutral), 0.99) == std::nullopt);
  REQUIRE(taste_roll(dip, PersonaTraits{.setting = Worlds(Setting::BodyCult)}, 0.0) == yes);
  REQUIRE(taste_roll(dip, devotee(Taste::Dislike), 0.99) == no);
  REQUIRE(taste_roll(dip, devotee(Taste::Dislike), 0.0) == std::nullopt);
  REQUIRE(taste_roll(dip, devotee(Taste::Love), 0.0) == yes);
  for (const Setting setting : Setting_ALL) {
    if (setting == Setting::BodyCult || setting == Setting::BattleMaidens ||
        setting == Setting::Unclothed) {
      continue;
    }
    const PersonaTraits neutral{.setting = Worlds(setting)};
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(taste_roll(dip, neutral, roll) == std::nullopt);
    }
  }
}

// Spec 2026-11-24-focused-tone-four-together-actions-and-user-gender-design.md §6.
TEST_CASE("pde::a_cycle_together_needs_a_modern_world") {
  const Event cycle = action_msg(act<UserAction::CycleTogether>());
  REQUIRE(world_ruled_out(cycle, Setting::Fantasy));
  REQUIRE(!world_ruled_out(cycle, Setting::Modern));
  REQUIRE(!world_ruled_out(cycle, Setting_default())); // absent reads modern
  for (const UserAction& a : {
           act<UserAction::WorkoutTogether>(),
           act<UserAction::SwimTogether>(),
           act<UserAction::HikeTogether>(),
           act<UserAction::JogTogether>(),
           act<UserAction::ShowerTogether>(),
           act<UserAction::Kiss>(),
       }) {
    for (const Setting s : {Setting::Modern, Setting::Fantasy}) {
      REQUIRE(!world_ruled_out(action_msg(a), s));
    }
  }
}

// Spec 2026-11-26-more-together-actions-bath-outfit-chemistry-drop-and-custom-together-design.md
// §4: `skinny_dip_together` is rolled as `swim_together` is; its five siblings are neither rolled
// nor world-bound. No naturism action is gated (spec 2026-11-27-together-action-groups-design.md
// §5.1).
TEST_CASE("pde::skinny_dip_is_rolled_on_her_period") {
  const auto dip = [](bool compatible) {
    return scoped(act<UserAction::SkinnyDipTogether>(), compatible);
  };
  REQUIRE(!together_ruled_out(dip(false), false, 0.0));
  REQUIRE(!together_ruled_out(dip(true), false, 0.0));
  REQUIRE(period_refuses(action_msg(act<UserAction::SkinnyDipTogether>()), true, 0.5));
  REQUIRE(!period_refuses(action_msg(act<UserAction::SkinnyDipTogether>()), true, 0.1));
  for (const UserAction& a : {
           UserAction::dance_together(),
           act<UserAction::AdventureTogether>(),
           act<UserAction::PlayWithFireTogether>(),
           act<UserAction::SingTogether>(),
           act<UserAction::CommitCrimeTogether>(),
           act<UserAction::FishTogether>(),
       }) {
    REQUIRE(!together_ruled_out(scoped(a, false), true, 0.0));
    REQUIRE(!period_refuses(action_msg(a), true, 0.9));
    for (const Setting s : {Setting::Modern, Setting::Fantasy}) {
      REQUIRE(!world_ruled_out(action_msg(a), s));
    }
  }
  REQUIRE(!world_ruled_out(action_msg(act<UserAction::SkinnyDipTogether>()), Setting::Fantasy));
  // The naked ride is dry, so never rolled.
  const auto ride = [](bool compatible) {
    return scoped(act<UserAction::RideHorseNakedTogether>(), compatible);
  };
  REQUIRE(!together_ruled_out(ride(false), false, 0.0));
  REQUIRE(!together_ruled_out(ride(true), false, 0.0));
  REQUIRE(!period_refuses(action_msg(act<UserAction::RideHorseNakedTogether>()), true, 0.9));
  for (const Setting s : {Setting::Modern, Setting::Fantasy}) {
    REQUIRE(!world_ruled_out(action_msg(act<UserAction::RideHorseNakedTogether>()), s));
  }
}

// Spec 2026-11-27-passion-group-design.md §4, §5.4: `sex_together` is gated for an incompatible
// pair unless it ignores orientation; the naturism actions stay ungated, and her period still
// rolls sex.
TEST_CASE("pde::sex_together_is_gated_unless_it_ignores_orientation") {
  const UserAction bypass = act(UserAction::SexTogether{
      .name = std::nullopt,
      .active = std::nullopt,
      .remain_clothing = RemainClothing(),
      .ignore_orientation = true,
      .protection = true,
  });
  REQUIRE(together_ruled_out(scoped(UserAction::sex_together(), false), false, 0.0));
  REQUIRE(!together_ruled_out(scoped(UserAction::sex_together(), true), false, 0.0));
  REQUIRE(!together_ruled_out(scoped(bypass, false), false, 0.0));
  REQUIRE(!together_ruled_out(scoped(bypass, true), false, 0.0));
  for (const UserAction& a :
       {act<UserAction::ShowerTogether>(), act<UserAction::StreakTogether>()}) {
    REQUIRE(!together_ruled_out(scoped(a, false), false, 0.0));
  }
  REQUIRE(period_refuses(action_msg(bypass), true, 0.5));
}

// Spec 2026-11-26-more-together-actions-bath-outfit-chemistry-drop-and-custom-together-design.md
// §8.1: nothing rules a `custom_together` out before the judge, and her period does not roll it.
TEST_CASE("pde::custom_together_is_not_ruled_out_or_rolled") {
  const UserAction a = act(UserAction::CustomTogether{.text = "去海边放烟花"});
  // The default scopes are not romance-compatible.
  const Event e = action_msg(a);
  REQUIRE(!together_ruled_out(e, false, 0.0));
  REQUIRE(!together_ruled_out(e, true, 0.0));
  REQUIRE(!period_refuses(e, true, 0.99));
  for (const Setting s : {Setting::Modern, Setting::Fantasy}) {
    REQUIRE(!world_ruled_out(e, s));
  }
}

// Spec 2026-11-24-period-cycle-design.md §8: during her period sex and the water actions are
// refused on a roll at or above one in three; no other action is rolled, and nothing is outside her
// period. The water actions are those whose kind is wet (spec 2026-11-27-together-action-
// groups-design.md §5.2).
TEST_CASE("pde::her_period_refuses_sex_and_water_two_times_in_three") {
  for (const UserAction& a : {
           UserAction::sex_together(),
           act<UserAction::BathTogether>(),
           act<UserAction::ShowerTogether>(),
           act<UserAction::HotSpringTogether>(),
           act<UserAction::SaunaTogether>(),
           act<UserAction::SwimTogether>(),
           act<UserAction::SkinnyDipTogether>(),
           act<UserAction::HotSpringNakedTogether>(),
       }) {
    REQUIRE(!period_refuses(action_msg(a), true, 0.33));
    REQUIRE(period_refuses(action_msg(a), true, 1.0 / 3.0));
    REQUIRE(period_refuses(action_msg(a), true, 0.99));
    REQUIRE(!period_refuses(action_msg(a), false, 0.99));
  }
  for (const UserAction& a : {
           act<UserAction::Strip>(),
           act<UserAction::StreakTogether>(),
           act<UserAction::RideHorseNakedTogether>(),
           act<UserAction::YogaNakedTogether>(),
           act<UserAction::HikeNakedTogether>(),
           act<UserAction::Kiss>(),
           act<UserAction::Lick>(),
           act<UserAction::FallAsleepTogether>(),
           act<UserAction::WalkTogether>(),
       }) {
    REQUIRE(!period_refuses(action_msg(a), true, 0.99));
  }
  REQUIRE(!period_refuses(user_msg("hi"), true, 0.99));
}

// Spec 2026-11-23-affinity-50-design.md §6.5, §8: a proposal is put only from `dating`, `fwb` or
// `situationship`, a break-up only from a breakable status; a BYOC proposal goes to the judge as
// before and a BYOC break-up never does.
TEST_CASE("pde::a_status_ask_needs_a_status_it_is_put_from") {
  using S = RelationshipStatus;
  const Event propose = action_msg(act<UserAction::Propose>());
  const Event break_up = action_msg(act<UserAction::BreakUp>());
  for (const S s : {S::Dating, S::Fwb, S::Situationship}) {
    REQUIRE(!status_ruled_out(propose, s, true));
  }
  for (const S s : {S::None, S::Partner, S::Peer, S::Engaged, S::Ex}) {
    REQUIRE(status_ruled_out(propose, s, true));
  }
  for (const S s : {S::Dating, S::Partner, S::Fwb, S::Situationship, S::Engaged}) {
    REQUIRE(!status_ruled_out(break_up, s, true));
  }
  for (const S s : {S::None, S::Peer, S::Ex}) {
    REQUIRE(status_ruled_out(break_up, s, true));
  }
  for (const S s : RelationshipStatus_ALL) {
    REQUIRE(!status_ruled_out(propose, s, false));
    REQUIRE(status_ruled_out(break_up, s, false));
  }
  for (const UserAction& a : {
           act<UserAction::Kiss>(),
           UserAction::sex_together(),
           act<UserAction::Challenge>(),
           act<UserAction::FightTogether>(),
       }) {
    for (const S s : RelationshipStatus_ALL) {
      for (const bool genome : {true, false}) {
        REQUIRE(!status_ruled_out(action_msg(a), s, genome));
      }
    }
  }
  REQUIRE(!status_ruled_out(user_msg("hi"), S::None, true));
}

TEST_CASE("pde::refuses_give_keys_on_the_give_item") {
  const auto give = [](GivenItem item, std::optional<std::string> name = std::nullopt) {
    return action_msg(act(UserAction::Give{
        .item = item,
        .name = std::move(name),
        .quantity = 1,
    }));
  };
  const auto with = [](std::optional<bool> smoking, std::optional<bool> drug) {
    return Habits{.smoking = smoking, .drug = drug};
  };
  const Event cig = give(GivenItem::Cigarette);
  const Habits no_smoke = with(false, std::nullopt);
  REQUIRE(!refuses_give(cig, with_habits(no_smoke), 0.0));
  REQUIRE(!refuses_give(cig, with_habits(no_smoke), UNUSED_SUBSTANCE_ACCEPT - 1e-9));
  REQUIRE(refuses_give(cig, with_habits(no_smoke), UNUSED_SUBSTANCE_ACCEPT));
  REQUIRE(refuses_give(cig, with_habits(no_smoke), 0.99));
  REQUIRE(!refuses_give(cig, with_habits(with(true, std::nullopt)), 0.99));
  REQUIRE(!refuses_give(cig, with_habits(with(std::nullopt, std::nullopt)), 0.99));
  const Event weed = give(GivenItem::Herb, "大麻");
  REQUIRE(refuses_give(weed, with_habits(with(std::nullopt, false)), 0.99));
  const Event coffee = give(GivenItem::Coffee);
  REQUIRE(!refuses_give(coffee, with_habits(no_smoke), 0.99));
  const Habits no_coffee{.coffee = false};
  REQUIRE(refuses_give(coffee, with_habits(no_coffee), 0.99));
  REQUIRE(!refuses_give(give(GivenItem::Tea), with_habits(no_coffee), 0.99));
  const Event dish = give(GivenItem::Cuisine);
  const Habits no_glut{.gluttony = false};
  REQUIRE(refuses_give(dish, with_habits(no_glut), 0.99));
  REQUIRE(!refuses_give(dish, with_habits(no_glut), 0.0));
  REQUIRE(!refuses_give(give(GivenItem::Food), with_habits(no_glut), 0.99));
  REQUIRE(!refuses_give(dish, with_habits(Habits()), 0.99));
  const Habits no_sugar{.sugar = false};
  const Event sweet = give(GivenItem::Dessert);
  REQUIRE(refuses_give(sweet, with_habits(no_sugar), 0.99));
  REQUIRE(!refuses_give(sweet, with_habits(no_sugar), 0.0));
  REQUIRE(!refuses_give(give(GivenItem::Soup), with_habits(no_sugar), 0.99));
  // On a diet she turns down food, a dish and a dessert, whatever she craves; a turn with both
  // reasons still rolls once.
  const Habits diet{.gluttony = false, .sugar = true, .diet = true};
  for (const GivenItem item : {GivenItem::Food, GivenItem::Cuisine, GivenItem::Dessert}) {
    const Event e = give(item);
    REQUIRE(!refuses_give(e, with_habits(diet), UNUSED_SUBSTANCE_ACCEPT - 1e-9));
    REQUIRE(refuses_give(e, with_habits(diet), UNUSED_SUBSTANCE_ACCEPT));
  }
  for (const GivenItem item : {GivenItem::Soup, GivenItem::SoftDrink, GivenItem::Tea}) {
    REQUIRE(!refuses_give(give(item), with_habits(diet), 0.99));
  }
  const std::array<std::optional<bool>, 2> diets{false, std::nullopt};
  for (const std::optional<bool> d : diets) {
    const Habits h{.diet = d};
    REQUIRE(!refuses_give(give(GivenItem::Food), with_habits(h), 0.99));
  }
  const Event named_gift = action_msg(act(UserAction::Gift{
      .kind = ItemKind::Item,
      .name = "一条香烟",
  }));
  REQUIRE(!refuses_give(named_gift, with_habits(no_smoke), 0.99));
  REQUIRE(!refuses_give(action_msg(act<UserAction::Hug>()), with_habits(no_smoke), 0.99));
  REQUIRE(!refuses_give(user_msg("hi"), with_habits(no_smoke), 0.99));
}

// Spec 2026-11-28-dance-massage-and-passion-actions-design.md §6.1.
TEST_CASE("pde::the_passion_gestures_need_a_compatible_pair") {
  for (const UserAction& a : {
           act<UserAction::FrenchKiss>(),
           act<UserAction::Tease>(),
           act<UserAction::Lick>(),
           act<UserAction::Touch>(),
           act<UserAction::AskMassage>(),
           act<UserAction::Strip>(),
       }) {
    REQUIRE(romance_ruled_out(action_msg(a), 0.0));
    REQUIRE(!romance_ruled_out(scoped(a, true), 0.0));
  }
  for (const UserAction& a : {
           act<UserAction::Kiss>(),
           act<UserAction::HugFromBehind>(),
           act<UserAction::MassageTogether>(),
           act<UserAction::MassageNakedTogether>(),
           UserAction::dance_naked_together(),
           UserAction::dance_together(),
       }) {
    REQUIRE(!romance_ruled_out(action_msg(a), 0.0));
  }
}

// Spec 2026-11-28-dance-styles-design.md §7: one roll, three keys.
TEST_CASE("pde::the_taste_roll") {
  using enum Taste;
  const std::optional<ActionResponse> yes = ActionResponse::Accept;
  const std::optional<ActionResponse> no = ActionResponse::Refuse;
  const auto with = [](Taste dance, Taste naturism, Taste risky) {
    return PersonaTraits{.dance = dance, .naturism = naturism, .risky = risky};
  };
  // Each action reads its own key and no other.
  using Keyed = PersonaTraits (*)(Taste);
  const Keyed dance_key = [](Taste t) { return PersonaTraits{.dance = t}; };
  const Keyed naturism_key = [](Taste t) { return PersonaTraits{.naturism = t}; };
  const Keyed risky_key = [](Taste t) { return PersonaTraits{.risky = t}; };
  struct Case {
    UserAction action;
    Keyed persona;
  };
  const std::vector<Case> cases{
      {.action = UserAction::ask_dancing(), .persona = dance_key},
      {.action = UserAction::dance_together(), .persona = dance_key},
      {
          .action =
              act(UserAction::DanceTogether{.style = DanceStyle::Tango, .name = std::nullopt}),
          .persona = dance_key,
      },
      {.action = UserAction::dance_naked_together(), .persona = naturism_key},
      {.action = act<UserAction::YogaNakedTogether>(), .persona = naturism_key},
      {.action = act<UserAction::StreakTogether>(), .persona = naturism_key},
      {.action = act<UserAction::AdventureTogether>(), .persona = risky_key},
      {.action = act<UserAction::CommitCrimeTogether>(), .persona = risky_key},
      {.action = act<UserAction::Bet>(), .persona = risky_key},
  };
  for (const Case& c : cases) {
    const Event e = action_msg(c.action);
    const auto persona = c.persona;
    REQUIRE(taste_roll(e, persona(Love), 0.0) == yes);
    REQUIRE(taste_roll(e, persona(Love), LOVER_ACCEPT - 1e-9) == yes);
    REQUIRE(taste_roll(e, persona(Love), LOVER_ACCEPT) == std::nullopt);
    REQUIRE(taste_roll(e, persona(Dislike), UNUSED_SUBSTANCE_ACCEPT - 1e-9) == std::nullopt);
    REQUIRE(taste_roll(e, persona(Dislike), UNUSED_SUBSTANCE_ACCEPT) == no);
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(taste_roll(e, persona(Neutral), roll) == std::nullopt);
    }
    // The other two keys at their strongest change nothing.
    const PersonaTraits loved = persona(Love);
    const PersonaTraits others = [&] {
      if (loved.dance == Love) {
        return with(Neutral, Love, Love);
      }
      if (loved.naturism == Love) {
        return with(Love, Neutral, Love);
      }
      return with(Love, Love, Neutral);
    }();
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(taste_roll(e, others, roll) == std::nullopt);
    }
  }
  REQUIRE(std::abs(LOVER_ACCEPT - (2.0 / 3.0)) < 1e-12);
  const PersonaTraits all_love = with(Love, Love, Love);
  const PersonaTraits all_dislike = with(Dislike, Dislike, Dislike);
  for (const UserAction& a : {
           act<UserAction::Kiss>(),
           act<UserAction::Challenge>(),
           act<UserAction::JogTogether>(),
           UserAction::sex_together(),
           act(UserAction::Give{.item = GivenItem::Food, .name = std::nullopt, .quantity = 1}),
       }) {
    const Event e = action_msg(a);
    for (const PersonaTraits* p : {&all_love, &all_dislike}) {
      for (const double roll : {0.0, 0.99}) {
        REQUIRE(taste_roll(e, *p, roll) == std::nullopt);
      }
    }
  }
}

// Spec 2026-12-07-sex-together-protection-design.md §6: `risky` and `is_virgin` fold into one
// taste, read only without protection.
TEST_CASE("pde::the_taste_roll_on_sex_without_protection") {
  using enum Taste;
  const std::optional<ActionResponse> yes = ActionResponse::Accept;
  const std::optional<ActionResponse> no = ActionResponse::Refuse;
  const auto unprotected = [](bool ignore_orientation) {
    return act(UserAction::SexTogether{
        .name = std::nullopt,
        .active = std::nullopt,
        .remain_clothing = RemainClothing(),
        .ignore_orientation = ignore_orientation,
        .protection = false,
    });
  };
  const auto persona = [](Taste risky, bool is_virgin) {
    return PersonaTraits{.is_virgin = is_virgin, .risky = risky};
  };
  struct Row {
    Taste risky;
    bool is_virgin;
    Taste read;
  };
  const std::array<Row, 6> rows{
      Row{.risky = Love, .is_virgin = false, .read = Love},
      Row{.risky = Love, .is_virgin = true, .read = Neutral},
      Row{.risky = Neutral, .is_virgin = false, .read = Neutral},
      Row{.risky = Neutral, .is_virgin = true, .read = Dislike},
      Row{.risky = Dislike, .is_virgin = false, .read = Dislike},
      Row{.risky = Dislike, .is_virgin = true, .read = Dislike},
  };
  for (const Row& row : rows) {
    const PersonaTraits p = persona(row.risky, row.is_virgin);
    for (const bool ignore : {false, true}) {
      const Event e = action_msg(unprotected(ignore));
      const auto at = [&e, &p](double roll) { return taste_roll(e, p, roll); };
      switch (row.read) {
      case Love:
        REQUIRE(at(0.0) == yes);
        REQUIRE(at(LOVER_ACCEPT - 1e-9) == yes);
        REQUIRE(at(LOVER_ACCEPT) == std::nullopt);
        REQUIRE(at(0.99) == std::nullopt);
        break;
      case Neutral:
        for (const double roll : {0.0, 0.5, 0.99}) {
          REQUIRE(at(roll) == std::nullopt);
        }
        break;
      case Dislike:
        REQUIRE(at(0.0) == std::nullopt);
        REQUIRE(at(UNUSED_SUBSTANCE_ACCEPT - 1e-9) == std::nullopt);
        REQUIRE(at(UNUSED_SUBSTANCE_ACCEPT) == no);
        REQUIRE(at(0.99) == no);
        break;
      }
    }
    // With protection no key is read.
    const UserAction named = act(UserAction::SexTogether{
        .name = "姿势甲",
        .active = std::nullopt,
        .remain_clothing = RemainClothing(),
        .ignore_orientation = false,
        .protection = true,
    });
    for (const UserAction& a : {UserAction::sex_together(), named}) {
      const Event e = action_msg(a);
      for (const double roll : {0.0, 0.99}) {
        REQUIRE(taste_roll(e, p, roll) == std::nullopt);
      }
    }
  }
  // The other two taste keys do not bear on it.
  const PersonaTraits others{.dance = Dislike, .naturism = Dislike};
  const Event e = action_msg(unprotected(false));
  for (const double roll : {0.0, 0.99}) {
    REQUIRE(taste_roll(e, others, roll) == std::nullopt);
  }
}

// Spec 2026-12-05-fkk-and-thrill-moves-design.md §4: the five actions moved to the thrill group
// read the card's `risky` key.
TEST_CASE("pde::the_taste_roll_reads_risky_for_the_moved_actions") {
  const PersonaTraits dislikes{.risky = Taste::Dislike};
  const PersonaTraits loves{.risky = Taste::Love};
  for (const UserAction& a : {
           act<UserAction::ToiletTogether>(),
           act<UserAction::SmokeWeedTogether>(),
           act<UserAction::ScubaDiveTogether>(),
           act<UserAction::SurfTogether>(),
           act<UserAction::WindsurfTogether>(),
           act<UserAction::SkiTogether>(),
       }) {
    const Event e = action_msg(a);
    REQUIRE(taste_roll(e, dislikes, 0.9) == std::optional<ActionResponse>{ActionResponse::Refuse});
    REQUIRE(taste_roll(e, loves, 0.1) == std::optional<ActionResponse>{ActionResponse::Accept});
  }
}

// Spec 2026-11-28-ask-strip-design.md §4: refused before the judge exactly when `strip` is.
TEST_CASE("pde::ask_strip_needs_a_compatible_pair_as_strip_does") {
  for (const AffinityScope scope : {AffinityScope(), AffinityScope::full()}) {
    const auto event = [scope](UserAction a) {
      Event e = action_msg(std::move(a));
      message_of(e).affinity_scope = scope;
      return e;
    };
    REQUIRE(romance_ruled_out(event(act<UserAction::AskStrip>()), 0.0) ==
            romance_ruled_out(event(act<UserAction::Strip>()), 0.0));
  }
  Event incompatible = action_msg(act<UserAction::AskStrip>());
  message_of(incompatible).affinity_scope = AffinityScope();
  REQUIRE(romance_ruled_out(incompatible, 0.0) == !romance_compatible(AffinityScope()));
  // No taste key reads it.
  const PersonaTraits lover{.dance = Taste::Love, .naturism = Taste::Love, .risky = Taste::Love};
  REQUIRE(taste_roll(action_msg(act<UserAction::AskStrip>()), lover, 0.0) == std::nullopt);
}

// Spec 2026-12-01-ask-wear-design.md §5: an `ask_wear` reads the taste key of its style's group,
// and no other.
TEST_CASE("pde::ask_wear_reads_its_groups_taste_key") {
  const auto ask = [](std::optional<WearStyle> style) {
    return act(UserAction::AskWear{.style = style, .name = std::nullopt});
  };
  const std::array<WearStyle, 3> keyed{WearStyle::Underwear, WearStyle::Towel, WearStyle::Topless};
  const std::array<std::optional<WearStyle>, 5> unkeyed{
      WearStyle::Lingerie, WearStyle::SexyPajamas, WearStyle::Maid, WearStyle::Jersey, std::nullopt,
  };
  const PersonaTraits lover{.dance = Taste::Love, .naturism = Taste::Love, .risky = Taste::Love};
  const PersonaTraits hater{
      .dance = Taste::Dislike,
      .naturism = Taste::Dislike,
      .risky = Taste::Dislike,
  };
  for (const WearStyle s : keyed) {
    REQUIRE(taste_roll(action_msg(ask(s)), lover, 0.0) ==
            std::optional<ActionResponse>{ActionResponse::Accept});
    REQUIRE(taste_roll(action_msg(ask(s)), hater, 0.9) ==
            std::optional<ActionResponse>{ActionResponse::Refuse});
  }
  for (const std::optional<WearStyle> style : unkeyed) {
    REQUIRE(taste_roll(action_msg(ask(style)), lover, 0.0) == std::nullopt);
    REQUIRE(taste_roll(action_msg(ask(style)), hater, 0.9) == std::nullopt);
  }
}

// Spec 2026-12-01-ask-wear-design.md §5: `lingerie` and `sexy_pajamas` are refused before the judge
// for a pair that is not romance-compatible, with no bypass; no other style is, and a together gate
// does not read them.
TEST_CASE("pde::lingerie_needs_a_compatible_pair") {
  const auto event = [](std::optional<WearStyle> style, AffinityScope scope) {
    Event e = action_msg(act(UserAction::AskWear{.style = style, .name = std::nullopt}));
    message_of(e).affinity_scope = scope;
    return e;
  };
  std::vector<std::optional<WearStyle>> styles(WearStyle_ALL.begin(), WearStyle_ALL.end());
  styles.emplace_back(std::nullopt);
  for (const std::optional<WearStyle> style : styles) {
    REQUIRE(romance_ruled_out(event(style, AffinityScope()), 0.0) ==
            (style == WearStyle::Lingerie || style == WearStyle::SexyPajamas));
    REQUIRE(!romance_ruled_out(event(style, AffinityScope::full()), 0.0));
    REQUIRE(!together_ruled_out(event(style, AffinityScope()), false, 0.0));
  }
}

// Spec 2026-12-05-sauna-ladder-and-ask-wear-fkk-design.md §5: at chemistry tier 5 the passion gate
// is open to a pair that is not romance-compatible, for each of its five actions; just below it the
// gate is shut; a machine's toilet is ruled out at any chemistry.
TEST_CASE("pde::the_passion_gate_opens_at_chemistry_tier_five") {
  const double tier5 = tier_floor(5);
  const auto wear = [](WearStyle style) {
    return act(UserAction::AskWear{.style = style, .name = std::nullopt});
  };
  for (const UserAction& a : {
           act<UserAction::Strip>(),
           act<UserAction::AskStrip>(),
           act<UserAction::FrenchKiss>(),
           wear(WearStyle::Lingerie),
           wear(WearStyle::SexyPajamas),
       }) {
    const Event e = action_msg(a);
    REQUIRE(romance_ruled_out(e, tier5 - 1e-9));
    REQUIRE(!romance_ruled_out(e, tier5));
    REQUIRE(!romance_ruled_out(e, 1.0));
  }
  const Event sex = action_msg(UserAction::sex_together());
  REQUIRE(together_ruled_out(sex, false, tier5 - 1e-9));
  REQUIRE(!together_ruled_out(sex, false, tier5));
  const Event toilet = action_msg(act<UserAction::ToiletTogether>());
  REQUIRE(together_ruled_out(toilet, true, 1.0));
}

// Spec 2026-12-08-card-v1-6-cooking-treats-and-meal-invitations-design.md §3.1: each of the five is
// asked and refused as the action it mirrors, in either world, and a refusal drops chemistry.
TEST_CASE("pde::the_five_together_actions_of_card_v1_6_mirror_their_models") {
  const auto risky = [](Taste t) { return PersonaTraits{.risky = t}; };
  struct Pair {
    UserAction action;
    UserAction model;
  };
  const std::vector<Pair> pairs{
      {.action = act<UserAction::TreatMeal>(), .model = act<UserAction::DrinkTogether>()},
      {.action = act<UserAction::TreatMilkTea>(), .model = act<UserAction::DrinkTogether>()},
      {.action = act<UserAction::AskTreatMeal>(), .model = act<UserAction::DrinkTogether>()},
      {.action = act<UserAction::AskTreatMilkTea>(), .model = act<UserAction::DrinkTogether>()},
      {.action = act<UserAction::CookTogether>(), .model = act<UserAction::HotpotTogether>()},
  };
  const std::array<AffinityLine, 1> chemistry{AffinityLine::Chemistry};
  for (const Pair& pair : pairs) {
    const UserAction& action = pair.action;
    const UserAction& model = pair.model;
    REQUIRE(together_kind(action).has_value());
    REQUIRE(group(action) == group(model));
    REQUIRE(same_lines(refusal_lines(action), refusal_lines(model)));
    REQUIRE(same_lines(refusal_lines(action), chemistry));
    REQUIRE(speaks_emotionally(action) == speaks_emotionally(model));
    REQUIRE(!is_passion(action));
    REQUIRE(fkk_undress(action, true, true) == std::optional<Undress>{Undress::Naked});
    for (const Taste taste : {Taste::Love, Taste::Dislike}) {
      for (const double roll : {0.0, 0.9}) {
        REQUIRE(taste_roll(action_msg(action), risky(taste), roll) ==
                taste_roll(action_msg(model), risky(taste), roll));
      }
    }
    for (const Setting setting : {Setting::Modern, Setting::Fantasy}) {
      REQUIRE(!world_ruled_out(action_msg(action), setting));
    }
  }
}

// Spec 2026-12-08-card-v1-6 §3.1: a treat is rolled as a give of what she takes. A meal on
// `gluttony` and `diet`, a milk tea on `milk_tea` alone: a diet lets every drink pass.
TEST_CASE("pde::treats_roll_as_gives_of_what_she_takes") {
  const std::array<UserAction, 2> meals{
      act<UserAction::TreatMeal>(),
      act<UserAction::AskTreatMeal>(),
  };
  const std::array<UserAction, 2> teas{
      act<UserAction::TreatMilkTea>(),
      act<UserAction::AskTreatMilkTea>(),
  };
  const PersonaTraits no_gluttony = with_habits(Habits{.gluttony = false});
  const PersonaTraits dieting = with_habits(Habits{.diet = true});
  const PersonaTraits no_milk_tea = with_habits(Habits{.milk_tea = false});
  for (const UserAction& a : meals) {
    const Event m = action_msg(a);
    REQUIRE(refuses_give(m, no_gluttony, 0.5));
    REQUIRE(refuses_give(m, dieting, 0.5));
    REQUIRE(!refuses_give(m, no_gluttony, 0.0));
    REQUIRE(!refuses_give(m, no_milk_tea, 0.99));
  }
  for (const UserAction& a : teas) {
    const Event m = action_msg(a);
    REQUIRE(refuses_give(m, no_milk_tea, 0.5));
    REQUIRE(!refuses_give(m, no_milk_tea, 0.0));
    REQUIRE(!refuses_give(m, dieting, 0.99));
    REQUIRE(!refuses_give(m, no_gluttony, 0.99));
  }
  for (const std::array<UserAction, 2>* group_of : {&meals, &teas}) {
    for (const UserAction& a : *group_of) {
      const Event m = action_msg(a);
      REQUIRE(!refuses_give(m, with_habits(Habits()), 0.99));
    }
  }
}

// Spec 2026-12-08-card-v1-6 §3.2: a persona who loves money pays reluctantly, by the habit roll and
// in one roll, and takes a treat as anyone does.
TEST_CASE("pde::she_loves_money_and_pays_reluctantly") {
  const PersonaTraits greedy{.loves_money = true};
  for (const UserAction& a :
       {act<UserAction::AskTreatMeal>(), act<UserAction::AskTreatMilkTea>()}) {
    const Event m = action_msg(a);
    REQUIRE(refuses_give(m, greedy, 0.5));
    REQUIRE(!refuses_give(m, greedy, 0.0));
    REQUIRE(!refuses_give(m, PersonaTraits(), 0.99));
    REQUIRE(taste_roll(m, greedy, 0.0) == std::nullopt);
    REQUIRE(taste_roll(m, greedy, 0.9) == std::nullopt);
  }
  for (const UserAction& a : {act<UserAction::TreatMeal>(), act<UserAction::TreatMilkTea>()}) {
    const Event m = action_msg(a);
    REQUIRE(!refuses_give(m, greedy, 0.99));
    REQUIRE(taste_roll(m, greedy, 0.0) == std::nullopt);
  }
  const PersonaTraits greedy_and_full{
      .habits = Habits{.gluttony = false},
      .loves_money = true,
  };
  const Event ask = action_msg(act<UserAction::AskTreatMeal>());
  REQUIRE(refuses_give(ask, greedy_and_full, 0.5));
  REQUIRE(!refuses_give(ask, greedy_and_full, 0.0));
}

// Spec 2026-12-08-card-v1-6 §3.3: cooking together is rolled on `cooking` and `diet`, never on
// `gluttony` or a fear.
TEST_CASE("pde::cook_together_rolls_on_cooking_and_diet") {
  const Event cook = action_msg(act<UserAction::CookTogether>());
  for (const Habits& h : {Habits{.cooking = false}, Habits{.cooking = true, .diet = true}}) {
    REQUIRE(refuses_give(cook, with_habits(h), 0.5));
    REQUIRE(!refuses_give(cook, with_habits(h), 0.0));
  }
  const PersonaTraits no_gluttony = with_habits(Habits{.gluttony = false});
  REQUIRE(!refuses_give(cook, no_gluttony, 0.99));
  const PersonaTraits afraid{.fear_heat = true};
  REQUIRE(!refuses_give(cook, afraid, 0.99));
}

// Spec 2026-12-06-together-actions-dances-items-habits-and-lucky-color-design.md §2: each of the
// seven is asked and refused as the action it mirrors; the disco, the house and the train are out
// of a `fantasy` world; the three thrill ones are read by `risky`.
TEST_CASE("pde::the_seven_together_actions_of_v2_10_2_mirror_their_models") {
  const auto risky = [](Taste t) { return PersonaTraits{.risky = t}; };
  struct Pair {
    UserAction action;
    UserAction model;
  };
  const std::vector<Pair> pairs{
      {.action = act<UserAction::DiscoTogether>(), .model = act<UserAction::AdventureTogether>()},
      {.action = act<UserAction::RockClimbTogether>(), .model = act<UserAction::SkiTogether>()},
      {
          .action = act<UserAction::MushroomTogether>(),
          .model = act<UserAction::AdventureTogether>(),
      },
      {.action = act<UserAction::SunbatheTogether>(), .model = act<UserAction::SwimTogether>()},
      {.action = act<UserAction::ViewHouseTogether>(), .model = act<UserAction::WalkTogether>()},
      {.action = act<UserAction::HotpotTogether>(), .model = act<UserAction::DrinkTogether>()},
      {
          .action = act<UserAction::HighSpeedRailTogether>(),
          .model = act<UserAction::WalkTogether>(),
      },
  };
  for (const Pair& pair : pairs) {
    const UserAction& action = pair.action;
    const UserAction& model = pair.model;
    REQUIRE(together_kind(action).has_value());
    REQUIRE(group(action) == group(model));
    REQUIRE(same_lines(refusal_lines(action), refusal_lines(model)));
    REQUIRE(speaks_emotionally(action) == speaks_emotionally(model));
    REQUIRE(!is_passion(action));
    REQUIRE(fkk_undress(action, true, true) == std::optional<Undress>{Undress::Naked});
    for (const Taste taste : {Taste::Love, Taste::Dislike}) {
      REQUIRE(taste_roll(action_msg(action), risky(taste), 0.0) ==
              taste_roll(action_msg(model), risky(taste), 0.0));
      REQUIRE(taste_roll(action_msg(action), risky(taste), 0.9) ==
              taste_roll(action_msg(model), risky(taste), 0.9));
    }
    const bool modern_only =
        std::holds_alternative<UserAction::DiscoTogether>(action.value) ||
        std::holds_alternative<UserAction::ViewHouseTogether>(action.value) ||
        std::holds_alternative<UserAction::HighSpeedRailTogether>(action.value);
    REQUIRE(world_ruled_out(action_msg(action), Setting::Fantasy) == modern_only);
    REQUIRE(!world_ruled_out(action_msg(action), Setting::Modern));
  }
  const std::array<AffinityLine, 1> bond{AffinityLine::Bond};
  const std::array<AffinityLine, 1> chemistry{AffinityLine::Chemistry};
  REQUIRE(same_lines(refusal_lines(act<UserAction::MushroomTogether>()), bond));
  REQUIRE(same_lines(refusal_lines(act<UserAction::HighSpeedRailTogether>()), chemistry));
  REQUIRE(consumed(act<UserAction::MushroomTogether>()) == std::nullopt);
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §5: `fighting`
// reads a fight and a spar ahead of `risky` when it is `love` or `dislike`; an adventure and a hunt
// read `risky` whatever it says.
TEST_CASE("pde::fighting_reads_fights_ahead_of_risky") {
  const std::array<Taste, 3> tastes{Taste::Love, Taste::Neutral, Taste::Dislike};
  for (const Taste fighting : tastes) {
    for (const Taste risky : tastes) {
      const PersonaTraits p{.risky = risky, .fighting = fighting};
      const Taste want = fighting == Taste::Neutral ? risky : fighting;
      for (const UserAction& a :
           {act<UserAction::FightTogether>(), act<UserAction::SparTogether>()}) {
        REQUIRE(taste_of(a, p) == std::optional<Taste>{want});
      }
      for (const UserAction& a :
           {act<UserAction::AdventureTogether>(), act<UserAction::HuntTogether>()}) {
        REQUIRE(taste_of(a, p) == std::optional<Taste>{risky});
      }
      REQUIRE(taste_of(act<UserAction::QuarrelTogether>(), p) == std::nullopt);
    }
  }
  const PersonaTraits lover{.fighting = Taste::Love};
  const Event spar = action_msg(act<UserAction::SparTogether>());
  REQUIRE(taste_roll(spar, lover, 0.0) == std::optional<ActionResponse>{ActionResponse::Accept});
  REQUIRE(taste_roll(spar, lover, 0.99) == std::nullopt);
}

// Spec 2026-12-13-five-accessories-shoes-six-card-keys-two-worlds-windsurf-five-life-events-served-
// model-and-card-v1-7-3-design.md §6.1, §6.2: `sea_activities` reads the three clothed sea actions
// ahead of `risky`, `water` reads a swim, and the naked ones keep `naturism`.
TEST_CASE("pde::the_sea_and_the_water_read_their_actions") {
  using enum Taste;
  const std::array<UserAction, 3> sea{
      act<UserAction::SurfTogether>(),
      act<UserAction::WindsurfTogether>(),
      act<UserAction::ScubaDiveTogether>(),
  };
  for (const UserAction& a : sea) {
    for (const Taste risky : {Love, Neutral, Dislike}) {
      for (const Taste sea_activities : {Love, Dislike}) {
        const PersonaTraits p{.risky = risky, .sea_activities = sea_activities};
        REQUIRE(taste_of(a, p) == std::optional<Taste>{sea_activities});
      }
      const PersonaTraits p{.risky = risky, .water = Love};
      REQUIRE(taste_of(a, p) == std::optional<Taste>{risky});
    }
  }
  for (const Taste water : {Love, Neutral, Dislike}) {
    const PersonaTraits p{.risky = Dislike, .sea_activities = Dislike, .water = water};
    const std::optional<Taste> want = water != Neutral ? std::optional<Taste>{water} : std::nullopt;
    REQUIRE(taste_of(act<UserAction::SwimTogether>(), p) == want);
    // The thrill actions that are not at sea keep `risky`.
    REQUIRE(taste_of(act<UserAction::SkiTogether>(), p) == std::optional<Taste>{Dislike});
  }
  // The naked ones are naturism's.
  const PersonaTraits naked{.naturism = Love, .sea_activities = Dislike, .water = Dislike};
  for (const UserAction& a : {
           act<UserAction::SurfNakedTogether>(),
           act<UserAction::FreeDiveTogether>(),
           act<UserAction::SkinnyDipTogether>(),
       }) {
    REQUIRE(taste_of(a, naked) == std::optional<Taste>{Love});
  }
  // The rolls: a lover accepts, a hater refuses.
  const PersonaTraits lover{.risky = Dislike, .sea_activities = Love, .water = Love};
  const PersonaTraits hater{.risky = Love, .sea_activities = Dislike, .water = Dislike};
  std::vector<UserAction> rolled(sea.begin(), sea.end());
  rolled.push_back(act<UserAction::SwimTogether>());
  for (const UserAction& a : rolled) {
    const Event e = action_msg(a);
    REQUIRE(taste_roll(e, lover, 0.0) == std::optional<ActionResponse>{ActionResponse::Accept});
    REQUIRE(taste_roll(e, hater, 0.99) == std::optional<ActionResponse>{ActionResponse::Refuse});
  }
}

// §6.3: `jewelry` reads a give of jewellery ahead of `loves_money`, and a necklace or earrings she
// is asked to wear; nothing else.
TEST_CASE("pde::jewelry_reads_jewellery_given_and_worn") {
  using enum Taste;
  const auto give = [](GivenItem item) {
    return act(UserAction::Give{.item = item, .name = std::nullopt, .quantity = 1});
  };
  const std::array<GivenItem, 3> jewels{GivenItem::Jewelry, GivenItem::Necklace, GivenItem::Gem};
  for (const bool loves_money : {false, true}) {
    for (const Taste jewelry : {Love, Neutral, Dislike}) {
      const PersonaTraits p{.loves_money = loves_money, .jewelry = jewelry};
      const std::optional<Taste> fallback = loves_money ? std::optional<Taste>{Love} : std::nullopt;
      for (const GivenItem item : jewels) {
        const std::optional<Taste> want =
            jewelry == Neutral ? fallback : std::optional<Taste>{jewelry};
        REQUIRE(taste_of(give(item), p) == want);
      }
      // Any other valuable is `loves_money`'s, and food is no one's.
      for (const GivenItem item : {GivenItem::Watch, GivenItem::Shoes, GivenItem::Handbag}) {
        REQUIRE(taste_of(give(item), p) == fallback);
      }
      REQUIRE(taste_of(give(GivenItem::Food), p) == std::nullopt);
      for (const Accessory accessory : Accessory_ALL) {
        const bool worn = accessory == Accessory::Necklace || accessory == Accessory::Earrings;
        const std::optional<Taste> want =
            worn && jewelry != Neutral ? std::optional<Taste>{jewelry} : std::nullopt;
        const UserAction a = act(UserAction::AskWearAccessory{.accessory = accessory});
        REQUIRE(taste_of(a, p) == want);
      }
    }
  }
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §5: `camping`
// reads `camp_together` alone.
TEST_CASE("pde::camping_reads_camp_together") {
  for (const Taste camping : {Taste::Love, Taste::Neutral, Taste::Dislike}) {
    const PersonaTraits p{.camping = camping};
    REQUIRE(taste_of(act<UserAction::CampTogether>(), p) == std::optional<Taste>{camping});
    REQUIRE(taste_of(act<UserAction::HikeTogether>(), p) == std::nullopt);
  }
  const Event camp = action_msg(act<UserAction::CampTogether>());
  for (const double roll : {0.0, 0.5, 0.99}) {
    REQUIRE(taste_roll(camp, PersonaTraits(), roll) == std::nullopt);
  }
  const PersonaTraits hater{.camping = Taste::Dislike};
  REQUIRE(taste_roll(camp, hater, 0.99) == std::optional<ActionResponse>{ActionResponse::Refuse});
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §4.3: a world
// without `car_buying_together` refuses `buy_car_together` before the judge; the other five fit
// every world. `drowned_world` and `last_train` lack it too (spec 2026-12-10-break-up-chemistry-ex-
// relations-seven-actions-and-card-v1-6-2-worlds-design.md §6.1).
TEST_CASE("pde::buy_car_follows_the_world_classes") {
  const Event buy = action_msg(act<UserAction::BuyCarTogether>());
  for (const Setting s : Setting_ALL) {
    const bool lacks = class_(s) == WorldClass::Fantasy || s == Setting::CommunistUtopia ||
                       s == Setting::DrownedWorld || s == Setting::LastTrain;
    REQUIRE(world_ruled_out(buy, s) == lacks);
  }
  for (const Setting s : {
           Setting::IndustrialRevolution,
           Setting::Wasteland,
           Setting::Modern,
           Setting::Cyberpunk,
           Setting::Space,
           Setting::Dream,
       }) {
    REQUIRE(!world_ruled_out(buy, s));
  }
  for (const UserAction& a : {
           act<UserAction::SparTogether>(),
           act<UserAction::QuarrelTogether>(),
           act<UserAction::CampTogether>(),
           act<UserAction::BbqTogether>(),
           act<UserAction::HuntTogether>(),
       }) {
    for (const Setting s : Setting_ALL) {
      REQUIRE(!world_ruled_out(action_msg(a), s));
    }
  }
}

// Spec 2026-12-09-world-classes-six-together-actions-leaf-makeup-thunder-design.md §4.2: a
// barbecue is rolled as a meal is, on `gluttony` and `diet`; `fear_heat` does not read it.
TEST_CASE("pde::a_barbecue_rolls_as_a_meal") {
  struct Row {
    Habits habits;
    bool refused;
  };
  const std::array<Row, 3> rows{
      Row{.habits = Habits{.gluttony = false}, .refused = true},
      Row{.habits = Habits{.diet = true}, .refused = true},
      Row{.habits = Habits(), .refused = false},
  };
  const Event bbq = action_msg(act<UserAction::BbqTogether>());
  const Event meal = action_msg(act<UserAction::TreatMeal>());
  for (const Row& row : rows) {
    const PersonaTraits p = with_habits(row.habits);
    REQUIRE(refuses_give(bbq, p, 0.99) == row.refused);
    REQUIRE(refuses_give(bbq, p, 0.99) == refuses_give(meal, p, 0.99));
  }
  const PersonaTraits hot{.fear_heat = true};
  REQUIRE(!refuses_give(bbq, hot, 0.99));
}

// Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §4: seafood is rolled as a barbecue is, on `gluttony` and `diet`.
TEST_CASE("pde::seafood_rolls_as_a_barbecue") {
  struct Row {
    Habits habits;
    bool refused;
  };
  const std::array<Row, 3> rows{
      Row{.habits = Habits{.gluttony = false}, .refused = true},
      Row{.habits = Habits{.diet = true}, .refused = true},
      Row{.habits = Habits(), .refused = false},
  };
  const Event seafood = action_msg(act<UserAction::SeafoodTogether>());
  const Event bbq = action_msg(act<UserAction::BbqTogether>());
  for (const Row& row : rows) {
    const PersonaTraits p = with_habits(row.habits);
    REQUIRE(refuses_give(seafood, p, 0.99) == row.refused);
    REQUIRE(!refuses_give(seafood, p, 0.0));
    REQUIRE(refuses_give(seafood, p, 0.99) == refuses_give(bbq, p, 0.99));
  }
  const PersonaTraits hot{.fear_heat = true};
  REQUIRE(!refuses_give(seafood, hot, 0.99));
}

// Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §4: farming and catching fish read no taste key; catching fish naked reads `naturism` as a naked
// hike does; none of the four is world-bound, in water, or gated on romance.
TEST_CASE("pde::the_four_together_actions_read_what_their_mirrors_read") {
  const auto all = [](Taste t) {
    return PersonaTraits{
        .dance = t,
        .naturism = t,
        .risky = t,
        .bet = t,
        .fighting = t,
        .camping = t,
    };
  };
  for (const UserAction& a : {
           act<UserAction::FarmTogether>(),
           act<UserAction::CatchFishTogether>(),
           act<UserAction::SeafoodTogether>(),
       }) {
    for (const Taste t : {Taste::Love, Taste::Dislike}) {
      REQUIRE(taste_of(a, all(t)) == std::nullopt);
    }
  }
  for (const Taste t : {Taste::Love, Taste::Neutral, Taste::Dislike}) {
    const PersonaTraits p{.naturism = t};
    REQUIRE(taste_of(act<UserAction::CatchFishNakedTogether>(), p) == std::optional<Taste>{t});
    REQUIRE(taste_of(act<UserAction::CatchFishNakedTogether>(), p) ==
            taste_of(act<UserAction::HikeNakedTogether>(), p));
  }
  // In the world without clothes it rolls nothing, and in the battle maidens' world a neutral key
  // reads `love`, as for a naked hike.
  for (const Setting s : {Setting::Unclothed, Setting::BattleMaidens}) {
    const PersonaTraits p{.setting = Worlds(s)};
    REQUIRE(taste_of(act<UserAction::CatchFishNakedTogether>(), p) ==
            taste_of(act<UserAction::HikeNakedTogether>(), p));
  }
  for (const UserAction& a : {
           act<UserAction::FarmTogether>(),
           act<UserAction::CatchFishTogether>(),
           act<UserAction::CatchFishNakedTogether>(),
           act<UserAction::SeafoodTogether>(),
       }) {
    const Event e = action_msg(a);
    for (const Setting s : Setting_ALL) {
      REQUIRE(!world_ruled_out(e, s));
    }
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(!period_refuses(e, true, roll));
    }
    REQUIRE(!together_ruled_out(e, true, 0.0));
    REQUIRE(!romance_ruled_out(e, 0.0));
  }
}

// Spec 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md
// §5: the two games read `bet` when it is `love` or `dislike` and nothing otherwise, never `risky`;
// the cooking challenge reads no key.
TEST_CASE("pde::the_two_games_read_bet_alone_and_the_cooking_challenge_reads_nothing") {
  using enum Taste;
  for (const UserAction& a : {act<UserAction::PlayMahjong>(), act<UserAction::PlayPoker>()}) {
    const Event e = action_msg(a);
    const PersonaTraits lover{.risky = Dislike, .bet = Love};
    REQUIRE(taste_roll(e, lover, 0.0) == std::optional<ActionResponse>{ActionResponse::Accept});
    REQUIRE(taste_roll(e, lover, LOVER_ACCEPT - 1e-9) ==
            std::optional<ActionResponse>{ActionResponse::Accept});
    REQUIRE(taste_roll(e, lover, LOVER_ACCEPT) == std::nullopt);
    const PersonaTraits hater{.risky = Love, .bet = Dislike};
    REQUIRE(taste_roll(e, hater, UNUSED_SUBSTANCE_ACCEPT) ==
            std::optional<ActionResponse>{ActionResponse::Refuse});
    REQUIRE(taste_roll(e, hater, UNUSED_SUBSTANCE_ACCEPT - 1e-9) == std::nullopt);
    // A neutral or absent `bet` rolls nothing, whatever `risky` says.
    for (const Taste risky : {Love, Neutral, Dislike}) {
      const PersonaTraits p{.risky = risky};
      REQUIRE(taste_of(a, p) == std::nullopt);
      for (const double roll : {0.0, 0.99}) {
        REQUIRE(taste_roll(e, p, roll) == std::nullopt);
      }
    }
  }
  const Event cook_off = action_msg(act<UserAction::ChallengeCooking>());
  for (const Taste t : {Love, Dislike}) {
    const PersonaTraits p{
        .dance = t,
        .naturism = t,
        .risky = t,
        .bet = t,
        .fighting = t,
        .camping = t,
    };
    REQUIRE(taste_of(act<UserAction::ChallengeCooking>(), p) == std::nullopt);
    for (const double roll : {0.0, 0.99}) {
      REQUIRE(taste_roll(cook_off, p, roll) == std::nullopt);
    }
  }
  // Not a meal: the habit roll does not read it, nor the two games.
  const PersonaTraits no_cooking = with_habits(Habits{
      .gluttony = false,
      .cooking = false,
      .diet = true,
  });
  for (const UserAction& a : {
           act<UserAction::ChallengeCooking>(),
           act<UserAction::PlayMahjong>(),
           act<UserAction::PlayPoker>(),
       }) {
    const Event e = action_msg(a);
    REQUIRE(!refuses_give(e, no_cooking, 0.99));
    for (const Setting s : Setting_ALL) {
      REQUIRE(!world_ruled_out(e, s));
    }
    REQUIRE(!romance_ruled_out(e, 0.0));
  }
}

// Spec 2026-12-06 §2.2: a hot pot is a dish she takes, but the habit roll reads it on `hotpot` and
// `diet`, never on `gluttony`.
TEST_CASE("pde::a_hotpot_rolls_on_hotpot_and_diet") {
  const Event hotpot = action_msg(act<UserAction::HotpotTogether>());
  REQUIRE(consumed(act<UserAction::HotpotTogether>()) ==
          std::optional{std::pair{GivenItem::Cuisine, std::uint8_t{1}}});
  const auto with = [&hotpot](const Habits& h) {
    return refuses_give(hotpot, with_habits(h), 0.99);
  };
  REQUIRE(with(Habits{.hotpot = false}));
  REQUIRE(with(Habits{.hotpot = true, .diet = true}));
  REQUIRE(!with(Habits{.gluttony = false}));
  REQUIRE(!with(Habits{.hotpot = true}));
  REQUIRE(!with(Habits()));
  REQUIRE(!refuses_give(hotpot, with_habits(Habits{.hotpot = false}), 0.1));
  // A give of a dish still reads `gluttony`, not `hotpot`.
  const Event dish = action_msg(act(UserAction::Give{
      .item = GivenItem::Cuisine,
      .name = std::nullopt,
      .quantity = 1,
  }));
  REQUIRE(!refuses_give(dish, with_habits(Habits{.hotpot = false}), 0.99));
  REQUIRE(refuses_give(dish, with_habits(Habits{.gluttony = false}), 0.99));
}

// Spec 2026-12-08-card-v1-5-persona-keys-weather-rides-and-coat-design.md §2.2: a `bet` reads `bet`
// when it is `love` or `dislike`, `risky` otherwise.
TEST_CASE("pde::bet_reads_bet_before_risky") {
  using enum Taste;
  const std::optional<ActionResponse> yes = ActionResponse::Accept;
  const std::optional<ActionResponse> no = ActionResponse::Refuse;
  const Event e = action_msg(act<UserAction::Bet>());
  PersonaTraits p{.risky = Dislike, .bet = Love};
  REQUIRE(taste_roll(e, p, 0.1) == yes);
  REQUIRE(taste_roll(e, p, 0.9) == std::nullopt);
  p = PersonaTraits{.risky = Dislike, .bet = Neutral};
  REQUIRE(taste_roll(e, p, 0.9) == no);
  p = PersonaTraits{.risky = Love, .bet = Dislike};
  REQUIRE(taste_roll(e, p, 0.9) == no);
  REQUIRE(taste_roll(e, p, 0.1) == std::nullopt);
}

// Spec 2026-12-08 §2.3: `loves_money` takes a tip and a valuable, not a consumable.
TEST_CASE("pde::loves_money_takes_a_tip_and_a_valuable") {
  const auto give = [](GivenItem item) {
    return action_msg(act(UserAction::Give{.item = item, .name = std::nullopt, .quantity = 1}));
  };
  const Event tip = action_msg(act(UserAction::Tip{.amount_usd = 5.0}));
  const Event car = give(GivenItem::Car);
  const Event knife = give(GivenItem::Knife);
  const Event gun = give(GivenItem::Gun);
  // An instrument and the three albums are valuables too (spec
  // 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-life-
  // events-design.md §6).
  const Event instrument = give(GivenItem::Instrument);
  const Event cassette = give(GivenItem::Cassette);
  const Event cd = give(GivenItem::Cd);
  const Event vinyl = give(GivenItem::Vinyl);
  const Event milk_tea = give(GivenItem::MilkTea);
  const PersonaTraits greedy{.loves_money = true};
  for (const Event* e : {&tip, &car, &knife, &gun, &instrument, &cassette, &cd, &vinyl}) {
    REQUIRE(taste_roll(*e, greedy, 0.0) == std::optional<ActionResponse>{ActionResponse::Accept});
    REQUIRE(taste_roll(*e, greedy, LOVER_ACCEPT - 1e-9) ==
            std::optional<ActionResponse>{ActionResponse::Accept});
    REQUIRE(taste_roll(*e, greedy, LOVER_ACCEPT) == std::nullopt);
    REQUIRE(taste_roll(*e, greedy, 0.99) == std::nullopt);
  }
  for (const double roll : {0.0, 0.5, 0.99}) {
    REQUIRE(taste_roll(milk_tea, greedy, roll) == std::nullopt);
    for (const Event* e : {&tip, &car, &milk_tea, &instrument, &cassette, &cd, &vinyl}) {
      REQUIRE(taste_roll(*e, PersonaTraits(), roll) == std::nullopt);
    }
  }
}

// Spec 2026-12-08 §2.4: a fear makes her refuse its actions two times in three, as a `dislike`
// does.
TEST_CASE("pde::the_fears_refuse_their_actions") {
  using enum Taste;
  const std::optional<ActionResponse> no = ActionResponse::Refuse;
  const PersonaTraits afraid_of_cold{.fear_cold = true};
  const PersonaTraits afraid_of_heat{.fear_heat = true};
  struct Fear {
    std::vector<UserAction> actions;
    const PersonaTraits* afraid;
    const PersonaTraits* other;
  };
  const std::array<Fear, 2> fears{
      Fear{
          .actions = {act<UserAction::SkiTogether>(), act<UserAction::SkiNakedTogether>()},
          .afraid = &afraid_of_cold,
          .other = &afraid_of_heat,
      },
      Fear{
          .actions =
              {
                  act<UserAction::SaunaTogether>(),
                  act<UserAction::HotSpringTogether>(),
                  act<UserAction::HotSpringNakedTogether>(),
                  act<UserAction::SunbatheTogether>(),
              },
          .afraid = &afraid_of_heat,
          .other = &afraid_of_cold,
      },
  };
  for (const Fear& fear : fears) {
    for (const UserAction& a : fear.actions) {
      const Event e = action_msg(a);
      REQUIRE(taste_roll(e, *fear.afraid, UNUSED_SUBSTANCE_ACCEPT - 1e-9) == std::nullopt);
      REQUIRE(taste_roll(e, *fear.afraid, UNUSED_SUBSTANCE_ACCEPT) == no);
      REQUIRE(taste_roll(e, *fear.afraid, 0.0) == std::nullopt);
      // The other fear reads as today: nothing for these, but the taste key a ski or a naturism
      // twin already has.
      const std::optional<ActionResponse> today = taste_roll(e, PersonaTraits(), 0.99);
      REQUIRE(taste_roll(e, *fear.other, 0.99) == today);
      REQUIRE(today == std::nullopt);
    }
  }
  // A taste key already reading the action is lowered one step.
  const Event ski = action_msg(act<UserAction::SkiTogether>());
  const PersonaTraits fears_and_loves_risk{.risky = Love, .fear_cold = true};
  REQUIRE(taste_roll(ski, fears_and_loves_risk, 0.1) == std::nullopt);
  REQUIRE(taste_roll(ski, fears_and_loves_risk, 0.9) == std::nullopt);
  const Event naked_ski = action_msg(act<UserAction::SkiNakedTogether>());
  const PersonaTraits fears_and_dislikes_naturism{.naturism = Dislike, .fear_cold = true};
  REQUIRE(taste_roll(naked_ski, fears_and_dislikes_naturism, 0.9) == no);
  // Without the fear a loved ski still accepts, and a lowered one does not.
  const PersonaTraits loves_risk{.risky = Love};
  REQUIRE(taste_roll(ski, loves_risk, 0.1) ==
          std::optional<ActionResponse>{ActionResponse::Accept});
}

// Spec 2026-12-08 §2.4: a hot pot is rolled once, by the habit roll, whether the reason is
// `hotpot`, `diet` or `fear_heat`.
TEST_CASE("pde::hotpot_rolls_once_for_heat_and_diet") {
  const Event hotpot = action_msg(act<UserAction::HotpotTogether>());
  const PersonaTraits afraid{.fear_heat = true};
  const PersonaTraits afraid_and_dieting{.habits = Habits{.diet = true}, .fear_heat = true};
  for (const PersonaTraits* p : {&afraid, &afraid_and_dieting}) {
    REQUIRE(refuses_give(hotpot, *p, 0.5));
    REQUIRE(!refuses_give(hotpot, *p, 0.0));
    REQUIRE(taste_roll(hotpot, *p, 0.9) == std::nullopt);
    REQUIRE(taste_roll(hotpot, *p, 0.0) == std::nullopt);
  }
  // The cold fear and a persona with neither reason do not roll it.
  for (const PersonaTraits& p : {PersonaTraits{.fear_cold = true}, PersonaTraits()}) {
    REQUIRE(!refuses_give(hotpot, p, 0.99));
  }
  // A fear is no reason to refuse a give of a dish.
  const Event dish = action_msg(act(UserAction::Give{
      .item = GivenItem::Cuisine,
      .name = std::nullopt,
      .quantity = 1,
  }));
  REQUIRE(!refuses_give(dish, afraid, 0.99));
}

// Spec 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-card-and-four-keys-design.md
// §2.2: a together action is ruled out when its event fits none of her worlds, and a world without
// clothes or without toilets among them rules out for them all, in either order.
TEST_CASE("pde::several_worlds_rule_out_what_none_has_and_what_one_forbids") {
  const Event fight = action_msg(act<UserAction::FightTogether>());
  const Event cycle = action_msg(act<UserAction::CycleTogether>());
  const Worlds mixed = worlds_of({Setting::Modern, Setting::Fantasy});
  REQUIRE(world_ruled_out(fight, Setting::Modern));
  REQUIRE(world_ruled_out(cycle, Setting::Fantasy));
  REQUIRE(!world_ruled_out(fight, mixed));
  REQUIRE(!world_ruled_out(cycle, mixed));
  const Worlds old = worlds_of({Setting::Fantasy, Setting::Paleolithic});
  REQUIRE(world_ruled_out(cycle, old));
  REQUIRE(!world_ruled_out(fight, old));
  // A premise brings no list: over `fantasy` it adds no bicycle, and premises with no place among
  // them have `modern`'s.
  const Worlds night = worlds_of({Setting::Fantasy, Setting::EternalNight});
  REQUIRE(!world_ruled_out(cycle, Setting::EternalNight));
  REQUIRE(world_ruled_out(cycle, night));
  REQUIRE(!world_ruled_out(fight, night));
  const Worlds premises = worlds_of({Setting::Artists, Setting::EternalNight});
  REQUIRE(!world_ruled_out(cycle, premises));
  REQUIRE(world_ruled_out(fight, premises));

  const std::array<UserAction, 5> clothing{
      act(UserAction::AskWear{.style = WearStyle::Underwear, .name = std::nullopt}),
      act(UserAction::AskWear{.style = std::nullopt, .name = std::nullopt}),
      act<UserAction::Strip>(),
      act<UserAction::AskStrip>(),
      act(UserAction::Gift{.kind = ItemKind::Clothing, .name = "红色旗袍"}),
  };
  const UserAction toilet = act<UserAction::ToiletTogether>();
  for (const Worlds& bare : {
           worlds_of({Setting::Shang, Setting::Unclothed}),
           worlds_of({Setting::Unclothed, Setting::Shang}),
           worlds_of({Setting::Modern, Setting::BattleMaidens, Setting::Unclothed}),
       }) {
    for (const UserAction& a : clothing) {
      REQUIRE(world_ruled_out(action_msg(a), bare));
    }
    REQUIRE(!world_ruled_out(action_msg(toilet), bare));
    REQUIRE(!world_ruled_out(action_msg(act<UserAction::Kiss>()), bare));
  }
  for (const Worlds& dry : {
           worlds_of({Setting::Modern, Setting::NoToilets}),
           worlds_of({Setting::NoToilets, Setting::Modern}),
       }) {
    REQUIRE(world_ruled_out(action_msg(toilet), dry));
    for (const UserAction& a : clothing) {
      REQUIRE(!world_ruled_out(action_msg(a), dry));
    }
  }
  const Worlds both = worlds_of({Setting::NoToilets, Setting::Unclothed});
  REQUIRE(world_ruled_out(action_msg(toilet), both));
  REQUIRE(world_ruled_out(action_msg(act<UserAction::Strip>()), both));
  const Worlds neither = worlds_of({Setting::Shang, Setting::Modern});
  REQUIRE(!world_ruled_out(action_msg(toilet), neither));
  for (const UserAction& a : clothing) {
    REQUIRE(!world_ruled_out(action_msg(a), neither));
  }
}

// §2.2: a neutral `naturism` reads `love` with `battle_maidens` or `body_cult` among her worlds and
// stays neutral without; with `unclothed` beside them no naturism roll is made.
TEST_CASE("pde::the_naturism_reading_of_several_worlds") {
  const Event dip = action_msg(act<UserAction::SkinnyDipTogether>());
  const auto in_worlds = [](std::span<const Setting> settings, Taste naturism) {
    return PersonaTraits{.setting = Worlds::of(settings), .naturism = naturism};
  };
  const std::optional<ActionResponse> yes = ActionResponse::Accept;
  for (const Setting bare : {Setting::BattleMaidens, Setting::BodyCult}) {
    const std::array<std::array<Setting, 2>, 2> with_modern{
        std::array<Setting, 2>{Setting::Modern, bare},
        std::array<Setting, 2>{bare, Setting::Modern},
    };
    for (const std::array<Setting, 2>& settings : with_modern) {
      PersonaTraits p = in_worlds(settings, Taste::Neutral);
      REQUIRE(taste_roll(dip, p, 0.0) == yes);
      REQUIRE(taste_roll(dip, p, 0.99) == std::nullopt);
      // The card's own word stays.
      p = in_worlds(settings, Taste::Dislike);
      REQUIRE(taste_roll(dip, p, 0.99) == std::optional<ActionResponse>{ActionResponse::Refuse});
    }
    const std::array<std::array<Setting, 2>, 2> with_unclothed{
        std::array<Setting, 2>{Setting::Unclothed, bare},
        std::array<Setting, 2>{bare, Setting::Unclothed},
    };
    for (const std::array<Setting, 2>& settings : with_unclothed) {
      for (const Taste naturism : {Taste::Neutral, Taste::Love, Taste::Dislike}) {
        const PersonaTraits p = in_worlds(settings, naturism);
        for (const double roll : {0.0, 0.99}) {
          REQUIRE(taste_roll(dip, p, roll) == std::nullopt);
        }
      }
    }
  }
  const std::array<Setting, 2> modern_and_fantasy{Setting::Modern, Setting::Fantasy};
  const PersonaTraits plain = in_worlds(modern_and_fantasy, Taste::Neutral);
  for (const double roll : {0.0, 0.99}) {
    REQUIRE(taste_roll(dip, plain, roll) == std::nullopt);
  }
}

// Spec 2026-12-12-worlds-into-premises-eight-premises-card-v1-7-2-and-event-cue-absence-design.md
// §5.4: a `crime_city` card that writes neither key takes a crime and a bet as a lover of both
// does.
TEST_CASE("pde::crime_city_takes_a_crime_and_a_bet_as_love") {
  const Worlds city(Setting::CrimeCity);
  const PersonaTraits p{
      .setting = city,
      .risky = city.risky(Taste::Neutral),
      .loves_stealing = city.loves_stealing(std::nullopt),
  };
  for (const UserAction& a : {act<UserAction::CommitCrimeTogether>(), act<UserAction::Bet>()}) {
    const Event msg = action_msg(a);
    REQUIRE(taste_roll(msg, p, LOVER_ACCEPT - 1e-9) ==
            std::optional<ActionResponse>{ActionResponse::Accept});
  }
}

// Spec 2026-12-10-card-v1-7-composite-worlds-world-system-follows-the-card-and-four-keys-design.md
// §4: `loves_stealing` reads a `commit_crime_together` as `love`, in place of `risky`, and no other
// action.
TEST_CASE("pde::loves_stealing_takes_a_crime_over_risky") {
  const Event crime = action_msg(act<UserAction::CommitCrimeTogether>());
  const auto thief = [](Taste risky) {
    return PersonaTraits{.risky = risky, .loves_stealing = true};
  };
  for (const Taste risky : {Taste::Love, Taste::Neutral, Taste::Dislike}) {
    const PersonaTraits p = thief(risky);
    REQUIRE(taste_roll(crime, p, 0.0) == std::optional<ActionResponse>{ActionResponse::Accept});
    REQUIRE(taste_roll(crime, p, LOVER_ACCEPT - 1e-9) ==
            std::optional<ActionResponse>{ActionResponse::Accept});
    for (const double roll : {LOVER_ACCEPT, 0.99}) {
      REQUIRE(taste_roll(crime, p, roll) == std::nullopt);
    }
  }
  // Without the key the crime reads `risky`, as the thrill group does.
  const PersonaTraits wary{.risky = Taste::Dislike};
  REQUIRE(taste_roll(crime, wary, 0.99) == std::optional<ActionResponse>{ActionResponse::Refuse});
  // The key reaches no other action: the rest of the thrill group still reads `risky`, and an
  // action no key reads is left alone.
  const Event adventure = action_msg(act<UserAction::AdventureTogether>());
  REQUIRE(taste_roll(adventure, thief(Taste::Dislike), 0.99) ==
          std::optional<ActionResponse>{ActionResponse::Refuse});
  for (const double roll : {0.0, 0.99}) {
    REQUIRE(taste_roll(adventure, thief(Taste::Neutral), roll) == std::nullopt);
    REQUIRE(taste_roll(action_msg(act<UserAction::Kiss>()), thief(Taste::Neutral), roll) ==
            std::nullopt);
  }
}

// Spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-
// life-events-design.md §5.1, row for row: what each of the two worlds refuses before the judge,
// alone and over a place that has the thing, and what every other world lets through.
TEST_CASE("pde::a_world_refuses_what_it_says_does_not_exist") {
  const Event gun = give_msg(GivenItem::Gun);
  const Event knife = give_msg(GivenItem::Knife);
  const Event fight = action_msg(act<UserAction::FightTogether>());
  const Event hunt = action_msg(act<UserAction::HuntTogether>());
  const Event spar = action_msg(act<UserAction::SparTogether>());
  const Event camera = give_msg(GivenItem::Camera);
  // The world and what it refuses; `fantasy` has all of it.
  struct Row {
    Setting world;
    std::vector<const Event*> refused;
  };
  const std::array<Row, 2> rows{
      Row{.world = Setting::NoFirearms, .refused = {&gun}},
      Row{.world = Setting::Atlantis, .refused = {&fight, &knife, &gun}},
  };
  const std::array<const Event*, 6> all{&gun, &knife, &fight, &hunt, &spar, &camera};
  const Setting place = Setting::Fantasy;
  for (const Event* e : all) {
    REQUIRE(!world_ruled_out(*e, place));
  }
  for (const Row& row : rows) {
    for (const Worlds& worlds : {
             Worlds(row.world),
             worlds_of({place, row.world}),
             worlds_of({row.world, place}),
             worlds_of({Setting::Dream, row.world, Setting::WartimeSpy}),
         }) {
      for (const Event* e : row.refused) {
        REQUIRE(world_ruled_out(*e, worlds));
      }
    }
    // Over a place that has them, it refuses nothing else.
    const Worlds over = worlds_of({place, row.world});
    for (const Event* e : all) {
      REQUIRE(world_ruled_out(*e, over) ==
              (std::ranges::find(row.refused, e) != row.refused.end()));
    }
  }
  // Every other world lets each through as it did.
  for (const Setting s : Setting_ALL) {
    REQUIRE(world_ruled_out(gun, s) == (s == Setting::NoFirearms || s == Setting::Atlantis));
    REQUIRE(world_ruled_out(knife, s) == (s == Setting::Atlantis));
    for (const Event* e : {&hunt, &spar, &camera}) {
      REQUIRE(!world_ruled_out(*e, s));
    }
  }
  // A fight is refused in `atlantis` though it is a fantasy world, and with it among her worlds
  // whatever the others have; a fight is all a world without firearms leaves alone.
  REQUIRE(!world_ruled_out(fight, Setting::Mesopotamia));
  REQUIRE(world_ruled_out(fight, Setting::Atlantis));
  REQUIRE(world_ruled_out(fight, worlds_of({Setting::WartimeSpy, Setting::Atlantis})));
  REQUIRE(!world_ruled_out(fight, worlds_of({Setting::WartimeSpy, Setting::NoFirearms})));
  REQUIRE(!world_ruled_out(knife, worlds_of({Setting::WartimeSpy, Setting::NoFirearms})));
}

// Spec 2026-12-10-one-pass-over-the-worlds-the-nature-class-world-rules-four-give-items-and-two-
// life-events-design.md §5.3, row for row: an `ask_wear` of a style a clothing rule does not leave
// is refused before the judge, alone, over a place and per pair; an ask without a style, `strip`,
// `ask_strip` and a clothing `gift` are untouched.
TEST_CASE("pde::a_clothing_rule_refuses_an_ask_for_a_style_it_does_not_leave") {
  using enum WearStyle;
  const std::array<Event, 4> untouched{
      wear_msg(std::nullopt),
      action_msg(act<UserAction::Strip>()),
      action_msg(act<UserAction::AskStrip>()),
      action_msg(act(UserAction::Gift{.kind = ItemKind::Clothing, .name = "红色旗袍"})),
  };
  // The rule and the styles that remain under it.
  struct Rule {
    Setting rule;
    std::vector<WearStyle> remain;
  };
  std::vector<WearStyle> without_underwear;
  without_underwear.reserve(WearStyle_ALL.size());
  for (const WearStyle s : WearStyle_ALL) {
    if (s != Underwear && s != Lingerie) {
      without_underwear.push_back(s);
    }
  }
  const std::array<Rule, 3> rows{
      Rule{.rule = Setting::NoUnderwear, .remain = without_underwear},
      Rule{
          .rule = Setting::NoOuterwear,
          .remain = {Underwear, Lingerie, SexyPajamas, Swimsuit, Bathrobe, Towel},
      },
      Rule{.rule = Setting::LeafClothes, .remain = {Leaves, Leaf}},
  };
  for (const Rule& row : rows) {
    for (const Worlds& worlds : {
             Worlds(row.rule),
             worlds_of({Setting::Modern, row.rule}),
             worlds_of({row.rule, Setting::Fantasy}),
             worlds_of({Setting::Dream, row.rule, Setting::Seaside}),
         }) {
      for (const WearStyle style : WearStyle_ALL) {
        REQUIRE(world_ruled_out(wear_msg(style), worlds) == !has_style(row.remain, style));
      }
      for (const Event& e : untouched) {
        REQUIRE(!world_ruled_out(e, worlds));
      }
    }
  }
  // `custom`, with a name or without one.
  const std::array<std::optional<std::string>, 2> names{"白衬衫", std::nullopt};
  for (const std::optional<std::string>& name : names) {
    const Event custom = action_msg(act(UserAction::AskWear{.style = Custom, .name = name}));
    REQUIRE(!world_ruled_out(custom, Setting::NoUnderwear));
    REQUIRE(world_ruled_out(custom, Setting::NoOuterwear));
    REQUIRE(world_ruled_out(custom, Setting::LeafClothes));
  }
  // Per pair, in either order: the styles both rules leave.
  struct PairRule {
    Setting a;
    Setting b;
    std::vector<WearStyle> remain;
  };
  const std::array<PairRule, 3> pairs{
      PairRule{
          .a = Setting::NoUnderwear,
          .b = Setting::NoOuterwear,
          .remain = {SexyPajamas, Swimsuit, Bathrobe, Towel},
      },
      PairRule{.a = Setting::NoUnderwear, .b = Setting::LeafClothes, .remain = {Leaves, Leaf}},
      PairRule{.a = Setting::NoOuterwear, .b = Setting::LeafClothes, .remain = {}},
  };
  for (const PairRule& pair : pairs) {
    for (const Worlds& worlds : {worlds_of({pair.a, pair.b}), worlds_of({pair.b, pair.a})}) {
      for (const WearStyle style : WearStyle_ALL) {
        REQUIRE(world_ruled_out(wear_msg(style), worlds) == !has_style(pair.remain, style));
      }
      for (const Event& e : untouched) {
        REQUIRE(!world_ruled_out(e, worlds));
      }
    }
  }
  // Every other world with clothes refuses no style, the nature places included (§4.3).
  for (const Setting s : Setting_ALL) {
    const bool is_rule = std::ranges::any_of(rows, [s](const Rule& row) { return row.rule == s; });
    if (is_rule || !has_clothes(s)) {
      continue;
    }
    for (const Worlds& worlds : {Worlds(s), worlds_of({Setting::Modern, s})}) {
      for (const WearStyle style : WearStyle_ALL) {
        REQUIRE(!world_ruled_out(wear_msg(style), worlds));
      }
    }
  }
  // With `unclothed` among them every ask is refused, whatever a rule leaves, and so is everything
  // else about clothes.
  for (const Rule& row : rows) {
    for (const Worlds& worlds : {
             worlds_of({Setting::Unclothed, row.rule}),
             worlds_of({row.rule, Setting::Unclothed}),
         }) {
      for (const WearStyle style : row.remain) {
        REQUIRE(world_ruled_out(wear_msg(style), worlds));
      }
      for (const Event& e : untouched) {
        REQUIRE(world_ruled_out(e, worlds));
      }
    }
  }
}

// §5.3: in `no_underwear` the `underwear` key rolls nothing. Both asks the key reads are refused by
// the world, alone or among others, and the taste roll is made only on a turn no rule refused.
TEST_CASE("pde::the_asks_the_underwear_key_reads_are_refused_in_no_underwear") {
  for (const WearStyle style : {WearStyle::Underwear, WearStyle::Lingerie}) {
    const Event ask = wear_msg(style);
    for (const Worlds& worlds : {
             Worlds(Setting::NoUnderwear),
             worlds_of({Setting::Modern, Setting::NoUnderwear}),
             worlds_of({Setting::NoUnderwear, Setting::BattleMaidens}),
         }) {
      REQUIRE(world_ruled_out(ask, worlds));
    }
    // Elsewhere the ask reaches the roll, and the key decides it.
    REQUIRE(!world_ruled_out(ask, Setting::Modern));
    const PersonaTraits loves{.underwear = Taste::Love};
    REQUIRE(taste_roll(ask, loves, 0.0) == std::optional<ActionResponse>{ActionResponse::Accept});
  }
}

// §6: the four items can be given in every world, the two that lack something included, and no
// habit rolls on them.
TEST_CASE("pde::an_instrument_and_an_album_are_given_everywhere") {
  for (const GivenItem item : {
           GivenItem::Instrument,
           GivenItem::Cassette,
           GivenItem::Cd,
           GivenItem::Vinyl,
           GivenItem::Shoes,
       }) {
    const Event e = give_msg(item);
    for (const Setting s : Setting_ALL) {
      REQUIRE(!world_ruled_out(e, s));
    }
    REQUIRE(is_valuable(item));
    const PersonaTraits abstinent = with_habits(Habits{
        .smoking = false,
        .alcoholic = false,
        .drug = false,
        .coffee = false,
        .gluttony = false,
        .sugar = false,
        .ice = false,
        .milk_tea = false,
        .diet = true,
    });
    REQUIRE(!abstinent.habits.rolls_on(item));
    REQUIRE(abstinent.habits.uses(item) == std::nullopt);
    REQUIRE(!refuses_give(e, abstinent, 0.99));
  }
}

TEST_CASE("pde::plan_for rejects Proactive") {
  const DecisionInput input = test_decision_input();
  REQUIRE_THROWS_WITH(plan_for(input, ActionType::Proactive, {}, std::nullopt, std::nullopt,
                               ImageRef::Face, std::nullopt, std::nullopt),
                      "plan_for is never called with Proactive; it comes only from pde::decide");
}

TEST_CASE("pde::the long-message bump counts characters and starts at thirty") {
  const auto intrigue_of = [](const std::string& content) {
    return decide(input_of(user_msg(content))).affinity_deltas.intrigue;
  };
  REQUIRE(intrigue_of(std::string()) == 0.0);
  REQUIRE(intrigue_of(repeat("a", 29)) == 0.0);
  REQUIRE(intrigue_of(repeat("a", 30)) == 0.02);
  REQUIRE(intrigue_of(repeat("a", 31)) == 0.02);
  // 29 characters of three bytes each are 87 bytes: the bump reads characters.
  REQUIRE(intrigue_of(repeat("你", 29)) == 0.0);
  REQUIRE(intrigue_of(repeat("你", 30)) == 0.02);
  REQUIRE(intrigue_of(repeat("😀", 29)) == 0.0);
  REQUIRE(intrigue_of(repeat("😀", 29) + "a") == 0.02);
}

TEST_CASE("pde::the stale bump needs more than a day") {
  const auto tension_of = [](double hours) {
    DecisionInput input = test_decision_input();
    input.signals.hours_since_last_message = hours;
    return decide(input).affinity_deltas.tension;
  };
  REQUIRE(tension_of(0.0) == 0.0);
  REQUIRE(tension_of(24.0) == 0.0);
  REQUIRE(tension_of(24.000000000000004) == 0.03);
  REQUIRE(tension_of(48.0) == 0.03);
}

TEST_CASE("pde::the rule plans carry their costs and deltas") {
  DecisionInput ghosting = input_of(user_msg("."));
  ghosting.affinity.intrigue = 0.05;
  ghosting.affinity.patience = 0.05;
  ghosting.affinity.tension = 0.5;
  const ActionPlan ghost = decide(ghosting);
  REQUIRE(ghost.action_type == ActionType::Ghost);
  REQUIRE(ghost.reply_style == ReplyStyle::Cold);
  REQUIRE(ghost.energy_cost == 0.0);
  REQUIRE(ghost.affinity_deltas == AffinityDeltas{.tension = 0.05});
  REQUIRE(ghost.action_response == std::nullopt);
  REQUIRE(!ghost.refusal_free);

  const ActionPlan proactive = decide(input_of(Event{Event::ProactiveTrigger{}}));
  REQUIRE(proactive.action_type == ActionType::Proactive);
  REQUIRE(proactive.reply_style == ReplyStyle::Neutral);
  REQUIRE(proactive.energy_cost == 0.10);
  REQUIRE(proactive.affinity_deltas == AffinityDeltas());

  const ActionPlan reply = decide(test_decision_input());
  REQUIRE(reply.action_type == ActionType::ReplyText);
  REQUIRE(reply.energy_cost == 0.05);
  REQUIRE(reply.image_ref == ImageRef::Face);
  REQUIRE(reply.aspect_ratio == std::nullopt);
  REQUIRE(reply.context_hints.empty());

  const ActionPlan answer = decide(input_of(action_msg(act<UserAction::Kiss>())));
  REQUIRE(answer.energy_cost == 0.05);
  REQUIRE(answer.reply_style == ReplyStyle::Neutral);
  REQUIRE(answer.reply_mode == std::nullopt);
  REQUIRE(!answer.refusal_free);
}

TEST_CASE("pde::a turn without an action settles no response") {
  const std::array<std::optional<ActionResponse>, 3> judged{
      std::nullopt,
      ActionResponse::Accept,
      ActionResponse::Refuse,
  };
  for (const Event& e :
       {user_msg("hi"), Event{Event::AppOpen{}}, Event{Event::ProactiveTrigger{}}}) {
    for (const auto& j : judged) {
      REQUIRE(settle_action_response(e, j) == std::nullopt);
    }
  }
  const Event kiss = action_msg(act<UserAction::Kiss>());
  REQUIRE(settle_action_response(kiss, std::nullopt) == std::optional{ActionResponse::Accept});
  REQUIRE(settle_action_response(kiss, ActionResponse::Refuse) ==
          std::optional{ActionResponse::Refuse});
}

TEST_CASE("pde::an action turn carries the deltas of its message and its gap") {
  DecisionInput input = input_of(action_msg(act<UserAction::Kiss>()));
  message_of(input.event).content = repeat("a", 30);
  input.signals.hours_since_last_message = 48.0;
  const ActionPlan plan = decide(input);
  REQUIRE(plan.affinity_deltas == AffinityDeltas{.intrigue = 0.02, .tension = 0.03});
}

TEST_CASE("pde::the ghost decision reads the hours since her last ghost") {
  const auto kind_at = [](double intrigue, double patience, double tension,
                          std::optional<double> hours) {
    DecisionInput input = input_of(user_msg("."));
    input.affinity.intrigue = intrigue;
    input.affinity.patience = patience;
    input.affinity.tension = tension;
    input.signals.hours_since_last_ghost = hours;
    return decide(input).action_type;
  };
  // Score 0.74: above the 0.65 bar of a session that never ghosted, below the 0.85 of one that did.
  REQUIRE(kind_at(0.2, 0.2, 0.5, std::nullopt) == ActionType::Ghost);
  REQUIRE(kind_at(0.2, 0.2, 0.5, 10.0) == ActionType::ReplyText);
  // Score 0.86: above both bars, but a ghost within the hour is vetoed.
  REQUIRE(kind_at(0.05, 0.05, 0.5, 10.0) == ActionType::Ghost);
  REQUIRE(kind_at(0.05, 0.05, 0.5, 0.5) == ActionType::ReplyText);
}

TEST_CASE("pde::plan_for carries the deltas of the kind of plan") {
  DecisionInput input = input_of(user_msg(repeat("a", 30)));
  input.signals.hours_since_last_message = 48.0;
  const auto deltas_of = [&input](ActionType action) {
    return plan_for(input, action, {}, std::nullopt, std::nullopt, ImageRef::Face, std::nullopt,
                    std::nullopt)
        .affinity_deltas;
  };
  for (const ActionType action :
       {ActionType::ReplyText, ActionType::ReplyImage, ActionType::ReplyTextImage}) {
    REQUIRE(deltas_of(action) == AffinityDeltas{.intrigue = 0.02, .tension = 0.03});
  }
  REQUIRE(deltas_of(ActionType::Ghost) == AffinityDeltas{.tension = 0.05});
  REQUIRE(deltas_of(ActionType::ProductQa) == AffinityDeltas());
}

TEST_CASE("pde::no naturism, thrill or underwear key reads an accessory") {
  for (const Accessory accessory : Accessory_ALL) {
    const Event a = action_msg(act(UserAction::AskWearAccessory{.accessory = accessory}));
    for (const Taste taste : {Taste::Love, Taste::Dislike}) {
      const PersonaTraits p{.naturism = taste, .risky = taste, .underwear = taste};
      for (const double roll : {0.0, 0.99}) {
        REQUIRE(taste_roll(a, p, roll) == std::nullopt);
      }
    }
  }
}

TEST_CASE("pde::taste_of reads nothing for lingerie when the underwear key is neutral") {
  const auto ask = [](WearStyle style) {
    return act(UserAction::AskWear{.style = style, .name = std::nullopt});
  };
  for (const Setting world : {Setting::Modern, Setting::BattleMaidens, Setting::BodyCult}) {
    for (const Taste naturism : {Taste::Love, Taste::Neutral, Taste::Dislike}) {
      const PersonaTraits p{
          .setting = Worlds(world),
          .naturism = naturism,
          .underwear = Taste::Neutral,
      };
      REQUIRE(taste_of(ask(WearStyle::Lingerie), p) == std::nullopt);
    }
  }
  // The underwear key decides both asks when it is `love` or `dislike`; a neutral one leaves
  // `underwear` to `naturism` and `lingerie` to the judge.
  for (const Taste underwear : {Taste::Love, Taste::Dislike}) {
    const PersonaTraits p{.naturism = Taste::Neutral, .underwear = underwear};
    REQUIRE(taste_of(ask(WearStyle::Lingerie), p) == std::optional<Taste>{underwear});
    REQUIRE(taste_of(ask(WearStyle::Underwear), p) == std::optional<Taste>{underwear});
  }
  const PersonaTraits p{.naturism = Taste::Dislike, .underwear = Taste::Neutral};
  REQUIRE(taste_of(ask(WearStyle::Underwear), p) == std::optional<Taste>{Taste::Dislike});
}
