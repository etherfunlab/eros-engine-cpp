// SPDX-License-Identifier: MIT
// What her events say of her in a picture, how far they undress her, and what the engine dresses
// her in. The expectations are those of the picture tests of upstream's `pipeline/stream.rs`; what
// comes from the code alone is marked "Derived".
#include "pipeline/picture_state.hpp"
#include "pipeline/turn.hpp"
#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"
#include "routes/user_gender.hpp"
#include "support/filter_turn.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/side_call.hpp"
#include "timeout.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/repo/events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace pipeline = eros::server::pipeline;
using eros::core::EventKind;
using eros::core::Taste;
using eros::core::Undress;
using eros::server::pipeline::NamedEvent;
using eros::server::pipeline::PictureState;
using eros::server::pipeline::TurnAction;
using eros::server::pipeline::WaterDress;
using eros::server::prompt::COAT_LINE;
using eros::server::prompt::Doing;
using eros::server::prompt::NOTHING_ON;
using eros::server::prompt::WaterWear;
using eros::server::prompt::Wearer;
using eros::server::routes::UserGender;
using eros::server::testing::kOneModel;
using eros::server::testing::kSideInstance;
using eros::server::testing::kSideSession;
using eros::server::testing::SideCall;
using eros::server::testing::unwrap;
using eros::store::repo::events::CurrentEvents;
using eros::store::repo::events::CycleEvent;
using eros::store::repo::events::EventRecord;
using eros::store::testing::at;
using eros::store::testing::id;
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
using eros::core::UserAction;
using eros::core::Uuid;

// A female persona's pair.
WaterWear pair(bool compatible, double chemistry = 0.5) {
  return {
      .romance_compatible = compatible,
      .wearer = Wearer::Female,
      .virgin = false,
      .chemistry = chemistry,
      .coin = true,
  };
}

// The pair of a persona the swim ladder does not dress.
WaterWear plain_pair(bool compatible, double chemistry = 0.5) {
  WaterWear out = pair(compatible, chemistry);
  out.wearer = Wearer::Other;
  return out;
}

WaterWear cold_pair() {
  WaterWear out = pair(true);
  out.cold = true;
  return out;
}

UserAction act(eros::core::RemainClothing remain) {
  UserAction::SexTogether sex;
  sex.remain_clothing = std::move(remain);
  return {.value = std::move(sex)};
}

// A `sex_together` with `remain_clothing: true`.
UserAction remain_act() { return act({.value = eros::core::RemainClothing::Flag{._0 = true}}); }

constexpr std::string_view kRemain =
    R"({"type":"sex_together","remain_clothing":true,"response":"accept"})";
constexpr std::string_view kRemainFkk =
    R"({"type":"sex_together","remain_clothing":true,"fkk":true,"response":"accept"})";
constexpr std::string_view kStrip = R"({"type":"strip","response":"accept"})";

// Her clothing, and the user's side.
using Sides = std::pair<std::string, std::string>;
Sides naked_pair() { return {"什么都没穿", "什么都没穿"}; }
Sides nothing_known() { return {"衣服，解开了一半", "衣服，解开了一半"}; }

// The moment the pictures of the water are read at.
constexpr std::string_view kNoon = "2026-12-01T12:00:00Z";

class Room : public SideCall {
public:
  Room() : SideCall({}, kOneModel, "") {}

  // Removes her events, messages and pictures.
  void clear() {
    sql("DELETE FROM engine.persona_events; DELETE FROM engine.chat_images_events; "
        "DELETE FROM engine.chat_messages;");
  }

  // A user message `minutes` before `now` carrying `action`; its id.
  std::string asked(int minutes, std::string_view action, std::string_view now = "now()") {
    return text(std::format(
        "INSERT INTO engine.chat_messages (session_id, role, content, metadata, sent_at) VALUES "
        "('{}', 'user', '', jsonb_build_object('action', '{}'::jsonb), "
        "{} - make_interval(mins => {})) RETURNING id::text",
        kSideSession, action, now, minutes));
  }

  // An event of `kind` from `from` minutes before `now` to `until` minutes before it, pointing at
  // `message`.
  void row(std::string_view kind, int from, int until, std::string_view message = "",
           std::string_view now = "now()") {
    sql(std::format("INSERT INTO engine.persona_events (instance_id, session_id, event_key, kind, "
                    "started_at, ends_at, message_id) VALUES ('{0}', '{1}', '{2}:{3}', '{2}', "
                    "{5} - make_interval(mins => {3}), {5} - make_interval(mins => {4}), {6});",
                    kSideInstance, kSideSession, kind, from, until, now,
                    message.empty() ? "NULL" : std::format("'{}'", message)));
  }

