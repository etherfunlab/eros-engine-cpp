// SPDX-License-Identifier: MIT
#include "eros/core/needs.hpp"

#include "needs_internal.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/numeric.hpp"
#include "eros/core/types_fwd.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <variant>

namespace eros::core {

namespace {

using detail::Fields;
using detail::read_struct;

constexpr auto NEED_LEVEL_WIRE = std::to_array<Wire<NeedLevel>>({
    {NeedLevel::Low, "low"},
    {NeedLevel::Mid, "mid"},
    {NeedLevel::High, "high"},
});

using Settle = std::pair<NeedLevel, double>;

// Where each need settles with time, and the hours one step takes (§3.2).
constexpr Settle SOCIAL_DRIFT{NeedLevel::High, 12.0};
constexpr Settle EMOTIONAL_DRIFT{NeedLevel::Mid, 12.0};
constexpr Settle OUTING_DRIFT{NeedLevel::Mid, 8.0};

std::int8_t rank(NeedLevel level) {
  switch (level) {
  case NeedLevel::Low:
    return 0;
  case NeedLevel::Mid:
    return 1;
  case NeedLevel::High:
    return 2;
  }
  throw std::logic_error("enumerator out of range");
}

NeedLevel NeedLevel_from_rank(std::int8_t level_rank) {
  if (level_rank <= 0) {
    return NeedLevel::Low;
  }
  if (level_rank == 1) {
    return NeedLevel::Mid;
  }
  return NeedLevel::High;
}

// One level toward `rest` for every full `period` hours, stopping there.
NeedLevel drift(NeedLevel level, const Settle& target, double hours) {
  const auto& [rest, period] = target;
  if (hours <= 0.0) {
    return level;
  }
  // `as` saturates, so a huge or NaN span cannot overflow.
  const auto steps = saturating_cast<std::int8_t>(std::floor(hours / period));
  const std::int8_t from = rank(level);
  const std::int8_t to = rank(rest);
  std::int8_t moved = 0;
  if (from < to) {
    moved = static_cast<std::int8_t>(from + std::min(steps, static_cast<std::int8_t>(to - from)));
  } else {
    moved = static_cast<std::int8_t>(from - std::min(steps, static_cast<std::int8_t>(from - to)));
  }
  return NeedLevel_from_rank(moved);
}

// Hours after the rating at which one need, rated `hours` ago, takes its next step; nullopt once it
// is at rest.
std::optional<double> next_step(NeedLevel level, const Settle& target, double hours) {
  const auto& [rest, period] = target;
  if (drift(level, target, hours) == rest) {
    return std::nullopt;
  }
  const double done = std::floor(std::fmax(hours, 0.0) / period);
  return (done + 1.0) * period;
}

// `base` moved `by` levels, stopping at the ends; `rest` when the item does not move this need at
// all.
NeedLevel step(NeedLevel base, NeedLevel rest, std::int8_t by) {
  if (by == 0) {
    return rest;
  }
  return NeedLevel_from_rank(static_cast<std::int8_t>(rank(base) + by));
}

} // namespace

void to_json(Json& j, NeedLevel value) { enum_to_json(j, value, NEED_LEVEL_WIRE); }
void from_json(const Json& j, NeedLevel& value) { enum_from_json(j, value, NEED_LEVEL_WIRE); }
NeedLevel read_need_level(json::JsonReader& reader) {
  return json::read_unit_enum(reader, NEED_LEVEL_WIRE);
}

void to_json(Json& j, const Needs& value) {
  j = Json::object();
  j["social"] = value.social;
  j["emotional"] = value.emotional;
  j["outing"] = value.outing;
  j["indulgence"] = value.indulgence;
}

void from_json(const Json& j, Needs& value) {
  value = read_struct(j, [](Fields& fields) {
    return Needs{
        .social = fields.required<NeedLevel>("social"),
        .emotional = fields.required<NeedLevel>("emotional"),
        .outing = fields.defaulted<NeedLevel>("outing", NeedLevel::Mid),
        .indulgence = fields.defaulted<NeedLevel>("indulgence", NeedLevel::Mid),
    };
  });
}

std::size_t Habits::count_true() const {
  const std::array<std::optional<bool>, 12> keys{
      smoking, alcoholic, drug,   coffee, gluttony, sugar,
      salty,   spicy,     hotpot, ice,    milk_tea, cooking,
  };
  return static_cast<std::size_t>(std::ranges::count(keys, std::optional<bool>{true}));
}

std::optional<bool> Habits::uses(GivenItem item) const {
  switch (item) {
  case GivenItem::Cigarette:
    return smoking;
  case GivenItem::Alcohol:
    return alcoholic;
  case GivenItem::Herb:
    return drug;
  case GivenItem::Coffee:
    return coffee;
  case GivenItem::Cuisine:
    return gluttony;
  case GivenItem::Dessert:
    return sugar;
  case GivenItem::IceTreat:
    return ice;
  case GivenItem::MilkTea:
    return milk_tea;
  default:
    return std::nullopt;
  }
}

bool Habits::rolls_on(GivenItem item) const {
  return uses(item) == std::optional<bool>{false} ||
         (diet == std::optional<bool>{true} &&
          (item == GivenItem::Food || item == GivenItem::Cuisine || item == GivenItem::Dessert ||
           item == GivenItem::IceTreat));
}

bool Habits::rolls_on_action(const UserAction& action) const {
  if (std::holds_alternative<UserAction::HotpotTogether>(action.value)) {
    return hotpot == std::optional<bool>{false} || diet == std::optional<bool>{true};
  }
  if (std::holds_alternative<UserAction::CookTogether>(action.value)) {
    return cooking == std::optional<bool>{false} || diet == std::optional<bool>{true};
  }
  const auto taken = consumed(action);
  return taken && rolls_on(taken->first);
}

std::pair<NeedLevel, double> indulgence_drift(Habits habits) {
  switch (habits.count_true()) {
  case 0:
    return {NeedLevel::Mid, 8.0};
  case 1:
    return {NeedLevel::High, 12.0};
  case 2:
    return {NeedLevel::High, 8.0};
  default:
    return {NeedLevel::High, 4.0};
  }
}

Needs carried(Needs rated, double hours, Habits habits) {
  return Needs{
      .social = drift(rated.social, SOCIAL_DRIFT, hours),
      .emotional = drift(rated.emotional, EMOTIONAL_DRIFT, hours),
      .outing = drift(rated.outing, OUTING_DRIFT, hours),
      .indulgence = drift(rated.indulgence, indulgence_drift(habits), hours),
  };
}

std::optional<double> next_change(Needs rated, double hours, Habits habits) {
  const std::array<std::optional<double>, 4> steps{
      next_step(rated.social, SOCIAL_DRIFT, hours),
      next_step(rated.emotional, EMOTIONAL_DRIFT, hours),
      next_step(rated.outing, OUTING_DRIFT, hours),
      next_step(rated.indulgence, indulgence_drift(habits), hours),
  };
  std::optional<double> earliest;
  for (const std::optional<double>& candidate : steps) {
    if (candidate && (!earliest || std::strong_order(*candidate, *earliest) < 0)) {
      earliest = candidate;
    }
  }
  return earliest;
}

std::optional<std::pair<std::int8_t, std::int8_t>> give_move(GivenItem item) {
  switch (item) {
  case GivenItem::Cigarette:
  case GivenItem::Alcohol:
  case GivenItem::Herb:
  case GivenItem::Cuisine:
  case GivenItem::Dessert:
  case GivenItem::IceTreat:
    return std::pair<std::int8_t, std::int8_t>{1, 1};
  case GivenItem::Medicine:
  case GivenItem::Coffee:
    return std::pair<std::int8_t, std::int8_t>{-1, -1};
  default:
    return std::nullopt;
  }
}

std::optional<Needs> after_give(std::optional<Needs> baseline, std::optional<Needs> judged,
                                GivenItem item) {
  const auto moves = give_move(item);
  if (!baseline || !moves) {
    return judged;
  }
  const Needs base = *baseline;
  const auto [s, i] = *moves;
  const Needs rest = judged.value_or(base);
  return Needs{
      .social = step(base.social, rest.social, s),
      .emotional = rest.emotional,
      .outing = rest.outing,
      .indulgence = step(base.indulgence, rest.indulgence, i),
  };
}

} // namespace eros::core
