// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/json.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace eros::core {

struct PersonaGenome {
  // nullopt for a BYOC persona, which is built from a card and has no genome row.
  std::optional<Uuid> id;
  std::string name;
  std::string system_prompt;
  std::optional<std::string> tip_personality;
  // JSONB: gender/age/mbti/backstory/speech_style/quirks/topics/model
  Value art_metadata;
};

void to_json(Json& j, const PersonaGenome& value);
void from_json(const Json& j, PersonaGenome& value);

struct PersonaInstance {
  Uuid id;
  // nullopt for a BYOC instance.
  std::optional<Uuid> genome_id;
  Uuid owner_uid;
  std::string status;
};

void to_json(Json& j, const PersonaInstance& value);
void from_json(const Json& j, PersonaInstance& value);

// One entry of the persona's item lists as the prompt renders them (spec
// 2026-10-12-persona-items-and-gift-design.md §5.1).
struct PersonaItem {
  ItemKind kind;
  std::string name;
  // Some instance row with this kind and name came from a gift.
  bool gifted;

  bool operator==(const PersonaItem&) const = default;
};

void to_json(Json& j, const PersonaItem& value);
void from_json(const Json& j, PersonaItem& value);

// The genome's preset lists: `art_metadata.possessions` (items) and `art_metadata.wardrobe`
// (clothing), in genome order. Non-string and blank entries are skipped and repeats collapse; the
// engine validates nothing else (spec §3.3).
std::vector<std::pair<ItemKind, std::string>> preset_items(const Value& art_metadata);

// The lists the prompt renders: the genome presets, then the instance's own names in the order
// given (newest first, as `load_companion` reads them), skipping a name already in the same list.
// A preset the user also gave is marked `gifted`.
std::vector<PersonaItem> merge_items(const Value& art_metadata, std::vector<PersonaItem> instance);

// Joined view used by the engine pipeline.
struct CompanionPersona {
  Uuid instance_id;
  PersonaGenome genome;
  PersonaInstance instance;
  // The persona's items and wardrobe, merged by `merge_items`. Empty wherever the persona was not
  // read through `load_companion`.
  std::vector<PersonaItem> items;
};

void to_json(Json& j, const CompanionPersona& value);
void from_json(const Json& j, CompanionPersona& value);

} // namespace eros::core