  CurrentEvents current() {
    return run(eros::store::repo::events::current(pool(), id(kSideInstance), std::nullopt,
                                                  eros::core::utc_now(), std::nullopt))
        .value();
  }

  std::optional<pipeline::PassionScene> passion(std::optional<EventKind> placed, TurnAction action,
                                                std::optional<std::pair<std::string, int>> stored,
                                                const WaterWear& wear,
                                                std::optional<UserGender> user = std::nullopt) {
    const CurrentEvents now = current();
    std::optional<pipeline::turn::Worn> worn;
    if (stored) {
      worn = pipeline::turn::Worn{
          .clothing = stored->first,
          .written = now.at - eros::core::Duration::minutes(stored->second),
      };
    }
    return run(pipeline::passion_scene(pool(), id(kSideInstance), now, placed, std::move(action),
                                       user, worn, wear));
  }

  // The act's picture: `placed` is the act accepted this turn, none on a later turn of the event;
  // `stored` her stored outfit and how many minutes ago it was written.
  Sides sides(const std::optional<TurnAction>& placed,
              std::optional<std::pair<std::string, int>> stored, const WaterWear& wear) {
    const auto kind = placed ? std::optional(EventKind::HavingSexTogether) : std::nullopt;
    const auto scene =
        unwrap(passion(kind, placed.value_or(TurnAction{}), std::move(stored), wear));
    const std::string& section = scene.intimacy.section;
    constexpr std::string_view label = "对方穿着：";
    return {scene.intimacy.her_clothing, section.substr(section.find(label) + label.size())};
  }

  // `state_for_picture` at this moment.
  PictureState picture(const WaterWear& wear, std::optional<EventKind> starting = std::nullopt) {
    return run(pipeline::state_for_picture(pool(), id(kSideInstance), std::nullopt,
                                           eros::core::utc_now(), starting, std::nullopt, wear));
  }
  // `state_for_picture` at `kNoon`.
  PictureState at_noon(const WaterWear& wear, std::optional<EventKind> starting = std::nullopt) {
    return run(pipeline::state_for_picture(pool(), id(kSideInstance), std::nullopt, at(kNoon),
                                           starting, std::nullopt, wear));
  }

  // A picture of hers `minutes` before `kNoon`, with its row's `inputs`.
  void pictured(int minutes, std::string_view inputs) {
    sql(std::format("INSERT INTO engine.chat_images_events (source, user_id, instance_id, "
                    "session_id, status, inputs, attempts, created_at) VALUES ('chat_reply_image', "
                    "'00000000-0000-0000-0000-0000000000c1', '{}', '{}', 'ok', '{}', 1, "
                    "{} - make_interval(mins => {}));",
                    kSideInstance, kSideSession, inputs, noon(), minutes));
  }
  // An event a user message placed `minutes` before `kNoon`, for an hour; the message's id.
  std::string placed_at_noon(std::string_view kind, int minutes) {
    const std::string message = text(std::format(
        "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) VALUES ('{}', "
        "'user', '一起去吧', {} - make_interval(mins => {})) RETURNING id::text",
        kSideSession, noon(), minutes));
    row(kind, minutes, minutes - 60, message, noon());
    return message;
  }

  static std::string noon() { return std::format("'{}'::timestamptz", kNoon); }

  std::optional<WaterDress> dress(std::optional<EventKind> foreground, std::optional<Uuid> placing,
                                  std::optional<Undress> undress, const WaterWear& wear) {
    return run(pipeline::water_clothing_for(pool(), id(kSideInstance), foreground, placing, undress,
                                            wear));
  }
};

TurnAction accepted(UserAction action, bool fkk) {
  return {.action = std::move(action), .fkk = fkk};
}

std::string changed_into(std::string_view wear) {
  return std::format(R"({{"clothing":"红色连体泳衣","clothing_source":"engine","wear":"{}"}})",
                     wear);
}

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

TEST_CASE("picture_state::the_picture_state_carries_her_cycle") {
  const auto starting = [](EventKind kind) { return Doing{.kind = kind}; };
  CurrentEvents on_period = during(live(EventKind::OnATrain), live(EventKind::ShortTrip));
  on_period.cycle = CycleEvent{
      .kind = EventKind::Period,
      .started_at = {},
      .ends_at = {},
      .message_id = std::nullopt,
  };
  CHECK(pipeline::picture_state_of(on_period, std::nullopt, false) ==
        Text("短途旅游；月经中；在坐火车"));
  CHECK(pipeline::picture_state_of(on_period, starting(EventKind::TakingSelfie), false) ==
        Text("短途旅游；月经中；刚拍了张自拍"));
  const CurrentEvents background_only = during(std::nullopt, live(EventKind::ShortTrip));
  CHECK(pipeline::picture_state_of(background_only, starting(EventKind::Period), false) ==
        Text("短途旅游；月经中"));
  CHECK(pipeline::picture_state_of(on_period, starting(EventKind::PeriodScare), false) ==
        Text("短途旅游；月经没来；在坐火车"));
}

