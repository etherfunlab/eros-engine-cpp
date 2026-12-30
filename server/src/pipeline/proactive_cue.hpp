// SPDX-License-Identifier: MIT
#pragma once

// Why the persona speaks first (upstream's `Occasion` and `LifeChoiceCue`, `pipeline/proactive.rs`)
// and the stage cue of each: the last `user` turn of the request her message is made from. A cue
// states a fact and carries no instruction, and is never stored.

#include "routes/companion_stream.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/time.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline::proactive {

using store::repo::life_choices::LifeChoiceKind;

// The cue of a greeting and of a `just_opened`, and the one of a `check_in`.
inline constexpr std::string_view OPEN_CUE = "（对方刚打开和你的聊天，还没说话。）";
inline constexpr std::string_view CHECK_IN_CUE =
    "（你还记挂着对方上次聊到的事，想关心一下后来怎么样了。对方刚打开和你的聊天，还没说话。）";

// One thing she says about a life choice. The ask is written with its choice row; every other cue
// is a plain proactive row.
struct LifeChoiceCue {
  // She asks. `anchor_seen` is the session's streak anchor the trigger judged by, which the write
  // checks is still current.
  struct Ask {
    LifeChoiceKind kind{};
    std::optional<core::Timestamp> anchor_seen;

    bool operator==(const Ask&) const = default;
  };
  // `travel_together` accepted: they are away together for `hours`.
  struct TravelAgreed {
    std::int64_t hours = 0;

    bool operator==(const TravelAgreed&) const = default;
  };
  // `bathe_together` accepted, and it turned out a shower; a bath is `Answered`.
  struct ShowerAgreed {
    bool operator==(const ShowerAgreed&) const = default;
  };
  // Any other answer.
  struct Answered {
    LifeChoiceKind kind{};
    bool accepted = false;

    bool operator==(const Answered&) const = default;
  };

  // A cue is any one of them. NOLINTNEXTLINE(google-explicit-constructor)
  template <class Cue> LifeChoiceCue(Cue cue) : value(cue) {}

  std::variant<Ask, TravelAgreed, ShowerAgreed, Answered> value;

  // The stage cue. Throws `std::logic_error` for a kind that is never asked or answered so.
  [[nodiscard]] std::string text() const;

  bool operator==(const LifeChoiceCue&) const = default;
};

// The holiday and the birthday are the engine's own call; the openers are named by the caller and
// carry its idempotency key. The alternatives are in the order of `routes::GreetingOccasion`.
struct Occasion {
  struct Holiday {
    core::NaiveDate local_date;
    std::vector<std::string> holidays;
  };
  // Her birthday, on her clock.
  struct Birthday {
    core::NaiveDate local_date;
  };
  struct FirstMeet {
    std::string open_key;
  };
  // `gap_days`: whole days since the session's latest user row.
  struct Returning {
    std::string open_key;
    std::int64_t gap_days = 0;
  };
  struct JustOpened {
    std::string open_key;
  };
  // She asks after what the user last talked about.
  struct CheckIn {
    std::string open_key;
  };
  // A life event she tells about: the caller's key, the kind and its drawn length.
  struct Event {
    std::string event_key;
    core::EventKind kind{};
    core::Duration lasts;
    // The background under way when it was drawn.
    std::optional<core::EventKind> background = std::nullopt;
    // Her period was under way when it was drawn.
    bool on_period = false;
    // The message carries her picture, composed with these.
    std::optional<routes::ImageReplyParams> image = std::nullopt;
    // What she wears, already validated.
    std::optional<std::string> outfit = std::nullopt;
  };
  // What she says about a life choice.
  struct LifeChoice {
    LifeChoiceCue cue;
  };
  // A cold war just started: she tells the user she does not want to talk nicely now.
  struct ColdWar {};

  // An occasion is any one of them. NOLINTNEXTLINE(google-explicit-constructor)
  template <class Why> Occasion(Why why) : value(std::move(why)) {}

  std::variant<Holiday, Birthday, FirstMeet, Returning, JustOpened, CheckIn, Event, LifeChoice,
               ColdWar>
      value;

  // Whether this message is one of the `erotic` tone's fixed moments: the `sudden_desire` message,
  // or her reply to an accepted `sleep_together` or `bathe_together` ask, a shower included.
  [[nodiscard]] bool erotic_moment() const;

  // The row's `metadata.proactive`.
  [[nodiscard]] std::string_view name() const;

  // The stage cue. An event's wording follows the session's intimacy `rung`, the persona's `traits`
  // and her `tip_personality`; one that is never told throws `std::logic_error`.
  [[nodiscard]] std::string cue(std::uint8_t rung, const core::PersonaTraits& traits,
                                std::optional<std::string_view> tip_personality) const;
};

// What she wears in an event's message: the request's outfit, except on a `strip`, where she has
// just taken it off.
std::optional<std::string> event_clothing(core::EventKind kind,
                                          const std::optional<std::string>& outfit);

} // namespace eros::server::pipeline::proactive
