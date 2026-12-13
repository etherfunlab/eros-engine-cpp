// SPDX-License-Identifier: MIT
#include "eros/core/relationship.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/time.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace eros::core {

namespace {

using detail::read_optional;
using detail::read_required;
using detail::require_object;

constexpr auto RELATIONSHIP_STATUS_WIRE = std::to_array<Wire<RelationshipStatus>>({
    {RelationshipStatus::None, "none"},
    {RelationshipStatus::Dating, "dating"},
    {RelationshipStatus::Partner, "partner"},
    {RelationshipStatus::Peer, "peer"},
    {RelationshipStatus::Fwb, "fwb"},
    {RelationshipStatus::Situationship, "situationship"},
    {RelationshipStatus::Engaged, "engaged"},
    {RelationshipStatus::Ex, "ex"},
});

using Cell = std::pair<std::string_view, std::string_view>;

// Rows are bond tiers -3, -2, 1..=5, columns chemistry tiers -2, 1..=5 (spec
// 2026-12-08-affinity-51-design.md §6). Tier -1 is nameless and has no row or column of its own.
// The cell at bond 1, chemistry 1 is empty: two strangers have no composed relation.
constexpr auto COMPOSED = std::to_array<std::array<Cell, 6>>({
    std::to_array<Cell>({
        {"estranged_couple", "怨偶"},
        {"arch_enemies", "宿敌"},
        {"dangerous_rivals", "危情宿敌"},
        {"love_hexed_enemies", "情蛊宿敌"},
        {"tormented_lovers", "孽侣"},
        {"life_and_death_foes", "生死冤家"},
    }),
    std::to_array<Cell>({
        {"rift_marred_pair", "嫌怨之交"},
        {"incompatible_company", "话不投机之人"},
        {"bantering_mock_foes", "打情骂俏之人"},
        {"fated_nemeses", "天生克星"},
        {"bickering_sweethearts", "欢喜冤家"},
        {"lifelong_exasperating_loves", "老冤家"},
    }),
    std::to_array<Cell>({
        {"one_meeting_grudge", "一面之怨"},
        {"", ""},
        {"flirtatious_stranger", "眉来眼去的人"},
        {"heady_stranger", "让你上头的陌生人"},
        {"fling", "露水情人"},
        {"love_at_first_sight", "一见倾心的人"},
    }),
    std::to_array<Cell>({
        {"piqued_friends", "薄怨之友"},
        {"casual_friend", "普通朋友"},
        {"flirtatious_buddy", "暧昧搭子"},
        {"cherished_crush", "心头好"},
        {"fast_burning_lover", "干柴烈火之人"},
        {"dizzying_blind_love", "神魂颠倒之人"},
    }),
    std::to_array<Cell>({
        {"resentful_close_friends", "怀怨故交"},
        {"best_buddy", "死党"},
        {"more_than_friends", "友达以上"},
        {"almost_lovers", "恋人未满"},
        {"fond_close_sweetheart", "两情相悦的人"},
        {"inseparable", "难分难舍的人"},
    }),
    std::to_array<Cell>({
        {"brooding_confidants", "耿耿于怀的知己"},
        {"kindred_spirit", "知音"},
        {"knowing_confidant", "心照不宣的知己"},
        {"smitten_confidant", "暗生情愫的知己"},
        {"heart_lover", "知心爱人"},
        {"beloved", "挚爱"},
    }),
    std::to_array<Cell>({
        {"aching_kindred_souls", "意难平的灵魂至交"},
        {"lifelong_kindred_spirit", "莫逆之交"},
        {"stirred_kindred", "动了心的灵魂之交"},
        {"platonic_love", "柏拉图式的爱人"},
        {"destined_lover", "灵犀恋人"},
        {"destined", "命中注定的人"},
    }),
});

// The ex relations: what the pair's two tiers add up to while the status is `ex` (spec
// 2026-12-10-break-up-chemistry-ex-relations-seven-actions-and-card-v1-6-2-worlds-design.md §3.1).
// Rows are the signed bond tier in three bands (-3 and -2; -1, 1 and 2; 3..=5), columns the signed
// chemistry tier in four (-2; -1 and 1; 2 and 3; 4 and 5). Every cell has a name.
constexpr auto EX_RELATIONS = std::to_array<std::array<Cell, 4>>({
    std::to_array<Cell>({
        {"severed_ex", "恩断义绝之人"},
        {"estranged_ex", "形同陌路之人"},
        {"ill_fated_ex", "孽缘未了之人"},
        {"love_hate_ex", "相爱相杀的旧人"},
    }),
    std::to_array<Cell>({
        {"bitter_ex", "不欢而散的旧人"},
        {"parted_ex", "一别两宽的故人"},
        {"lingering_ex", "藕断丝连的旧人"},
        {"rekindled_ex", "旧情复燃的人"},
    }),
    std::to_array<Cell>({
        {"entangled_ex", "剪不断理还乱的故人"},
        {"amicable_ex", "好聚好散的老友"},
        {"tender_ex", "余情未了的故人"},
        {"mending_ex", "只差破镜重圆的人"},
    }),
});

// Streak length that starts and ends a cold war and grounds a her-side break-up.
constexpr std::size_t STREAK = 3;
constexpr std::size_t RECENT_LOWEST = 5;

template <class Pred> bool newest_streak_all(std::span<const std::int16_t> levels, Pred pred) {
  return levels.size() >= STREAK && std::ranges::all_of(levels.first(STREAK), pred);
}

} // namespace