TEST_CASE("picture_state::a_stored_custom_together_prints_its_text_in_the_picture_state") {
  EventRecord custom = live(EventKind::CustomTogether);
  CHECK(pipeline::picture_state_of(during(custom), std::nullopt, false) ==
        Text("和对方一起做一件事"));
  custom.text = "去海边放烟花";
  CHECK(pipeline::picture_state_of(during(custom), std::nullopt, false) ==
        Text("和对方一起：「去海边放烟花」"));
}

// Derived: a stored `fkk` is said when it leaves both naked; a half undress is not.
TEST_CASE("picture_state::a_stored_fkk_is_said_when_it_leaves_them_naked") {
  CHECK(pipeline::picture_state_of(during(live(EventKind::WalkingTogether, true)), std::nullopt,
                                   true) == Text("和对方一起散步（天体，两人都不穿衣服）"));
  CHECK(pipeline::picture_state_of(during(live(EventKind::JoggingTogether, true)), std::nullopt,
                                   true) == Text("和对方一起慢跑"));
}

TEST_CASE("picture_state::the_partner_gender_needs_a_gender_and_a_shared_kind") {
  using enum EventKind;
  const auto gender = [](std::optional<EventKind> foreground, std::optional<EventKind> background,
                         std::optional<EventKind> starting, std::optional<UserGender> user) {
    const auto event = [](std::optional<EventKind> kind) {
      return kind ? std::optional(live(*kind)) : std::nullopt;
    };
    return pipeline::partner_gender_of(during(event(foreground), event(background)), starting,
                                       user);
  };
  constexpr auto none = std::nullopt;
  CHECK(gender(JoggingTogether, none, none, UserGender::Male) == "男性");
  CHECK(gender(TakingSelfie, TravelingTogether, none, UserGender::Female) == "女性");
  CHECK(gender(none, none, HikingTogether, UserGender::Male) == "男性");
  CHECK(gender(OnADate, none, none, UserGender::Female) == "女性");
  CHECK_FALSE(gender(JoggingTogether, none, none, none));
  CHECK_FALSE(gender(TakingSelfie, ShortTrip, none, UserGender::Male));
  CHECK_FALSE(gender(none, none, none, UserGender::Male));
  // The starting kind takes its slot's place.
  CHECK_FALSE(gender(JoggingTogether, none, TakingSelfie, UserGender::Male));
  CHECK_FALSE(gender(TakingSelfie, TravelingTogether, ShortTrip, UserGender::Male));
  CHECK(gender(TakingSelfie, ShortTrip, TravelingTogether, UserGender::Female) == "女性");
}

TEST_CASE("picture_state::starts_event_compares_the_kind_and_the_words") {
  using enum EventKind;
  const auto event = [](EventKind kind, Text words = std::nullopt) {
    return NamedEvent{.kind = kind, .words = std::move(words)};
  };
  using pipeline::starts_event;
  CHECK_FALSE(starts_event(std::nullopt, std::nullopt));
  CHECK_FALSE(starts_event(std::nullopt, event(SaunaTogether)));
  CHECK(starts_event(event(SaunaTogether), std::nullopt));
  CHECK(starts_event(event(SaunaTogether), event(ShoweringTogether)));
  CHECK_FALSE(starts_event(event(SaunaTogether), event(SaunaTogether)));
  CHECK(starts_event(event(CustomTogether, "a"), event(CustomTogether, "b")));
  CHECK_FALSE(starts_event(event(CustomTogether, "a"), event(CustomTogether, "a")));
  CHECK(starts_event(event(HavingSexTogether, "a"), event(HavingSexTogether)));
  CHECK_FALSE(starts_event(event(HavingSexTogether), event(HavingSexTogether)));
}

TEST_CASE("picture_state::a_world_without_clothes_takes_the_picture_state_off") {
  const PictureState dressed{
      .state = "和对方一起散步",
      .clothing_override = std::string(COAT_LINE),
      .wear = "swimsuit",
      .undress = Undress::Half,
      .foreground = EventKind::WalkingTogether,
  };
  CHECK(dressed.clothes_free() == PictureState{
                                      .state = "和对方一起散步",
                                      .clothing_override = "什么都没穿",
                                      .foreground = EventKind::WalkingTogether,
                                  });
}

