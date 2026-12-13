// SPDX-License-Identifier: MIT
#include "eros/core/effects.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::core {

namespace {

using detail::put_optional;
using detail::read_optional;
using detail::read_required;
using detail::require_object;

using Row = std::span<const std::uint8_t>;

template <std::uint8_t... Levels>
constexpr std::array<std::uint8_t, sizeof...(Levels)> ROW_LEVELS{Levels...};

template <std::uint8_t... Levels> constexpr Row row() { return Row{ROW_LEVELS<Levels...>}; }

// Levels by step for quantities 1-5, one row per quantity, by shape.
constexpr std::array<Row, MAX_STEPS> FRONT{
    row<3>(), row<3, 1>(), row<3, 2, 1>(), row<3, 2, 2, 1>(), row<3, 3, 2, 2, 1>(),
};
constexpr std::array<Row, MAX_STEPS> BACK{
    row<1>(), row<1, 3>(), row<1, 2, 3>(), row<1, 2, 2, 3>(), row<1, 2, 2, 3, 3>(),
};
constexpr std::array<Row, MAX_STEPS> MIDDLE{
    row<3>(), row<3, 3>(), row<1, 3, 1>(), row<1, 3, 3, 1>(), row<1, 2, 3, 2, 1>(),
};
// A quantity above 5: the only rows that reach level 4.
constexpr Row FRONT_HEAVY = row<4, 3, 3, 2, 1>();
constexpr Row BACK_HEAVY = row<1, 2, 3, 4, 4>();
constexpr Row MIDDLE_HEAVY = row<1, 3, 4, 2, 1>();

// How an effect runs over its turns.
enum class Shape : std::uint8_t {
  // Strongest at first, then fades.
  Front,
  // Builds up and ends at its peak.
  Back,
  // Rises, peaks, fades.
  Middle,
};

// The curve shape of a consumable; nullopt for a valuable, which does not linger.
std::optional<Shape> shape(GivenItem item) {
  switch (item) {
  case GivenItem::Cigarette:
  case GivenItem::Food:
  case GivenItem::SoftDrink:
  case GivenItem::Tea:
  case GivenItem::Cuisine:
  case GivenItem::Dessert:
  case GivenItem::Soup:
  case GivenItem::IceTreat:
  case GivenItem::MilkTea:
    return Shape::Front;
  case GivenItem::Alcohol:
    return Shape::Back;
  case GivenItem::Medicine:
  case GivenItem::Coffee:
  case GivenItem::Herb:
    return Shape::Middle;
  case GivenItem::Watch:
  case GivenItem::Gem:
  case GivenItem::Gold:
  case GivenItem::Camera:
  case GivenItem::Cash:
  case GivenItem::Antique:
  case GivenItem::Artwork:
  case GivenItem::Handmade:
  case GivenItem::CreditCard:
  case GivenItem::Flower:
  case GivenItem::Jewelry:
  case GivenItem::Car:
  case GivenItem::Motorcycle:
  case GivenItem::Boat:
  case GivenItem::Horse:
  case GivenItem::Bicycle:
  case GivenItem::SportsCar:
  case GivenItem::OffRoadVehicle:
  case GivenItem::Truck:
  case GivenItem::Necklace:
  case GivenItem::Handbag:
  case GivenItem::Book:
  case GivenItem::Knife:
  case GivenItem::Gun:
  case GivenItem::Instrument:
  case GivenItem::Cassette:
  case GivenItem::Cd:
  case GivenItem::Vinyl:
  case GivenItem::Shoes:
    return std::nullopt;
  }
  throw std::logic_error("enumerator out of range");
}

// The rows for quantities 1-5 and the row above 5, of a shape.
struct Rows {
  const std::array<Row, MAX_STEPS>& rows;
  Row heavy;
};

Rows rows_of(Shape kind) {
  switch (kind) {
  case Shape::Front:
    return {.rows = FRONT, .heavy = FRONT_HEAVY};
  case Shape::Back:
    return {.rows = BACK, .heavy = BACK_HEAVY};
  case Shape::Middle:
    return {.rows = MIDDLE, .heavy = MIDDLE_HEAVY};
  }
  throw std::logic_error("enumerator out of range");
}

template <class E> using Wire = std::pair<E, std::string_view>;

constexpr auto EFFECT_PHASE_WIRE = std::to_array<Wire<EffectPhase>>({
    {EffectPhase::Rising, "rising"},
    {EffectPhase::Peak, "peak"},
    {EffectPhase::Fading, "fading"},
});

// The direction of step index `i` (0-based) on `row`: at the row's maximum it is the peak, before
// the first maximum it rises, after it it fades.
EffectPhase phase(Row row, std::size_t i) {
  const auto top = std::ranges::max_element(row);
  const std::uint8_t peak = top == row.end() ? 0 : *top;
  const auto found = std::ranges::find(row, peak);
  const std::size_t first = found == row.end() ? 0 : static_cast<std::size_t>(found - row.begin());
  if (row[i] == peak) {
    return EffectPhase::Peak;
  }
  if (i < first) {
    return EffectPhase::Rising;
  }
  return EffectPhase::Fading;
}

} // namespace

