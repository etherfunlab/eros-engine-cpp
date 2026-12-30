// SPDX-License-Identifier: MIT
#include "pipeline/picture_state.hpp"

#include "cancelled.hpp"
#include "log.hpp"
#include "pipeline/turn.hpp"
#include "pipeline/wardrobe.hpp"
#include "prompt/clothing.hpp"
#include "prompt/prompt.hpp"
#include "routes/companion_stream.hpp"
#include "routes/user_gender.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
namespace events = store::repo::events;
using core::EventKind;
using core::Undress;
using core::UserAction;
using events::CurrentEvents;
using log::kTarget;

// How many acts that remain clothed `worn_before` reads back through.
constexpr std::size_t ACTS_BACK = 3;

// `action` when it is a passion act; null for any other.
const UserAction* act_of(const std::optional<UserAction>& action) {
  if (!action || !std::holds_alternative<UserAction::SexTogether>(action->value)) {
    return nullptr;
  }
  return &*action;
}

bool keeps_clothes_on(const std::optional<UserAction>& action) {
  const UserAction* const act = act_of(action);
  if (act == nullptr) {
    return false;
  }
  const auto& remain = std::get<UserAction::SexTogether>(act->value).remain_clothing;
  const auto* const flag = std::get_if<core::RemainClothing::Flag>(&remain.value);
  return flag != nullptr && flag->_0;
}

// What the picture of the act shows, the defaults for an action that is none.
prompt::Intimacy intimacy_of(const TurnAction& turn, std::optional<std::string_view> had_on,
                             std::optional<routes::UserGender> user_gender,
                             prompt::Wearer persona) {
  return prompt::intimacy(act_of(turn.action), turn.fkk, had_on, user_gender, persona);
}

// The name of the act; none for an action that is none.
std::optional<std::string> name_of(const TurnAction& turn) {
  const UserAction* const act = act_of(turn.action);
  return act == nullptr ? std::nullopt : core::together_text(*act);
}

// The action on the user's message `message_id`, the one a together row points at, and its `fkk`.
asio::awaitable<TurnAction> stored_action(store::Pool pool, core::Uuid message_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto read = co_await events::action_of(pool, message_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!read) {
    log::warn(kTarget, std::format("image-compose: passion act read failed: {} message_id={}",
                                   store::to_string(read.error()), message_id.to_string()));
    co_return TurnAction{};
  }
  if (!*read) {
    co_return TurnAction{};
  }
  core::Value meta = core::Value::object();
  meta["action"] = **read;
  co_return TurnAction{
      .action = prompt::action_from_metadata(&meta),
      .fkk = core::stored_fkk(**read),
  };
}

// `stored_action` of the message a row points at; no action for a row that points at none.
asio::awaitable<TurnAction> asked_action(store::Pool pool, std::optional<core::Uuid> message_id) {
  if (!message_id) {
    co_return TurnAction{};
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await stored_action(pool, *message_id);
}

// The events under way when the user's message `asked` was sent, without her cycle; none without a
// message.
asio::awaitable<std::optional<CurrentEvents>> events_at(store::Pool pool, core::Uuid instance_id,
                                                        std::optional<core::Uuid> asked) {
  if (!asked) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto read = co_await events::current(pool, instance_id, asked, core::utc_now(), std::nullopt);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!read) {
    log::warn(kTarget,
              std::format("image-compose: event read failed: {} instance_id={} message_id={}",
                          store::to_string(read.error()), instance_id.to_string(),
                          asked->to_string()));
    co_return std::nullopt;
  }
  co_return std::move(*read);
}

// Whether she has had an event of a sex kind, with `by` one started by that moment.
asio::awaitable<std::expected<bool, store::Error>>
ever_had(store::Pool pool, core::Uuid instance_id, std::optional<core::Timestamp> by) {
  std::vector<EventKind> kinds(core::EventKind_SEX.begin(), core::EventKind_SEX.end());
  return by ? events::ever_by(std::move(pool), instance_id, std::move(kinds), *by)
            : events::ever(std::move(pool), instance_id, std::move(kinds));
}