std::string_view as_str(RelationshipStatus self) {
  switch (self) {
  case RelationshipStatus::None:
    return "none";
  case RelationshipStatus::Dating:
    return "dating";
  case RelationshipStatus::Partner:
    return "partner";
  case RelationshipStatus::Peer:
    return "peer";
  case RelationshipStatus::Fwb:
    return "fwb";
  case RelationshipStatus::Situationship:
    return "situationship";
  case RelationshipStatus::Engaged:
    return "engaged";
  case RelationshipStatus::Ex:
    return "ex";
  }
  throw std::logic_error("enumerator out of range");
}

std::optional<RelationshipStatus> RelationshipStatus_parse(std::string_view s) {
  for (const RelationshipStatus v : RelationshipStatus_ALL) {
    if (as_str(v) == s) {
      return v;
    }
  }
  return std::nullopt;
}

bool is_breakable(RelationshipStatus self) {
  return self == RelationshipStatus::Dating || self == RelationshipStatus::Partner ||
         self == RelationshipStatus::Fwb || self == RelationshipStatus::Situationship ||
         self == RelationshipStatus::Engaged;
}

std::string_view zh(RelationshipStatus self) {
  switch (self) {
  case RelationshipStatus::None:
    return "未确定";
  case RelationshipStatus::Dating:
    return "伴侣";
  case RelationshipStatus::Partner:
    return "伙伴";
  case RelationshipStatus::Peer:
    return "同事";
  case RelationshipStatus::Fwb:
    return "床伴";
  case RelationshipStatus::Situationship:
    return "同事，私下在交往";
  case RelationshipStatus::Engaged:
    return "已订婚";
  case RelationshipStatus::Ex:
    return "前任";
  }
  throw std::logic_error("enumerator out of range");
}

void to_json(Json& j, RelationshipStatus value) {
  enum_to_json(j, value, RELATIONSHIP_STATUS_WIRE);
}

void from_json(const Json& j, RelationshipStatus& value) {
  enum_from_json(j, value, RELATIONSHIP_STATUS_WIRE);
}

bool Relationship::cold_war() const { return cold_war_since.has_value(); }

void to_json(Json& j, const Relationship& value) {
  j = Json::object();
  j["status"] = value.status;
  j["cold_war_since"] = value.cold_war_since;
}

void from_json(const Json& j, Relationship& value) {
  require_object(j);
  value = Relationship{
      .status = read_required<RelationshipStatus>(j, "status"),
      .cold_war_since = read_optional<Timestamp>(j, "cold_war_since"),
  };
}

bool asked_from(StatusAsk self, RelationshipStatus status) {
  using S = RelationshipStatus;
  switch (self) {
  case StatusAsk::Confess:
    return status == S::None || status == S::Ex || status == S::Partner || status == S::Peer;
  case StatusAsk::PartnerUp:
    return status == S::None || status == S::Ex || status == S::Peer;
  case StatusAsk::Propose:
    return status == S::Dating || status == S::Fwb || status == S::Situationship;
  case StatusAsk::BreakUp:
    return is_breakable(status);
  }
  throw std::logic_error("enumerator out of range");
}