bool is_valuable(GivenItem item) { return shape(item) == std::nullopt; }

void to_json(Json& j, EffectPhase value) { enum_to_json(j, value, EFFECT_PHASE_WIRE); }
void from_json(const Json& j, EffectPhase& value) { enum_from_json(j, value, EFFECT_PHASE_WIRE); }

void to_json(Json& j, const ActiveEffect& value) {
  j = Json::object();
  j["item"] = value.item;
  put_optional(j, "name", value.name);
  j["quantity"] = value.quantity;
  j["level"] = value.level;
  j["phase"] = value.phase;
  j["step"] = value.step;
  j["steps"] = value.steps;
}

void from_json(const Json& j, ActiveEffect& value) {
  require_object(j);
  value = ActiveEffect{
      .item = read_required<GivenItem>(j, "item"),
      .name = read_optional<std::string>(j, "name"),
      .quantity = read_required<std::uint8_t>(j, "quantity"),
      .level = read_required<std::uint8_t>(j, "level"),
      .phase = read_required<EffectPhase>(j, "phase"),
      .step = read_required<std::uint8_t>(j, "step"),
      .steps = read_required<std::uint8_t>(j, "steps"),
  };
}

Row curve(GivenItem item, std::uint8_t quantity) {
  const std::optional<Shape> kind = shape(item);
  if (!kind) {
    return Row{};
  }
  const auto [rows, heavy] = rows_of(*kind);
  if (quantity == 0) {
    return Row{};
  }
  if (quantity <= 5) {
    return rows[static_cast<std::size_t>(quantity) - 1];
  }
  return heavy;
}

std::vector<ActiveEffect> active_effects(std::span<const std::optional<UserAction>> prior) {
  std::vector<ActiveEffect> out;
  for (std::size_t i = 0; i < prior.size(); ++i) {
    const std::optional<UserAction>& action = prior[i];
    if (!action) {
      continue;
    }
    const auto taken = consumed(*action);
    if (!taken) {
      continue;
    }
    const auto& [item, quantity] = *taken;
    std::optional<std::string> name;
    if (const auto* give = std::get_if<UserAction::Give>(&action->value)) {
      name = give->name;
    }
    const Row row = curve(item, quantity);
    if (i >= row.size()) {
      continue;
    }
    const std::uint8_t level = row[i];
    out.push_back(ActiveEffect{
        .item = item,
        .name = std::move(name),
        .quantity = quantity,
        .level = level,
        .phase = phase(row, i),
        .step = static_cast<std::uint8_t>(i + 1),
        .steps = static_cast<std::uint8_t>(row.size()),
    });
  }
  return out;
}

} // namespace eros::core