// Derived: the words of the event under way, by the slot of the kind that is placed.
TEST_CASE("picture_state::under_way_reads_the_slot_and_the_acts_name", "[db]") {
  Room room;
  const auto held = [&](EventKind kind) {
    return room.run(pipeline::under_way(room.pool(), room.current(), kind));
  };
  CHECK(held(EventKind::SaunaTogether) == std::nullopt);
  const std::string message =
      room.asked(11, R"({"type":"sex_together","name":"姿势甲","response":"accept"})");
  room.row("having_sex_together", 10, -50, message);
  room.row("short_trip", 100, -100);
  CHECK(unwrap(held(EventKind::HavingSexTogether)) ==
        NamedEvent{.kind = EventKind::HavingSexTogether, .words = "姿势甲"});
  CHECK(unwrap(held(EventKind::SaunaTogether)).kind == EventKind::HavingSexTogether);
  CHECK(unwrap(held(EventKind::TravelingTogether)) ==
        NamedEvent{.kind = EventKind::ShortTrip, .words = std::nullopt});
  CHECK(held(EventKind::Period) == std::nullopt);

  room.clear();
  room.row("custom_together", 10, -50,
           room.asked(11, R"({"type":"custom_together","text":"放烟花","response":"accept"})"));
  CHECK(unwrap(held(EventKind::SaunaTogether)) ==
        NamedEvent{.kind = EventKind::CustomTogether, .words = "放烟花"});
}

TEST_CASE("picture_state::the_tier_one_swimsuit_is_the_events", "[db]") {
  Room room;
  const auto even = id("00000000-0000-0000-0000-000000000002");
  const auto odd = id("00000000-0000-0000-0000-000000000003");
  for (const bool coin : {true, false}) {
    WaterWear wear = pair(true, 0.10);
    wear.coin = coin;
    const auto suit = [&](std::optional<Uuid> placing) {
      return unwrap(room.dress(EventKind::SwimmingTogether, placing, std::nullopt, wear)).clothing;
    };
    CHECK(suit(even) == "Bralette bikini");
    CHECK(suit(odd) == "Tankini top");
    // No placing message: the coin as given.
    CHECK(suit(std::nullopt) == (coin ? "Tankini top" : "Bralette bikini"));
  }
}

TEST_CASE("picture_state::an_fkk_walk_dresses_her_naked", "[db]") {
  Room room;
  const WaterDress naked{.clothing = "什么都没穿", .wear = std::nullopt};
  const WaterWear wear = pair(true, 0.25);
  CHECK(room.dress(EventKind::WalkingTogether, std::nullopt, Undress::Naked, wear) == naked);
  CHECK(
      unwrap(room.dress(EventKind::SwimmingTogether, std::nullopt, Undress::Half, wear)).clothing ==
      "Triangle bikini");
  CHECK_FALSE(room.dress(EventKind::WalkingTogether, std::nullopt, std::nullopt, wear));
  CHECK_FALSE(room.dress(std::nullopt, std::nullopt, std::nullopt, wear));
  // A sauna she kept her swimsuit into.
  const auto placing = id(room.placed_at_noon("sauna_together", 5));
  room.pictured(15, changed_into("swimsuit"));
  CHECK(unwrap(room.dress(EventKind::SaunaTogether, placing, std::nullopt, wear)).clothing ==
        "红色连体泳衣");
  CHECK(room.dress(EventKind::SaunaTogether, placing, Undress::Naked, wear) == naked);
}

TEST_CASE("picture_state::her_history_ends_the_card_virginity", "[db]") {
  Room room;
  WaterWear virgin = pair(true, 0.1);
  virgin.virgin = true;
  const auto narrowed = [&](std::optional<eros::core::Timestamp> by) {
    return room.run(pipeline::narrow_virginity(room.pool(), id(kSideInstance), virgin, by)).virgin;
  };
  CHECK(narrowed(std::nullopt));
  CHECK(unwrap(room.dress(EventKind::SwimmingTogether, std::nullopt, std::nullopt, virgin))
            .clothing == "navy one-piece swimsuit with name patch and a front drain flap");
  room.row("having_sex_together", 60, 30, "", Room::noon());
  CHECK_FALSE(narrowed(std::nullopt));
  CHECK(narrowed(at("2026-12-01T10:59:00Z")));
  CHECK_FALSE(narrowed(at("2026-12-01T11:00:00Z")));
  CHECK(unwrap(room.dress(EventKind::SwimmingTogether, std::nullopt, std::nullopt, virgin))
            .clothing == "Tankini top");
}

