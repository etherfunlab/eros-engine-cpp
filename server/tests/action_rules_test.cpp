// SPDX-License-Identifier: MIT
// The rules of a user action's turn: settled answers, pictures, and the action as the judge reads
// it.
#include "pipeline/action_rules.hpp"
#include "prompt/prompt.hpp"
#include "support/decision_input.hpp"
#include "support/repo_test.hpp"

#include "eros/core/events_fwd.hpp"
#include "eros/core/pde.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::ActionType;
using core::EventKind;
using core::UserAction;
using eros::server::testing::decision_input;
using eros::server::testing::message_of;
using eros::store::testing::must;
using enum core::ActionResponse;

template <class Kind> UserAction act(Kind kind = {}) {
  return UserAction{.value = std::move(kind)};
}

UserAction cigarette() {
  return act(
      UserAction::Give{.item = core::GivenItem::Cigarette, .name = std::nullopt, .quantity = 1});
}

UserAction date() {
  return act(
      UserAction::Date{.duration = core::DateDuration::Short, .place = "海边", .content = "散步"});
}

core::ActionPlan plan_of(const core::DecisionInput& input, core::ActionResponse response,
                         ActionType type) {
  core::ActionPlan plan = core::decide(input);
  plan.action_response = response;
  plan.action_type = type;
  return plan;
}

std::optional<ActionType> changed(const UserAction& action, core::ActionResponse response,
                                  ActionType type, bool executor) {
  const core::DecisionInput input = decision_input(action);
  return pipeline::picture_action(input.event, plan_of(input, response, type), executor);
}

std::string line(UserAction action, std::optional<core::ActionResponse> decided = std::nullopt) {
  const auto text = pipeline::action_text(decision_input(std::move(action)), decided);
  return must(text);
}

} // namespace

TEST_CASE("action_rules::a_picture_shows_only_on_an_accept_with_an_executor") {
  for (const UserAction& a : {
           act<UserAction::Photo>(),
           act<UserAction::Strip>(),
           act<UserAction::AskStrip>(),
           UserAction::ask_dancing(),
           UserAction::ask_wear(),
           act(UserAction::AskWearAccessory{.accessory = core::Accessory::Necklace}),
           act<UserAction::ShowerTogether>(),
           act<UserAction::ToiletTogether>(),
           UserAction::sex_together(),
           act<UserAction::FightTogether>(),
           act<UserAction::HikeNakedTogether>(),
           act(UserAction::CustomTogether{.text = "看海"}),
       }) {
    CHECK(pipeline::is_picture_action(a));
    CHECK(changed(a, Accept, ActionType::ReplyText, true) == ActionType::ReplyTextImage);
    CHECK(changed(a, Accept, ActionType::ReplyImage, true) == ActionType::ReplyTextImage);
    CHECK(changed(a, Accept, ActionType::ReplyTextImage, true) == std::nullopt);
    CHECK(changed(a, Accept, ActionType::ReplyText, false) == std::nullopt);
    CHECK(changed(a, Accept, ActionType::ReplyTextImage, false) == ActionType::ReplyText);
    CHECK(changed(a, Refuse, ActionType::ReplyTextImage, true) == ActionType::ReplyText);
    CHECK(changed(a, Refuse, ActionType::ReplyImage, true) == ActionType::ReplyText);
    CHECK(changed(a, Refuse, ActionType::ReplyText, true) == std::nullopt);
  }
}

TEST_CASE("action_rules::a_plan_stands_on_an_action_without_a_picture") {
  for (const UserAction& a : {
           act<UserAction::Kiss>(),
           act<UserAction::Propose>(),
           act<UserAction::Challenge>(),
           act<UserAction::Bet>(),
           cigarette(),
       }) {
    CHECK_FALSE(pipeline::is_picture_action(a));
    CHECK(changed(a, Accept, ActionType::ReplyText, true) == std::nullopt);
    CHECK(changed(a, Accept, ActionType::ReplyTextImage, true) == std::nullopt);
    CHECK(changed(a, Refuse, ActionType::ReplyTextImage, true) == std::nullopt);
  }
  const core::DecisionInput plain = decision_input();
  CHECK(pipeline::picture_action(plain.event, plan_of(plain, Accept, ActionType::ReplyImage),
                                 true) == std::nullopt);
}

TEST_CASE("action_rules::a_date_is_words_only") {
  CHECK_FALSE(pipeline::is_picture_action(date()));
  CHECK(changed(date(), Accept, ActionType::ReplyImage, true) == ActionType::ReplyText);
  CHECK(changed(date(), Accept, ActionType::ReplyTextImage, true) == ActionType::ReplyText);
  CHECK(changed(date(), Accept, ActionType::ReplyText, true) == std::nullopt);
  CHECK(changed(date(), Refuse, ActionType::ReplyImage, true) == ActionType::ReplyText);
}

// The judge's own picture is planned again when it builds on the one before.
TEST_CASE("action_rules::an_accepted_picture_is_of_her_face") {
  const core::DecisionInput input = decision_input(act<UserAction::Photo>());
  core::ActionPlan plan = plan_of(input, Accept, ActionType::ReplyTextImage);
  plan.image_ref = core::ImageRef::Previous;
  CHECK(pipeline::picture_action(input.event, plan, true) == ActionType::ReplyTextImage);
}

