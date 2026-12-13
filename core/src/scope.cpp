// SPDX-License-Identifier: MIT
#include "eros/core/scope.hpp"

#include "text_internal.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/numeric.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace eros::core {

namespace {

using detail::Fields;
using detail::read_struct;
using detail::trim;

constexpr auto MEMORY_SCOPE_WIRE = std::to_array<Wire<MemoryScope>>({
    {MemoryScope::Full, "full"},
    {MemoryScope::NeutralAndRelationship, "neutral_and_relationship"},
    {MemoryScope::RelationshipOnly, "relationship_only"},
    {MemoryScope::NeutralOnly, "neutral_only"},
    {MemoryScope::InsightsOnly, "insights_only"},
    {MemoryScope::None, "none"},
});

constexpr auto AFFINITY_AXIS_WIRE = std::to_array<Wire<AffinityAxis>>({
    {AffinityAxis::Warmth, "warmth"},
    {AffinityAxis::Trust, "trust"},
    {AffinityAxis::Intrigue, "intrigue"},
    {AffinityAxis::Intimacy, "intimacy"},
    {AffinityAxis::Patience, "patience"},
    {AffinityAxis::Tension, "tension"},
});

// The memory layers carry no field to route by line, so they read the higher of the two tiers.
std::uint8_t higher_tier(const RecallGate& gate) {
  return std::max(gate.bond_tier, gate.chem_tier);
}

// `str::to_ascii_lowercase`: `A`..`Z` only; every other byte is kept.
std::string to_ascii_lowercase(std::string_view text) {
  std::string out{text};
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c + ('a' - 'A'));
    }
  }
  return out;
}

double clamp01(double x) { return std::clamp(x, 0.0, 1.0); }

} // namespace

void to_json(Json& j, MemoryScope value) { enum_to_json(j, value, MEMORY_SCOPE_WIRE); }
void from_json(const Json& j, MemoryScope& value) { enum_from_json(j, value, MEMORY_SCOPE_WIRE); }

std::tuple<InsightMode, bool, bool> resolve(MemoryScope self) {
  switch (self) {
  case MemoryScope::Full:
    return {InsightMode::Full, true, true};
  case MemoryScope::NeutralAndRelationship:
    return {InsightMode::Neutral, true, true};
  case MemoryScope::RelationshipOnly:
    return {InsightMode::Off, false, true};
  case MemoryScope::NeutralOnly:
    return {InsightMode::Neutral, false, false};
  case MemoryScope::InsightsOnly:
    return {InsightMode::Full, false, false};
  case MemoryScope::None:
    return {InsightMode::Off, false, false};
  }
  throw std::logic_error("enumerator out of range");
}

std::pair<AffinityLine, std::uint8_t> threshold(IntimateField self) {
  switch (self) {
  case IntimateField::LoveValues:
    return {AffinityLine::Chemistry, 2};
  case IntimateField::RelationshipHistory:
    return {AffinityLine::Chemistry, 3};
  case IntimateField::Kinks:
    return {AffinityLine::Chemistry, 4};
  case IntimateField::Interests:
    return {AffinityLine::Bond, 2};
  case IntimateField::EmotionalNeeds:
  case IntimateField::Family:
    return {AffinityLine::Bond, 3};
  case IntimateField::FinanceStatus:
  case IntimateField::MentalHealth:
    return {AffinityLine::Bond, 4};
  }
  throw std::logic_error("enumerator out of range");
}

std::optional<IntimateField> IntimateField_from_memory_domain(std::string_view domain) {
  const std::string folded = to_ascii_lowercase(trim(domain));
  if (folded == "sexuality" || folded == "kink") {
    return IntimateField::Kinks;
  }
  if (folded == "romance") {
    return IntimateField::LoveValues;
  }
  if (folded == "family") {
    return IntimateField::Family;
  }
  if (folded == "finance") {
    return IntimateField::FinanceStatus;
  }
  if (folded == "health" || folded == "mental_health") {
    return IntimateField::MentalHealth;
  }
  return std::nullopt;
}

RecallGate RecallGate::from_affinity(const Affinity& a) {
  return RecallGate{
      .bond_tier = a.bond_tier(),
      .chem_tier = a.chem_tier(),
  };
}

bool RecallGate::allows(IntimateField field) const {
  const auto [line, min] = threshold(field);
  switch (line) {
  case AffinityLine::Bond:
    return bond_tier >= min;
  case AffinityLine::Chemistry:
    return chem_tier >= min;
  }
  throw std::logic_error("enumerator out of range");
}

bool RecallGate::allows_memory_domain(std::optional<std::string_view> domain) const {
  const std::optional<IntimateField> field = domain.and_then(IntimateField_from_memory_domain);
  return !field.has_value() || allows(*field);
}

bool RecallGate::recalls_profile_layer() const { return higher_tier(*this) >= 2; }

std::int32_t RecallGate::profile_k(std::int32_t k) const {
  switch (higher_tier(*this)) {
  case 0:
  case 1:
    return 0;
  case 2:
    return wrapping_add(k, std::int32_t{1}) / 2;
  default:
    return k;
  }
}

