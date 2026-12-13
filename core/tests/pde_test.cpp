// SPDX-License-Identifier: MIT
#include "eros/core/pde.hpp"

#include "eros/core/affinity.hpp"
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

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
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
              .art_metadata = Json::object(),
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
