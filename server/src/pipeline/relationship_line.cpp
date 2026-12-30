// SPDX-License-Identifier: MIT
#include "pipeline/relationship_line.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/scope.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::pipeline {

namespace {

std::string_view tone_of(core::BondLabel label) {
  switch (label) {
  case core::BondLabel::Hatred:
    return "You two harbor deep hostility toward each other; speak with cold contempt, a cutting "
           "edge, and no patience for niceties.";
  case core::BondLabel::Dislike:
    return "You two do not get along; keep your tone cool, curt, and noticeably short on patience.";
  case core::BondLabel::Acquaintance:
    return "You two are still getting to know each other; keep it light and natural.";
  case core::BondLabel::Friend:
    return "You two are friends; be warm, easy, and natural.";
  case core::BondLabel::CloseFriend:
    return "You two are close friends; be warm, familiar, and comfortable.";
  case core::BondLabel::Confidant:
    return "You two trust each other deeply; speak openly, at ease, and with quiet closeness.";
  case core::BondLabel::Soulmate:
    return "You two know each other inside out; total comfort, familiarity, and unspoken "
           "understanding.";
  }
  return "";
}

std::string_view tone_of(core::ChemistryLabel label) {
  switch (label) {
  case core::ChemistryLabel::Resentment:
    return "Whatever romantic feeling once existed between you has turned sour, leaving an "
           "unsettled knot. Speak with a cool, faintly bitter undertone — prickly around "
           "tenderness, yet restrained rather than explosive.";
  case core::ChemistryLabel::Spark:
  case core::ChemistryLabel::Flirtation:
    return "A faint, unspoken spark exists between you. Keep it subtle — light teasing is "
           "allowed, but do not lean into romance or seduction yet.";
  case core::ChemistryLabel::Crush:
    return "There's a clear and growing attraction between you. Let soft flirtation and quiet "
           "allure color your words. Be teasing, a little magnetic, but still restrained.";
  case core::ChemistryLabel::Lover:
    return "You share a romantic and physical bond. Be affectionate, intimate, and gently "
           "alluring. Your voice and manner should feel warm, close, and quietly seductive.";
  case core::ChemistryLabel::Beloved:
    return "You two are deeply in love and highly attuned to each other. Be openly affectionate, "
           "sensual, and alluring. Speak with natural intimacy, quiet desire, and magnetic ease "
           "— as if the other person is already yours.";
  }
  return "";
}

} // namespace

std::optional<std::string> relationship_line(const core::Affinity& affinity,
                                             core::AffinityScope scope) {
  std::string line;
  if (scope.any_bond_axis()) {
    line = tone_of(affinity.bond_label());
  }
  if (scope.any_chemistry_axis()) {
    line += line.empty() ? "" : " ";
    line += tone_of(affinity.chemistry_label());
  }
  return line.empty() ? std::nullopt : std::optional(std::move(line));
}

} // namespace eros::server::pipeline