TEST_CASE("action_rules::a_forced_answer_replaces_an_answer_only") {
  core::ActionPlan plan = core::decide(decision_input());
  const auto after = [&plan](std::optional<core::ActionResponse> before, auto apply, bool forced) {
    plan.action_response = before;
    apply(plan, forced);
    return plan.action_response;
  };
  CHECK(after(Accept, pipeline::apply_forced_refusal, true) == Refuse);
  CHECK(after(Accept, pipeline::apply_forced_refusal, false) == Accept);
  CHECK(after(Refuse, pipeline::apply_forced_refusal, true) == Refuse);
  CHECK(after(std::nullopt, pipeline::apply_forced_refusal, true) == std::nullopt);
  CHECK(after(Refuse, pipeline::apply_forced_accept, true) == Accept);
  CHECK(after(Refuse, pipeline::apply_forced_accept, false) == Refuse);
  CHECK(after(Accept, pipeline::apply_forced_accept, true) == Accept);
  CHECK(after(std::nullopt, pipeline::apply_forced_accept, true) == std::nullopt);
}

TEST_CASE("action_rules::what_an_accept_has_her_take") {
  const core::Event give = decision_input(cigarette()).event;
  CHECK(pipeline::taken_on_accept(give, Accept) == core::GivenItem::Cigarette);
  CHECK(pipeline::taken_on_accept(give, Refuse) == std::nullopt);
  CHECK(pipeline::taken_on_accept(give, std::nullopt) == std::nullopt);
  const core::Event smoke = decision_input(act<UserAction::SmokeTogether>()).event;
  CHECK(pipeline::taken_on_accept(smoke, Accept) == core::GivenItem::Cigarette);
  CHECK(pipeline::taken_on_accept(decision_input(act<UserAction::Kiss>()).event, Accept) ==
        std::nullopt);
  CHECK(pipeline::taken_on_accept(decision_input().event, Accept) == std::nullopt);
}

TEST_CASE("action_rules::an_accepted_together_action_is_her_event") {
  const UserAction shower = act<UserAction::ShowerTogether>();
  CHECK(pipeline::accepted_together(shower, Accept) == EventKind::ShoweringTogether);
  CHECK(pipeline::accepted_together(shower, Refuse) == std::nullopt);
  CHECK(pipeline::accepted_together(shower, std::nullopt) == std::nullopt);
  CHECK(pipeline::accepted_together(act<UserAction::Strip>(), Accept) == std::nullopt);
  CHECK(pipeline::accepted_together(std::nullopt, Accept) == std::nullopt);
}

TEST_CASE("action_rules::the_line_of_an_open_action") {
  CHECK(pipeline::action_text(decision_input(), Refuse) == std::nullopt);
  CHECK(line(act<UserAction::Kiss>()) == "对方凑过来想亲你");
  CHECK(line(cigarette()) == "对方递给你 1 支烟");
  // A social action says what each answer means.
  CHECK(line(act<UserAction::Threaten>()) ==
        "对方威胁你（accept：你被吓到了；refuse：你没吃这一套）");
  CHECK(line(act<UserAction::AskStrip>()).contains("（accept："));
  CHECK(line(UserAction::ask_wear()).contains("（accept："));
}

TEST_CASE("action_rules::the_line_of_a_settled_action") {
  CHECK(line(act<UserAction::Strip>(), Refuse) == "对方伸手想脱你的衣服，这次你不会让对方这样做");
  CHECK(line(cigarette(), Refuse) == "对方递给你 1 支烟，这次你不会收下");
  CHECK(line(cigarette(), Accept) == "对方递给你 1 支烟，这次你会答应");
  CHECK(line(act<UserAction::ShowerTogether>(), Refuse) == "对方想和你一起淋浴，这次你不会答应");
  CHECK(line(UserAction::sex_together(), Refuse) == "对方想和你上床，这次你不会答应");
  CHECK(line(UserAction::ask_dancing(), Refuse) == "对方想看你跳支舞，这次你不会答应");
  // A gesture with the passion attribute is agreed to or not, never taken.
  CHECK(line(act<UserAction::FrenchKiss>(), Refuse).ends_with("，这次你不会答应"));
  for (const UserAction& a : {
           act<UserAction::AskStrip>(),
           UserAction::ask_wear(),
           act(UserAction::AskWearAccessory{.accessory = core::Accessory::Necklace}),
           act<UserAction::Bet>(),
           act<UserAction::PlayMahjong>(),
           act<UserAction::PlayPoker>(),
           date(),
           act<UserAction::Propose>(),
           act<UserAction::BreakUp>(),
       }) {
    CHECK(line(a, Refuse).ends_with("，这次你不会答应"));
    CHECK(line(a, Accept).ends_with("，这次你会答应"));
  }
  CHECK(line(act(UserAction::DanceTogether{.style = core::DanceStyle::Tango, .name = std::nullopt}),
             Accept) == "对方想和你一起跳探戈，这次你会答应");
}

TEST_CASE("action_rules::the_line_reads_fkk_for_the_pair") {
  const auto with = [](UserAction action, core::AffinityScope scope) {
    core::DecisionInput input = decision_input(std::move(action));
    message_of(input).fkk = true;
    message_of(input).affinity_scope = scope;
    const auto text = pipeline::action_text(input, std::nullopt);
    return must(text);
  };
  const UserAction jog = act<UserAction::JogTogether>();
  CHECK(with(jog, core::AffinityScope::full()).contains(eros::server::prompt::FKK_HALF_ASKED));
  CHECK_FALSE(with(jog, core::AffinityScope::bond()).contains("天体"));
  CHECK(with(act<UserAction::WalkTogether>(), core::AffinityScope::bond())
            .contains(eros::server::prompt::FKK_NAKED));
  CHECK_FALSE(with(UserAction::sex_together(), core::AffinityScope::full()).contains("天体"));
}
