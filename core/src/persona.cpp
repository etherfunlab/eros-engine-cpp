// SPDX-License-Identifier: MIT
#include "eros/core/persona.hpp"

#include "text_internal.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::core {

namespace {

using detail::find_field;
using detail::read_default;
using detail::read_optional;
using detail::read_required;
using detail::require_object;
using detail::trim;

} // namespace

void to_json(Json& j, const PersonaGenome& value) {
  j = Json::object();
  j["id"] = value.id;
  j["name"] = value.name;
  j["system_prompt"] = value.system_prompt;
  j["tip_personality"] = value.tip_personality;
  j["art_metadata"] = value.art_metadata;
}

void from_json(const Json& j, PersonaGenome& value) {
  require_object(j);
  value = PersonaGenome{
      .id = read_optional<Uuid>(j, "id"),
      .name = read_required<std::string>(j, "name"),
      .system_prompt = read_required<std::string>(j, "system_prompt"),
      .tip_personality = read_optional<std::string>(j, "tip_personality"),
      .art_metadata = read_required<Value>(j, "art_metadata"),
  };
}

void to_json(Json& j, const PersonaInstance& value) {
  j = Json::object();
  j["id"] = value.id;
  j["genome_id"] = value.genome_id;
  j["owner_uid"] = value.owner_uid;
  j["status"] = value.status;
}

void from_json(const Json& j, PersonaInstance& value) {
  require_object(j);
  value = PersonaInstance{
      .id = read_required<Uuid>(j, "id"),
      .genome_id = read_optional<Uuid>(j, "genome_id"),
      .owner_uid = read_required<Uuid>(j, "owner_uid"),
      .status = read_required<std::string>(j, "status"),
  };
}

void to_json(Json& j, const PersonaItem& value) {
  j = Json::object();
  j["kind"] = value.kind;
  j["name"] = value.name;
  j["gifted"] = value.gifted;
}

void from_json(const Json& j, PersonaItem& value) {
  require_object(j);
  value = PersonaItem{
      .kind = read_required<ItemKind>(j, "kind"),
      .name = read_required<std::string>(j, "name"),
      .gifted = read_required<bool>(j, "gifted"),
  };
}

std::vector<std::pair<ItemKind, std::string>> preset_items(const Value& art_metadata) {
  std::vector<std::pair<ItemKind, std::string>> out;
  const auto lists = std::to_array<std::pair<ItemKind, std::string_view>>({
      {ItemKind::Item, "possessions"},
      {ItemKind::Clothing, "wardrobe"},
  });
  for (const auto& [kind, key] : lists) {
    const Value* names = find_field(art_metadata, key);
    if (names == nullptr || !names->is_array()) {
      continue;
    }
    for (const Value& entry : *names) {
      if (!entry.is_string()) {
        continue;
      }
      const std::string_view name = trim(entry.get_ref<const std::string&>());
      if (name.empty()) {
        continue;
      }
      const bool seen = std::ranges::any_of(
          out, [&](const auto& have) { return have.first == kind && have.second == name; });
      if (!seen) {
        out.emplace_back(kind, std::string{name});
      }
    }
  }
  return out;
}

std::vector<PersonaItem> merge_items(const Value& art_metadata, std::vector<PersonaItem> instance) {
  std::vector<PersonaItem> out;
  for (auto& [kind, name] : preset_items(art_metadata)) {
    out.push_back(PersonaItem{.kind = kind, .name = std::move(name), .gifted = false});
  }
  for (PersonaItem& item : instance) {
    const auto found = std::ranges::find_if(
        out, [&item](const PersonaItem& p) { return p.kind == item.kind && p.name == item.name; });
    if (found != out.end()) {
      found->gifted = found->gifted || item.gifted;
    } else {
      out.push_back(std::move(item));
    }
  }
  return out;
}

void to_json(Json& j, const CompanionPersona& value) {
  j = Json::object();
  j["instance_id"] = value.instance_id;
  j["genome"] = value.genome;
  j["instance"] = value.instance;
  j["items"] = value.items;
}

void from_json(const Json& j, CompanionPersona& value) {
  require_object(j);
  value = CompanionPersona{
      .instance_id = read_required<Uuid>(j, "instance_id"),
      .genome = read_required<PersonaGenome>(j, "genome"),
      .instance = read_required<PersonaInstance>(j, "instance"),
      .items = read_default<std::vector<PersonaItem>>(j, "items", {}),
  };
}

} // namespace eros::core
