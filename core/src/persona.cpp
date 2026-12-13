// SPDX-License-Identifier: MIT
#include "eros/core/persona.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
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

// The code point `text` holds at `at`, and the bytes it takes. `text` is valid UTF-8: a Json string
// cannot be anything else.
std::pair<char32_t, std::size_t> decode(std::string_view text, std::size_t at) {
  const auto byte = [&text](std::size_t i) {
    return i < text.size() ? static_cast<std::uint32_t>(static_cast<unsigned char>(text[i])) : 0U;
  };
  const std::uint32_t lead = byte(at);
  if (lead < 0x80U) {
    return {static_cast<char32_t>(lead), 1};
  }
  if (lead < 0xE0U) {
    return {static_cast<char32_t>(((lead & 0x1FU) << 6U) | (byte(at + 1) & 0x3FU)), 2};
  }
  if (lead < 0xF0U) {
    return {static_cast<char32_t>(((lead & 0x0FU) << 12U) | ((byte(at + 1) & 0x3FU) << 6U) |
                                  (byte(at + 2) & 0x3FU)),
            3};
  }
  return {static_cast<char32_t>(((lead & 0x07U) << 18U) | ((byte(at + 1) & 0x3FU) << 12U) |
                                ((byte(at + 2) & 0x3FU) << 6U) | (byte(at + 3) & 0x3FU)),
          4};
}

// The Unicode White_Space property, which `char::is_whitespace` and so `str::trim` follow.
bool is_whitespace(char32_t c) {
  return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
         (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
         c == 0x3000;
}

// `str::trim`: `text` without the white space at either end.
std::string_view trim(std::string_view text) {
  std::size_t start = 0;
  while (start < text.size()) {
    const auto [c, width] = decode(text, start);
    if (!is_whitespace(c)) {
      break;
    }
    start += width;
  }
  std::size_t end = text.size();
  while (end > start) {
    // The last code point starts at the last byte that is not a continuation byte.
    std::size_t last = end - 1;
    while (last > start && (static_cast<unsigned char>(text[last]) & 0xC0U) == 0x80U) {
      --last;
    }
    if (!is_whitespace(decode(text, last).first)) {
      break;
    }
    end = last;
  }
  return text.substr(start, end - start);
}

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
      .art_metadata = read_required<Json>(j, "art_metadata"),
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

std::vector<std::pair<ItemKind, std::string>> preset_items(const Json& art_metadata) {
  std::vector<std::pair<ItemKind, std::string>> out;
  const auto lists = std::to_array<std::pair<ItemKind, std::string_view>>({
      {ItemKind::Item, "possessions"},
      {ItemKind::Clothing, "wardrobe"},
  });
  for (const auto& [kind, key] : lists) {
    const Json* names = find_field(art_metadata, key);
    if (names == nullptr || !names->is_array()) {
      continue;
    }
    for (const Json& entry : *names) {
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

std::vector<PersonaItem> merge_items(const Json& art_metadata, std::vector<PersonaItem> instance) {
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