// `water_clothing_for`, by her history as it stood at `by` when one is given.
asio::awaitable<std::optional<WaterDress>>
water_clothing_at(store::Pool pool, core::Uuid instance_id, std::optional<EventKind> foreground,
                  std::optional<core::Uuid> placing, std::optional<Undress> undress,
                  prompt::WaterWear wear, std::optional<core::Timestamp> by) {
  if (undress == Undress::Naked) {
    co_return WaterDress{.clothing = std::string(prompt::NOTHING_ON), .wear = std::nullopt};
  }
  if (placing) {
    wear.coin = (placing->as_bytes().back() & 1U) == 1U;
  }
  if (foreground && placing) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto kept = co_await wardrobe::inherited(pool, instance_id, *foreground, *placing);
    if (kept) {
      co_return WaterDress{.clothing = std::move(kept->clothing), .wear = std::move(kept->wear)};
    }
  }
  if (wear.virginity_matters(foreground)) {
    wear = co_await narrow_virginity(pool, instance_id, wear, by);
  }
  const auto line = prompt::water_clothing(foreground, wear);
  if (!line) {
    co_return std::nullopt;
  }
  co_return WaterDress{.clothing = std::string(*line), .wear = std::nullopt};
}

// What she was shown wearing in the state `at` holds, the events under way at the user's message
// that asked for an act that remains clothed. By the foreground there:
//
// - none, or a kind the engine does not dress: `stored`, when it was inside the window then;
// - a kind the engine dresses, or the user's `fkk` leaves naked: that event's line, by her history
//   as it stood then;
// - either of those half undone, when the event half undresses her;
// - a passion act that does not remain clothed: her side of it;
// - one that does: what that act showed her in, read the same way at its message, half undone when
//   it carried `fkk`, through `ACTS_BACK` such acts at most.
//
// The coat she was shown in is part of it, and is carried through an act that kept her line until a
// strip she accepted during that act. None when nothing is known, which is nothing known to the act
// after it too.
asio::awaitable<std::optional<std::string>>
worn_before(store::Pool pool, core::Uuid instance_id, CurrentEvents at,
            std::optional<turn::Worn> stored, std::optional<routes::UserGender> user_gender,
            prompt::WaterWear wear) {
  // An act that remained clothed: its `fkk`, when its event began, and the message read after it.
  struct Kept {
    bool fkk;
    core::Timestamp began;
    core::Timestamp by;
  };
  // Newest first.
  std::vector<Kept> kept;
  std::optional<std::string> had_on;
  while (true) {
    auto had = stored ? stored->at(at.at) : std::nullopt;
    if (!at.foreground) {
      had_on = std::move(had);
      break;
    }
    const EventKind kind = at.foreground->kind;
    const std::optional<core::Uuid> asked = at.foreground->message_id;
    const core::Timestamp began = at.foreground->started_at;
    if (kind != EventKind::HavingSexTogether) {
      const std::optional<Undress> undress = wear.undress(kind, at.foreground->fkk);
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
      // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      auto dress = co_await water_clothing_at(pool, instance_id, kind, asked, undress, wear, at.at);
      std::optional<std::string> line;
      if (dress) {
        line = std::move(dress->clothing);
      }
      line = co_await coat_over(pool, instance_id, std::move(line),
                                Began{.kind = kind, .at = began}, wear.cold, at.at, false);
      had_on = line ? std::move(line) : std::move(had);
      if (undress == Undress::Half) {
        had_on = prompt::half_over(had_on);
      }
      break;
    }
    const TurnAction act = co_await asked_action(pool, asked);
    if (!keeps_clothes_on(act.action)) {
      auto shown = intimacy_of(act, std::nullopt, user_gender, wear.wearer);
      had_on = co_await coat_over(pool, instance_id, std::move(shown.her_clothing),
                                  Began{.kind = kind, .at = began}, wear.cold, at.at, false);
      break;
    }
    if (kept.size() == ACTS_BACK) {
      break;
    }
    kept.push_back({.fkk = act.fkk, .began = began, .by = at.at});
    auto earlier = co_await events_at(pool, instance_id, asked);
    if (!earlier) {
      break;
    }
    at = std::move(*earlier);
  }
  for (const Kept& act : kept | std::views::reverse) {
    if (act.fkk) {
      had_on = prompt::half_over(had_on);
    }
    had_on = co_await coat_off(pool, instance_id, std::move(had_on), act.began, act.by, false);
  }
  co_return had_on;
}

} // namespace