TEST_CASE("picture_state::a_later_picture_reads_the_stored_act", "[db]") {
  Room room;
  CHECK_FALSE(room.passion(std::nullopt, TurnAction(), std::nullopt, pair(true)));
  room.row("having_sex_together", 10, -50,
           room.asked(11, R"({"type":"sex_together","name":"姿势甲","active":"persona",
                              "remain_clothing":{"active":"half_naked"},"response":"accept"})"));
  auto scene = unwrap(room.passion(std::nullopt, TurnAction(), std::nullopt, pair(true)));
  CHECK(scene.name == Text("姿势甲"));
  CHECK(scene.intimacy.her_clothing == "半裸");
  CHECK(scene.intimacy.section.contains("主动的一方：角色"));

  // Her own ask's row points at no message: the defaults.
  room.sql("UPDATE engine.persona_events SET message_id = NULL;");
  scene = unwrap(room.passion(std::nullopt, TurnAction(), std::nullopt, pair(true)));
  CHECK_FALSE(scene.name);
  CHECK(scene.intimacy.her_clothing == "什么都没穿");
  CHECK(scene.intimacy.section.contains("主动的一方：对方"));
  // Derived: another foreground placed this turn is no act.
  CHECK_FALSE(room.passion(EventKind::SaunaTogether, TurnAction(), std::nullopt, pair(true)));
}

TEST_CASE("picture_state::an_act_that_remains_clothed_reads_what_she_had_on", "[db]") {
  Room room;
  const auto now = [&](bool fkk, std::optional<std::pair<std::string, int>> stored,
                       bool compatible = true) {
    return room.sides(accepted(remain_act(), fkk), std::move(stored), pair(compatible));
  };
  const auto later = [&](std::optional<std::pair<std::string, int>> stored) {
    return room.sides(std::nullopt, std::move(stored), pair(true));
  };
  const std::pair<std::string, int> cardigan{"米色开衫", 0};

  SECTION("nothing known") {
    CHECK(now(true, std::nullopt) == nothing_known());
    CHECK(now(false, std::nullopt) == Sides("穿着衣服", "穿着衣服"));
  }
  SECTION("her stored outfit, inside the window") {
    CHECK(now(true, cardigan) == Sides("米色开衫，解开了一半", "衣服，解开了一半"));
    CHECK(now(false, cardigan) == Sides("米色开衫", "穿着衣服"));
    CHECK(now(false, std::pair("米色开衫", 44)) == Sides("米色开衫", "穿着衣服"));
    CHECK(now(false, std::pair("米色开衫", 46)) == Sides("穿着衣服", "穿着衣服"));
  }
  SECTION("a naturism event") {
    room.row("streaking_together", 20, -40);
    CHECK(now(true, cardigan) == naked_pair());
    CHECK(now(false, cardigan) == naked_pair());
  }
  SECTION("an act with the defaults") {
    room.row("having_sex_together", 20, -40,
             room.asked(21, R"({"type":"sex_together","response":"accept"})"));
    CHECK(now(true, cardigan) == naked_pair());
  }
  SECTION("an act whose message is gone") {
    room.row("having_sex_together", 20, -40);
    CHECK(now(true, cardigan) == naked_pair());
  }
  SECTION("a later turn, and the same act sent again") {
    room.row("streaking_together", 40, 10);
    room.row("having_sex_together", 10, -50, room.asked(11, kRemainFkk));
    CHECK(later(cardigan) == naked_pair());
    CHECK(now(true, cardigan) == naked_pair());
  }
  SECTION("acts in a row keep her line") {
    room.row("having_sex_together", 30, 20, room.asked(31, kRemainFkk));
    room.row("having_sex_together", 20, -40, room.asked(21, kRemain));
    CHECK(later(cardigan) == Sides("米色开衫，解开了一半", "穿着衣服"));
  }
  SECTION("nothing known stays so through an act") {
    room.row("having_sex_together", 30, 20, room.asked(31, kRemain));
    room.row("having_sex_together", 20, -40, room.asked(21, kRemainFkk));
    CHECK(later(std::nullopt) == nothing_known());
  }
  SECTION("the window counts from the message that asked") {
    room.row("having_sex_together", 30, -30, room.asked(31, kRemainFkk));
    CHECK(later(std::pair("米色开衫", 51)) == Sides("米色开衫，解开了一半", "衣服，解开了一半"));
    CHECK(later(std::pair("米色开衫", 81)) == nothing_known());
  }
  SECTION("an fkk jog half undresses a compatible pair only") {
    room.row("jogging_together", 20, -40,
             room.asked(21, R"({"type":"jog_together","fkk":true,"response":"accept"})"));
    const std::pair<std::string, int> vest{"运动背心", 0};
    CHECK(now(false, vest, false) == Sides("运动背心", "穿着衣服"));
    CHECK(now(false, vest, true) == Sides("运动背心，解开了一半", "穿着衣服"));
  }
}

// Acts that remain clothed, each asked during the one before, the first during a naturism event.
TEST_CASE("picture_state::the_walk_goes_three_acts_back", "[db]") {
  Room room;
  for (const int acts : {3, 4}) {
    CAPTURE(acts);
    room.clear();
    const int start = 10 * (acts + 1);
    room.row("streaking_together", start + 10, start - 10);
    for (int n = 0; n < acts; ++n) {
      const int from = start - (10 * (n + 1));
      room.row("having_sex_together", from, n + 1 == acts ? -40 : from - 10,
               room.asked(from + 1, kRemainFkk));
    }
    CHECK(room.sides(accepted(remain_act(), true), std::nullopt, pair(true)) ==
          (acts == 3 ? naked_pair() : nothing_known()));
  }
}

