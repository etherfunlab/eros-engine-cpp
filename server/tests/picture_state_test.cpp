// SPDX-License-Identifier: MIT
// What her events say of her in a picture, and how far they undress her.
#include "pipeline/picture_state.hpp"
#include "prompt/prompt.hpp"
#include "support/repo_test.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/store/repo/events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>

namespace {

namespace pipeline = eros::server::pipeline;
using eros::core::EventKind;
using eros::core::Taste;
using eros::core::Undress;
using eros::server::prompt::Doing;
using eros::store::repo::events::CurrentEvents;
using eros::store::repo::events::CycleEvent;
using eros::store::repo::events::EventRecord;
using eros::store::testing::must;

EventRecord live(EventKind kind, bool fkk = false) {
  EventRecord out;
  out.kind = kind;
  out.fkk = fkk;
  return out;
}

CurrentEvents during(std::optional<EventRecord> foreground,
                     std::optional<EventRecord> background = std::nullopt) {
  CurrentEvents out = CurrentEvents::none(eros::core::Timestamp());
  out.foreground = std::move(foreground);
  out.background = std::move(background);
  return out;
}

using Text = std::optional<std::string>;

} // namespace

TEST_CASE("picture_state::makeup_and_changing_half_undo_her_whatever_the_pair") {
  for (const bool compatible : {true, false}) {
    for (const Taste decorum : {Taste::Love, Taste::Neutral, Taste::Dislike}) {
      CHECK(pipeline::foreground_undress(during(live(EventKind::ChangingClothes)), compatible,
                                         decorum) == Undress::Half);
      const auto makeup =
          pipeline::foreground_undress(during(live(EventKind::DoingMakeup)), compatible, decorum);
      CHECK(makeup ==
            (decorum == Taste::Love ? std::nullopt : std::optional<Undress>(Undress::Half)));
      CHECK(pipeline::foreground_undress(during(live(EventKind::Reading)), compatible, decorum) ==
            std::nullopt);
    }
    const CurrentEvents changing = during(live(EventKind::ChangingClothes));
    CHECK(pipeline::picture_state_of(changing, std::nullopt, compatible) == Text("在换衣服"));
    const auto kinds = pipeline::picture_kinds(changing, std::nullopt, compatible);
    CHECK(must(kinds.foreground).undress == std::nullopt);
  }
  CHECK(pipeline::foreground_undress(during(std::nullopt), true, Taste::Neutral) == std::nullopt);
}

// Derived: the user's `fkk` goes before the kind's own undress.
TEST_CASE("picture_state::the_users_fkk_undresses_her_by_compatibility") {
  const CurrentEvents walking = during(live(EventKind::WalkingTogether, true));
  CHECK(pipeline::foreground_undress(walking, true, Taste::Neutral) ==
        eros::core::undressed_by_fkk(EventKind::WalkingTogether, true, true));
  CHECK(pipeline::foreground_undress(walking, true, Taste::Neutral) == Undress::Naked);
  const Doing starting{
      .kind = EventKind::ChangingClothes,
      .text = std::nullopt,
      .undress = Undress::Naked,
  };
  CHECK(pipeline::shown_undress(starting, Taste::Neutral) == Undress::Naked);
  CHECK(pipeline::shown_undress(std::nullopt, Taste::Neutral) == std::nullopt);
}

TEST_CASE("picture_state::a_starting_event_counts_as_live") {
  const auto starting = [](EventKind kind) { return Doing{.kind = kind}; };
  const CurrentEvents both = during(live(EventKind::OnATrain), live(EventKind::ShortTrip));
  const CurrentEvents nothing = during(std::nullopt);
  CHECK(pipeline::picture_state_of(both, std::nullopt, false) == Text("短途旅游；在坐火车"));
  CHECK(pipeline::picture_state_of(nothing, std::nullopt, false) == std::nullopt);
  CHECK(pipeline::picture_state_of(both, starting(EventKind::TakingSelfie), false) ==
        Text("短途旅游；刚拍了张自拍"));
  CHECK(pipeline::picture_state_of(nothing, starting(EventKind::TakingSelfie), false) ==
        Text("刚拍了张自拍"));
  CHECK(pipeline::picture_state_of(nothing, starting(EventKind::ShortTrip), false) ==
        Text("短途旅游"));
  const CurrentEvents train = during(live(EventKind::OnATrain));
  CHECK(pipeline::picture_state_of(train, starting(EventKind::LongTrip), false) ==
        Text("长途旅游；在坐火车"));
  CHECK(pipeline::picture_state_of(both, starting(EventKind::LongTrip), false) ==
        Text("长途旅游；在坐火车"));
}

// Derived: her cycle has a slot of its own.
TEST_CASE("picture_state::a_cycle_kind_takes_the_cycles_place") {
  CurrentEvents current = during(live(EventKind::OnATrain));
  current.cycle = CycleEvent{
      .kind = EventKind::Period,
      .started_at = {},
      .ends_at = {},
      .message_id = std::nullopt,
  };
  CHECK(pipeline::picture_kinds(current, std::nullopt, false).cycle == EventKind::Period);
  const auto kinds = pipeline::picture_kinds(current, Doing{.kind = EventKind::PeriodScare}, false);
  CHECK(kinds.cycle == EventKind::PeriodScare);
  CHECK(must(kinds.foreground).kind == EventKind::OnATrain);
}