std::int32_t RecallGate::relationship_k(std::int32_t k) const {
  return std::min(k, static_cast<std::int32_t>(higher_tier(*this)));
}

void to_json(Json& j, AffinityAxis value) { enum_to_json(j, value, AFFINITY_AXIS_WIRE); }
void from_json(const Json& j, AffinityAxis& value) { enum_from_json(j, value, AFFINITY_AXIS_WIRE); }

AffinityScope AffinityScope::none() {
  return AffinityScope{
      .warmth = false,
      .trust = false,
      .intrigue = false,
      .intimacy = false,
      .patience = false,
      .tension = false,
  };
}

AffinityScope AffinityScope::full() {
  return AffinityScope{
      .warmth = true,
      .trust = true,
      .intrigue = true,
      .intimacy = true,
      .patience = true,
      .tension = true,
  };
}

AffinityScope AffinityScope::bond() {
  return AffinityScope{
      .warmth = true,
      .trust = false,
      .intrigue = false,
      .intimacy = true,
      .patience = false,
      .tension = true,
  };
}

AffinityScope AffinityScope::chemistry() {
  return AffinityScope{
      .warmth = false,
      .trust = true,
      .intrigue = true,
      .intimacy = false,
      .patience = true,
      .tension = false,
  };
}

AffinityScope AffinityScope::from_axes(std::span<const AffinityAxis> axes) {
  AffinityScope s = none();
  for (const AffinityAxis a : axes) {
    switch (a) {
    case AffinityAxis::Warmth:
      s.warmth = true;
      continue;
    case AffinityAxis::Trust:
      s.trust = true;
      continue;
    case AffinityAxis::Intrigue:
      s.intrigue = true;
      continue;
    case AffinityAxis::Intimacy:
      s.intimacy = true;
      continue;
    case AffinityAxis::Patience:
      s.patience = true;
      continue;
    case AffinityAxis::Tension:
      s.tension = true;
      continue;
    }
    throw std::logic_error("enumerator out of range");
  }
  return s;
}

bool AffinityScope::any_bond_axis() const { return warmth || intimacy || tension; }

bool AffinityScope::any_chemistry_axis() const { return trust || intrigue || patience; }

bool AffinityScope::contains(AffinityAxis axis) const {
  switch (axis) {
  case AffinityAxis::Warmth:
    return warmth;
  case AffinityAxis::Trust:
    return trust;
  case AffinityAxis::Intrigue:
    return intrigue;
  case AffinityAxis::Intimacy:
    return intimacy;
  case AffinityAxis::Patience:
    return patience;
  case AffinityAxis::Tension:
    return tension;
  }
  throw std::logic_error("enumerator out of range");
}

bool AffinityScope::is_empty() const {
  return !(warmth || trust || intrigue || intimacy || patience || tension);
}

std::size_t AffinityScope::active_count() const {
  const std::array<bool, 6> flags{warmth, trust, intrigue, intimacy, patience, tension};
  return static_cast<std::size_t>(std::ranges::count(flags, true));
}

std::optional<double> AffinityScope::length_score(const Affinity& a) const {
  // warmth is 0..1 as of 4.0; the old (w+1)/2 shift would inflate this half by 0.25.
  const double warm01 = clamp01(a.warmth);
  const double bond = clamp01((warm01 + a.intimacy + a.tension) / 3.0);
  const double chemistry = clamp01((a.trust + a.intrigue + a.patience) / 3.0);
  const bool bond_active = warmth || intimacy || tension;
  const bool chem_active = trust || intrigue || patience;
  if (bond_active) {
    if (chem_active) {
      return (bond + chemistry) / 2.0;
    }
    return bond;
  }
  if (chem_active) {
    return chemistry;
  }
  return std::nullopt;
}

void to_json(Json& j, const AffinityScope& value) {
  j = Json::object();
  j["warmth"] = value.warmth;
  j["trust"] = value.trust;
  j["intrigue"] = value.intrigue;
  j["intimacy"] = value.intimacy;
  j["patience"] = value.patience;
  j["tension"] = value.tension;
}

void from_json(const Json& j, AffinityScope& value) {
  value = read_struct(j, [](Fields& fields) {
    return AffinityScope{
        .warmth = fields.required<bool>("warmth"),
        .trust = fields.required<bool>("trust"),
        .intrigue = fields.required<bool>("intrigue"),
        .intimacy = fields.required<bool>("intimacy"),
        .patience = fields.required<bool>("patience"),
        .tension = fields.required<bool>("tension"),
    };
  });
}

bool romance_compatible(AffinityScope affinity) { return affinity.any_chemistry_axis(); }

std::uint8_t PairRead::tier() const { return tier_index(chemistry); }

PairRead pair_read(AffinityScope affinity, double chemistry) {
  const bool compatible = romance_compatible(affinity);
  if (!compatible && tier_index(chemistry) == 5) {
    return PairRead{
        .compatible = true,
        .chemistry = tier_floor(3),
    };
  }
  return PairRead{
      .compatible = compatible,
      .chemistry = chemistry,
  };
}

} // namespace eros::core