TEST_CASE("picture_state::acts_in_a_row_carry_the_coat_she_was_shown_in", "[db]") {
  Room room;
  for (const auto& [wear, strip, line] : std::vector<std::tuple<WaterWear, bool, std::string_view>>{
           {cold_pair(), false, COAT_LINE},
           {cold_pair(), true, NOTHING_ON},
           {pair(true), false, NOTHING_ON},
       }) {
    CAPTURE(wear.cold, strip);
    room.clear();
    room.row("streaking_together", 40, -20);
    room.row("having_sex_together", 30, 20, room.asked(31, kRemain));
    if (strip) {
      room.asked(25, kStrip);
    }
    room.row("having_sex_together", 20, -40, room.asked(21, kRemain));
    CHECK(room.sides(std::nullopt, std::nullopt, wear) == Sides(line, "什么都没穿"));
  }
}

// Derived: the act before did not remain clothed, and she was shown in a coat over nothing.
TEST_CASE("picture_state::an_act_carries_the_coat_of_an_act_with_the_defaults", "[db]") {
  Room room;
  for (const auto& [wear, strip, line] : std::vector<std::tuple<WaterWear, bool, std::string_view>>{
           {cold_pair(), false, COAT_LINE},
           {cold_pair(), true, NOTHING_ON},
           {pair(true), false, NOTHING_ON},
       }) {
    CAPTURE(wear.cold, strip);
    room.clear();
    room.row("having_sex_together", 20, -40,
             room.asked(21, R"({"type":"sex_together","response":"accept"})"));
    if (strip) {
      room.asked(10, kStrip);
    }
    CHECK(room.sides(accepted(remain_act(), false), std::nullopt, wear) ==
          Sides(line, "什么都没穿"));
  }
}

TEST_CASE("picture_state::an_act_after_a_swim_reads_the_swimsuit", "[db]") {
  Room room;
  const std::string swim = room.asked(21, R"({"type":"swim_together","response":"accept"})");
  SECTION("the one the swim's message picked, not the turn's coin") {
    room.row("swimming_together", 20, -40, swim);
    const bool odd = (id(swim).as_bytes().back() & 1U) == 1U;
    const std::string suit = odd ? "Tankini top" : "Bralette bikini";
    WaterWear wear = pair(true, 0.1);
    wear.coin = !odd;
    CHECK(room.sides(accepted(remain_act(), true), std::pair("米色开衫", 0), wear) ==
          Sides(suit + "，解开了一半", "衣服，解开了一半"));
    CHECK(room.sides(accepted(remain_act(), false), std::pair("米色开衫", 0), wear) ==
          Sides(suit, "穿着衣服"));
  }
  SECTION("by her history when the act was asked") {
    const Sides suit("navy one-piece swimsuit with name patch and a front drain flap，解开了一半",
                     "衣服，解开了一半");
    WaterWear wear = pair(true, 0.1);
    wear.virgin = true;
    room.row("swimming_together", 20, 10, swim);
    room.row("having_sex_together", 10, -50, room.asked(11, kRemainFkk));
    CHECK(room.sides(std::nullopt, std::nullopt, wear) == suit);
  }
}

TEST_CASE("picture_state::a_later_picture_of_an_fkk_jog_is_half_undressed", "[db]") {
  Room room;
  room.row("jogging_together", 10, -50,
           room.asked(11, R"({"type":"jog_together","fkk":true,"response":"accept"})"));
  CHECK(room.picture(plain_pair(true, 0.0)).undress == Undress::Half);
  CHECK(room.picture(plain_pair(false, 0.0)).undress == std::nullopt);
  const PictureState reading = room.picture(plain_pair(true, 0.0), EventKind::Reading);
  CHECK(reading.undress == std::nullopt);
  CHECK(reading.foreground == EventKind::Reading);
}

TEST_CASE("picture_state::the_engine_dresses_the_event_under_way", "[db]") {
  Room room;
  CHECK(room.picture(pair(true)) == PictureState{});
  room.row("sauna_together", 10, -50);
  PictureState sauna = room.picture(plain_pair(false));
  CHECK(sauna.clothing_override == Text("身上只裹着一条浴巾"));
  CHECK(sauna.state == Text("和对方一起蒸桑拿"));
  CHECK(room.picture(plain_pair(true)).clothing_override == Text("身上只松松地裹着一条浴巾"));
  room.clear();
  room.row("bathing_together", 10, -20);
  CHECK(room.picture(plain_pair(false, 0.0)).clothing_override == Text("什么都没穿"));
  room.clear();
  room.row("swimming_together", 10, -50);
  const PictureState swim = room.picture(pair(true, 0.7));
  CHECK(swim.clothing_override == Text("Halter bikini"));
  CHECK(swim.state == Text("和对方一起游泳"));
}