std::optional<Relationship> settle(StatusAsk ask, Relationship from, bool accepted, Timestamp now) {
  using S = RelationshipStatus;
  if (!asked_from(ask, from.status)) {
    return std::nullopt;
  }
  S status = from.status;
  switch (ask) {
  case StatusAsk::Confess:
    if (accepted) {
      switch (from.status) {
      case S::Partner:
        status = S::Fwb;
        break;
      case S::Peer:
        status = S::Situationship;
        break;
      default:
        status = S::Dating;
        break;
      }
    }
    break;
  case StatusAsk::PartnerUp:
    status = accepted ? S::Partner : S::Peer;
    break;
  case StatusAsk::Propose:
    if (accepted) {
      status = S::Engaged;
    }
    break;
  case StatusAsk::BreakUp:
    if (accepted) {
      return Relationship{.status = S::Ex, .cold_war_since = std::nullopt};
    }
    return Relationship{
        .status = from.status,
        .cold_war_since = from.cold_war_since ? from.cold_war_since : std::optional<Timestamp>{now},
    };
  }
  return Relationship{.status = status, .cold_war_since = from.cold_war_since};
}

std::optional<ComposedRelation> composed_relation(std::int8_t bond_tier, std::int8_t chem_tier) {
  std::size_t row = 0;
  if (bond_tier <= -3) {
    row = 0;
  } else if (bond_tier == -2) {
    row = 1;
  } else {
    row = static_cast<std::size_t>(std::clamp<int>(bond_tier, 1, 5)) + 1;
  }
  std::size_t col = 0;
  if (chem_tier <= -2) {
    col = 0;
  } else {
    col = static_cast<std::size_t>(std::clamp<int>(chem_tier, 1, 5));
  }
  const auto& [key, zh] = COMPOSED[row][col];
  if (key.empty()) {
    return std::nullopt;
  }
  return ComposedRelation{.key = key, .zh = zh};
}

ComposedRelation ex_relation(std::int8_t bond_tier, std::int8_t chem_tier) {
  std::size_t row = 0;
  if (bond_tier <= -2) {
    row = 0;
  } else if (bond_tier <= 2) {
    row = 1;
  } else {
    row = 2;
  }
  std::size_t col = 0;
  if (chem_tier <= -2) {
    col = 0;
  } else if (chem_tier <= 1) {
    col = 1;
  } else if (chem_tier <= 3) {
    col = 2;
  } else {
    col = 3;
  }
  const auto& [key, zh] = EX_RELATIONS[row][col];
  return ComposedRelation{.key = key, .zh = zh};
}

std::optional<ComposedRelation> relation_name(RelationshipStatus status, std::int8_t bond_tier,
                                              std::int8_t chem_tier) {
  if (status == RelationshipStatus::Ex) {
    return ex_relation(bond_tier, chem_tier);
  }
  return composed_relation(bond_tier, chem_tier);
}

AffinityLine leading_line(const Affinity& a) {
  const std::uint8_t bond = a.bond_tier();
  const std::uint8_t chem = a.chem_tier();
  if (chem > bond || (chem == bond && a.chemistry_score() > a.bond_score())) {
    return AffinityLine::Chemistry;
  }
  return AffinityLine::Bond;
}

bool cold_war_starts(std::span<const std::int16_t> levels) {
  const std::span<const std::int16_t> newest =
      levels.first(std::min(levels.size(), COLD_WAR_WINDOW));
  return newest_streak_all(levels, [](std::int16_t l) { return l == LOWEST_PATIENCE; }) ||
         std::cmp_greater_equal(std::ranges::count(newest, LOWEST_PATIENCE), RECENT_LOWEST);
}

std::size_t status_ask_streak(std::optional<bool> avoidant) {
  if (!avoidant) {
    return STREAK;
  }
  return *avoidant ? 5 : 2;
}

std::size_t propose_hits(std::optional<bool> avoidant) {
  if (!avoidant) {
    return 5;
  }
  return *avoidant ? 7 : 3;
}

std::size_t cold_war_end_streak(std::optional<bool> avoidant) {
  if (!avoidant) {
    return STREAK;
  }
  return *avoidant ? 4 : 2;
}

bool cold_war_ends(std::span<const std::int16_t> levels, std::optional<bool> avoidant) {
  const std::size_t streak = cold_war_end_streak(avoidant);
  return levels.size() >= streak && std::ranges::all_of(levels.first(streak), [](std::int16_t l) {
           return l > LOWEST_PATIENCE;
         });
}

bool wants_break_up(std::span<const std::int16_t> levels) {
  return newest_streak_all(levels, [](std::int16_t l) { return l == LOWEST_PATIENCE; });
}

bool sleep_ask_is_sex(RelationshipStatus status, std::uint8_t chem_tier) {
  using S = RelationshipStatus;
  switch (status) {
  case S::Dating:
  case S::Engaged:
  case S::Fwb:
  case S::Situationship:
    return true;
  case S::Partner:
    return chem_tier >= 4;
  case S::None:
  case S::Peer:
  case S::Ex:
    return false;
  }
  throw std::logic_error("enumerator out of range");
}

} // namespace eros::core