PictureKinds picture_kinds(const CurrentEvents& current, std::optional<prompt::Doing> starting,
                           bool romance_compatible) {
  PictureKinds out;
  if (current.background) {
    out.background = current.background->kind;
  }
  if (current.cycle) {
    out.cycle = current.cycle->kind;
  }
  if (current.foreground) {
    const auto& event = *current.foreground;
    out.foreground = prompt::Doing{
        .kind = event.kind,
        .text = event.text,
        .undress = core::undressed_by_fkk(event.kind, event.fkk, romance_compatible),
    };
  }
  if (starting) {
    switch (core::slot(starting->kind)) {
    case core::Slot::Background:
      out.background = starting->kind;
      break;
    case core::Slot::Cycle:
      out.cycle = starting->kind;
      break;
    case core::Slot::Foreground:
      out.foreground = starting;
      break;
    }
  }
  return out;
}

std::optional<core::Undress> foreground_undress(const CurrentEvents& current,
                                                bool romance_compatible, core::Taste decorum) {
  return shown_undress(picture_kinds(current, std::nullopt, romance_compatible).foreground,
                       decorum);
}

std::optional<core::Undress> shown_undress(const std::optional<prompt::Doing>& foreground,
                                           core::Taste decorum) {
  if (!foreground) {
    return std::nullopt;
  }
  return foreground->undress ? foreground->undress
                             : core::dressing_undress(foreground->kind, decorum);
}

std::optional<std::string> picture_state_of(const CurrentEvents& current,
                                            std::optional<prompt::Doing> starting,
                                            bool romance_compatible) {
  const PictureKinds kinds = picture_kinds(current, starting, romance_compatible);
  return prompt::current_state(kinds.background, kinds.cycle, kinds.foreground);
}

bool starts_event(const std::optional<NamedEvent>& placed,
                  const std::optional<NamedEvent>& under_way) {
  return placed && under_way != placed;
}

asio::awaitable<std::optional<NamedEvent>> under_way(store::Pool pool, CurrentEvents current,
                                                     EventKind kind) {
  const core::Slot slot = core::slot(kind);
  if (slot == core::Slot::Cycle) {
    if (!current.cycle) {
      co_return std::nullopt;
    }
    co_return NamedEvent{.kind = current.cycle->kind, .words = std::nullopt};
  }
  const auto& held = slot == core::Slot::Background ? current.background : current.foreground;
  if (!held) {
    co_return std::nullopt;
  }
  if (held->kind != EventKind::HavingSexTogether || kind != EventKind::HavingSexTogether) {
    co_return NamedEvent{.kind = held->kind, .words = held->text};
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const TurnAction asked = co_await asked_action(pool, held->message_id);
  co_return NamedEvent{.kind = held->kind, .words = name_of(asked)};
}

std::optional<std::string_view> partner_gender_of(const CurrentEvents& current,
                                                  std::optional<EventKind> starting,
                                                  std::optional<routes::UserGender> gender) {
  // Only the kinds are read, so the compatibility that words `fkk` does not matter.
  const PictureKinds kinds = picture_kinds(
      current, starting ? std::optional(prompt::Doing{.kind = *starting}) : std::nullopt, false);
  const bool shared = (kinds.background && core::is_shared(*kinds.background)) ||
                      (kinds.foreground && core::is_shared(kinds.foreground->kind));
  return gender && shared ? std::optional(routes::zh(*gender)) : std::nullopt;
}

asio::awaitable<std::optional<WaterDress>>
water_clothing_for(store::Pool pool, core::Uuid instance_id, std::optional<EventKind> foreground,
                   std::optional<core::Uuid> placing, std::optional<Undress> undress,
                   prompt::WaterWear wear) {
  return water_clothing_at(std::move(pool), instance_id, foreground, placing, undress, wear,
                           std::nullopt);
}

asio::awaitable<prompt::WaterWear> narrow_virginity(store::Pool pool, core::Uuid instance_id,
                                                    prompt::WaterWear wear,
                                                    std::optional<core::Timestamp> by) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto had_sex = co_await ever_had(pool, instance_id, by);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (had_sex) {
    wear.virgin = !*had_sex;
  } else {
    log::warn(kTarget, std::format("image-compose: sex history read failed: {} instance_id={}",
                                   store::to_string(had_sex.error()), instance_id.to_string()));
  }
  co_return wear;
}