TEST_CASE("picture_state::a_cold_persona_keeps_a_coat_on", "[db]") {
  Room room;
  // The kind, `fear_cold`, the user's action and how many minutes after the event began, a starting
  // foreground, the line.
  using Case = std::tuple<std::string_view, bool, std::optional<std::pair<int, std::string_view>>,
                          std::optional<EventKind>, std::string_view>;
  constexpr auto none = std::nullopt;
  constexpr std::string_view ski = "naked_skiing_together";
  constexpr std::string_view ask_strip = R"({"type":"ask_strip","response":"accept"})";
  const std::vector<Case> cases{
      {ski, true, none, none, COAT_LINE},
      {ski, true, std::pair(10, ask_strip), none, NOTHING_ON},
      {ski, true, std::pair(10, kStrip), none, NOTHING_ON},
      {ski, true, std::pair(10, R"({"type":"ask_strip","response":"refuse"})"), none, COAT_LINE},
      {ski, true, std::pair(10, R"({"type":"kiss","response":"accept"})"), none, COAT_LINE},
      {ski, true, std::pair(-5, ask_strip), none, COAT_LINE},
      {"having_sex_together", true, none, none, COAT_LINE},
      {"having_sex_together", true, std::pair(10, kStrip), none, NOTHING_ON},
      {"skinny_dipping_together", true, none, none, NOTHING_ON},
      {ski, false, none, none, NOTHING_ON},
      {"walking_together", true, std::pair(10, kStrip), EventKind::NakedSkiingTogether, COAT_LINE},
  };
  for (const auto& [kind, cold, answered, starting, line] : cases) {
    CAPTURE(kind, cold, line);
    room.clear();
    room.row(kind, 30, -30, "", Room::noon());
    if (answered) {
      room.asked(30 - answered->first, answered->second, Room::noon());
    }
    WaterWear wear = pair(true);
    wear.cold = cold;
    const PictureState picture = room.at_noon(wear, starting);
    CHECK(picture.clothing_override == Text(line));
    if (kind == ski) {
      CHECK(picture.state == Text("和对方一起裸体滑雪"));
    }
  }
}

// Derived: the turn's own strip needs no read, and a coat without a start stays on.
TEST_CASE("picture_state::the_coat_comes_off_on_the_strips_own_turn", "[db]") {
  Room room;
  const auto coat = [&](std::optional<eros::core::Timestamp> since, bool stripped_now) {
    return room.run(pipeline::coat_off(room.pool(), id(kSideInstance), std::string(COAT_LINE),
                                       since, at(kNoon), stripped_now));
  };
  CHECK(coat(at(kNoon), true) == Text("什么都没穿"));
  CHECK(coat(std::nullopt, false) == Text(COAT_LINE));
  CHECK(room.run(pipeline::coat_off(room.pool(), id(kSideInstance), "毛衣", at(kNoon), at(kNoon),
                                    true)) == Text("毛衣"));
  CHECK(room.run(pipeline::coat_over(
            room.pool(), id(kSideInstance), std::string(NOTHING_ON),
            pipeline::Began{.kind = EventKind::NakedSkiingTogether, .at = at(kNoon)}, true,
            at(kNoon), true)) == Text("什么都没穿"));
}

TEST_CASE("picture_state::a_wet_event_keeps_what_she_changed_into", "[db]") {
  Room room;
  const auto picture = [&] { return room.at_noon(plain_pair(false)); };
  for (const auto& [wear, in_swims, in_heat] :
       std::vector<std::tuple<std::string_view, bool, bool>>{
           {"swimsuit", true, true},
           {"towel", true, true},
           {"bathrobe", false, true},
           {"yukata", false, true},
           {"maid", false, false},
           {"topless", false, false},
           {"not_a_style", false, false},
       }) {
    for (const auto& [kind, heat] : std::vector<std::pair<std::string_view, bool>>{
             {"swimming_together", false},
             {"scuba_diving_together", false},
             {"surfing_together", false},
             {"windsurfing_together", false},
             {"hot_spring_together", true},
             {"sauna_together", true},
         }) {
      CAPTURE(wear, kind);
      room.clear();
      room.placed_at_noon(kind, 5);
      room.pictured(15, changed_into(wear));
      const PictureState shown = picture();
      if (heat ? in_heat : in_swims) {
        CHECK(shown.clothing_override == Text("红色连体泳衣"));
        CHECK(shown.wear == Text(wear));
      } else {
        CHECK(shown.clothing_override == (heat ? Text("身上只裹着一条浴巾") : std::nullopt));
        CHECK(shown.wear == std::nullopt);
      }
    }
  }
}

