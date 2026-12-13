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

using detail::Fields;
using detail::find_field;
using detail::read_struct;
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
  value = read_struct(j, [](Fields& fields) {
    return PersonaGenome{
        .id = fields.option<Uuid>("id"),
        .name = fields.required<std::string>("name"),
        .system_prompt = fields.required<std::string>("system_prompt"),
        .tip_personality = fields.option<std::string>("tip_personality"),
        .art_metadata = fields.required<Value>("art_metadata"),
    };
  });
}

void to_json(Json& j, const PersonaInstance& value) {
  j = Json::object();
  j["id"] = value.id;
  j["genome_id"] = value.genome_id;
  j["owner_uid"] = value.owner_uid;
  j["status"] = value.status;
}

void from_json(const Json& j, PersonaInstance& value) {
  value = read_struct(j, [](Fields& fields) {
    return PersonaInstance{
        .id = fields.required<Uuid>("id"),
        .genome_id = fields.option<Uuid>("genome_id"),
        .owner_uid = fields.required<Uuid>("owner_uid"),
        .status = fields.required<std::string>("status"),
    };
  });
}

void to_json(Json& j, const PersonaItem& value) {
  j = Json::object();
  j["kind"] = value.kind;
  j["name"] = value.name;
  j["gifted"] = value.gifted;
}

void from_json(const Json& j, PersonaItem& value) {
  value = read_struct(j, [](Fields& fields) {
    return PersonaItem{
        .kind = fields.required<ItemKind>("kind"),
        .name = fields.required<std::string>("name"),
        .gifted = fields.required<bool>("gifted"),
    };
  });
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
  value = read_struct(j, [](Fields& fields) {
    return CompanionPersona{
        .instance_id = fields.required<Uuid>("instance_id"),
        .genome = fields.required<PersonaGenome>("genome"),
        .instance = fields.required<PersonaInstance>("instance"),
        .items = fields.defaulted<std::vector<PersonaItem>>("items", {}),
    };
  });
}

} // namespace eros::core