asio::awaitable<std::optional<std::string>> coat_over(store::Pool pool, core::Uuid instance_id,
                                                      std::optional<std::string> line,
                                                      std::optional<Began> foreground, bool cold,
                                                      core::Timestamp by, bool stripped_now) {
  if (!line || !foreground || !prompt::coat_applies(*line, foreground->kind, cold)) {
    co_return line;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await coat_off(pool, instance_id, std::string(prompt::COAT_LINE), foreground->at, by,
                              stripped_now);
}

asio::awaitable<std::optional<std::string>> coat_off(store::Pool pool, core::Uuid instance_id,
                                                     std::optional<std::string> line,
                                                     std::optional<core::Timestamp> since,
                                                     core::Timestamp by, bool stripped_now) {
  if (line != prompt::COAT_LINE) {
    co_return line;
  }
  if (stripped_now) {
    co_return std::string(prompt::NOTHING_ON);
  }
  if (!since) {
    co_return line;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto stripped =
      co_await store::repo::chat::strip_accepted_between(pool, instance_id, *since, by);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!stripped) {
    log::warn(kTarget, std::format("coat: strip read failed: {} instance_id={}",
                                   store::to_string(stripped.error()), instance_id.to_string()));
    co_return line;
  }
  if (*stripped) {
    co_return std::string(prompt::NOTHING_ON);
  }
  co_return line;
}

asio::awaitable<std::optional<PassionScene>>
passion_scene(store::Pool pool, core::Uuid instance_id, CurrentEvents current,
              std::optional<EventKind> placed, TurnAction act,
              std::optional<routes::UserGender> user_gender, std::optional<turn::Worn> stored,
              prompt::WaterWear wear) {
  // Only the kind is read, so the compatibility that words `fkk` does not matter.
  const PictureKinds kinds = picture_kinds(
      current, placed ? std::optional(prompt::Doing{.kind = *placed}) : std::nullopt, false);
  if (!kinds.foreground || kinds.foreground->kind != EventKind::HavingSexTogether) {
    co_return std::nullopt;
  }
  const bool placing = placed == EventKind::HavingSexTogether;
  std::optional<core::Uuid> asked;
  if (!placing && current.foreground) {
    asked = current.foreground->message_id;
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    act = co_await asked_action(pool, asked);
  }
  std::optional<std::string> had_on;
  if (keeps_clothes_on(act.action)) {
    std::optional<CurrentEvents> before;
    if (placing) {
      before = std::move(current);
    } else {
      before = co_await events_at(pool, instance_id, asked);
    }
    if (before) {
      had_on = co_await worn_before(pool, instance_id, std::move(*before), std::move(stored),
                                    user_gender, wear);
    }
  }
  co_return PassionScene{
      .intimacy = intimacy_of(act, had_on, user_gender, wear.wearer),
      .name = name_of(act),
  };
}

PictureState PictureState::clothes_free() const {
  PictureState out = *this;
  out.clothing_override = std::string(prompt::NOTHING_ON);
  out.wear = std::nullopt;
  out.undress = std::nullopt;
  return out;
}

asio::awaitable<PictureState>
state_for_picture(store::Pool pool, core::Uuid instance_id, std::optional<core::Uuid> at_message,
                  core::Timestamp now, std::optional<EventKind> starting,
                  std::optional<core::Health> period, prompt::WaterWear wear) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto read = co_await events::current(pool, instance_id, at_message, now, period);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!read) {
    log::warn(kTarget, std::format("image-compose: event read failed: {} instance_id={}",
                                   store::to_string(read.error()), instance_id.to_string()));
  }
  const CurrentEvents current = read ? std::move(*read) : CurrentEvents::none(now);
  const PictureKinds kinds = picture_kinds(
      current, starting ? std::optional(prompt::Doing{.kind = *starting}) : std::nullopt,
      wear.romance_compatible);

  PictureState out;
  out.state = prompt::current_state(kinds.background, kinds.cycle, kinds.foreground);
  out.undress = shown_undress(kinds.foreground, wear.decorum);
  if (kinds.foreground) {
    out.foreground = kinds.foreground->kind;
  }
  std::optional<core::Uuid> placing;
  std::optional<Began> began;
  if (starting && core::slot(*starting) == core::Slot::Foreground) {
    began = Began{.kind = *starting, .at = now};
  } else if (current.foreground) {
    placing = current.foreground->message_id;
    began = Began{.kind = current.foreground->kind, .at = current.foreground->started_at};
  }
  auto dress =
      co_await water_clothing_for(pool, instance_id, out.foreground, placing, out.undress, wear);
  std::optional<std::string> line;
  if (dress) {
    line = std::move(dress->clothing);
    out.wear = std::move(dress->wear);
  }
  out.clothing_override =
      co_await coat_over(pool, instance_id, std::move(line), began, wear.cold, now, false);
  co_return out;
}

} // namespace eros::server::pipeline