TEST_CASE("picture_state::the_outfit_is_read_at_the_message_that_placed_the_event", "[db]") {
  Room room;
  const auto kept = [&] {
    const PictureState shown = room.at_noon(plain_pair(false));
    return std::pair(shown.clothing_override, shown.wear);
  };
  const std::pair<Text, Text> swimsuit{"红色连体泳衣", "swimsuit"};
  const std::pair<Text, Text> towel{"身上只裹着一条浴巾", std::nullopt};
  SECTION("the whole event keeps it") {
    room.placed_at_noon("swimming_together", 50);
    room.pictured(60, changed_into("swimsuit"));
    CHECK(kept() == swimsuit);
  }
  SECTION("a picture between ends it") {
    room.placed_at_noon("swimming_together", 5);
    room.pictured(25, changed_into("swimsuit"));
    room.pictured(10, R"({"clothing":"毛衣","clothing_source":"steward"})");
    CHECK(kept() == std::pair<Text, Text>());
  }
  SECTION("an ask during the event does not dress the next picture") {
    room.placed_at_noon("swimming_together", 10);
    room.pictured(15, changed_into("swimsuit"));
    room.pictured(5, R"({"clothing":"女仆装","clothing_source":"engine","wear":"maid"})");
    CHECK(kept() == swimsuit);
  }
  SECTION("an event without its message is dressed by the engine") {
    room.placed_at_noon("sauna_together", 5);
    room.pictured(15, changed_into("swimsuit"));
    CHECK(kept() == swimsuit);
    room.sql("UPDATE engine.persona_events SET message_id = NULL;");
    CHECK(kept() == towel);
  }
  SECTION("a row with an empty slot is not kept") {
    room.placed_at_noon("sauna_together", 5);
    room.pictured(20, changed_into("swimsuit"));
    room.pictured(15, R"({"wear":"favorite"})");
    CHECK(kept() == towel);
  }
}

// Derived: every read that fails is warned and counts as nothing found.
TEST_CASE("picture_state::a_failed_read_is_warned", "[db]") {
  Room room;
  const auto said = [&](std::string_view line) { return room.logged().contains(line); };
  SECTION("the events") {
    room.sql("ALTER TABLE engine.persona_events RENAME TO gone;");
    const PictureState shown = room.picture(pair(true), EventKind::Reading);
    CHECK(shown.foreground == EventKind::Reading);
    CHECK(said("image-compose: event read failed: "));
  }
  SECTION("her history") {
    room.sql("ALTER TABLE engine.persona_events RENAME TO gone;");
    WaterWear virgin = pair(true);
    virgin.virgin = true;
    CHECK(room.run(pipeline::narrow_virginity(room.pool(), id(kSideInstance), virgin, std::nullopt))
              .virgin);
    CHECK(said("image-compose: sex history read failed: "));
  }
  SECTION("a strip") {
    room.sql("ALTER TABLE engine.chat_messages RENAME TO gone;");
    CHECK(room.run(pipeline::coat_off(room.pool(), id(kSideInstance), std::string(COAT_LINE),
                                      at(kNoon), at(kNoon), false)) == Text(COAT_LINE));
    CHECK(said("coat: strip read failed: "));
  }
  SECTION("an act") {
    room.row("having_sex_together", 10, -50, room.asked(11, kRemain));
    const CurrentEvents current = room.current();
    room.sql("ALTER TABLE engine.chat_messages RENAME TO gone;");
    const auto scene =
        room.run(pipeline::passion_scene(room.pool(), id(kSideInstance), current, std::nullopt,
                                         TurnAction(), std::nullopt, std::nullopt, pair(true)));
    CHECK(must(scene).intimacy.her_clothing == "什么都没穿");
    CHECK(said("image-compose: passion act read failed: "));
  }
}

// Derived: a cancelled read ends the caller, and is no failure to log.
TEST_CASE("picture_state::a_cancelled_read_logs_nothing", "[db]") {
  Room room;
  auto connection = room.run(room.pool().acquire()).value();
  REQUIRE(room.run(eros::store::execute_script(
      *connection, "BEGIN; LOCK TABLE engine.persona_events IN ACCESS EXCLUSIVE MODE")));
  CHECK_FALSE(room.run(eros::server::timeout(
      std::chrono::milliseconds(300),
      pipeline::state_for_picture(room.pool(), id(kSideInstance), std::nullopt, at(kNoon),
                                  std::nullopt, std::nullopt, pair(true)))));
  REQUIRE(room.run(eros::store::execute_script(*connection, "ROLLBACK")));
  CHECK_FALSE(room.logged().contains("image-compose"));
}
