// SPDX-License-Identifier: MIT
#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace eros::core;

namespace {

using Preset = std::pair<ItemKind, std::string>;

PersonaItem it(ItemKind kind, std::string name, bool gifted) {
  return PersonaItem{.kind = kind, .name = std::move(name), .gifted = gifted};
}

Uuid uuid(std::string_view text) {
  const auto parsed = Uuid::parse(text);
  if (!parsed) {
    throw std::logic_error("test UUID does not parse");
  }
  return *parsed;
}

Json parse(std::string_view text) { return Json::parse(text); }

template <class T> T from_value(const Json& value) { return value.get<T>(); }

// The parts, one after the other.
std::string cat(std::initializer_list<std::string_view> parts) {
  std::string out;
  for (const std::string_view part : parts) {
    out += part;
  }
  return out;
}

// The bytes serde_json prints for `text` read as a `T`.
template <class T> std::string round_trip(std::string_view text) {
  return Json(from_value<T>(parse(text))).dump();
}

// A valid CompanionPersona body.
Json companion_body() {
  return parse(R"({
    "instance_id": "00000000-0000-0000-0000-000000000000",
    "genome": {"id": "00000000-0000-0000-0000-000000000000", "name": "A", "system_prompt": "p",
               "tip_personality": null, "art_metadata": {}},
    "instance": {"id": "00000000-0000-0000-0000-000000000000",
                 "genome_id": "00000000-0000-0000-0000-000000000000",
                 "owner_uid": "00000000-0000-0000-0000-000000000000", "status": "active"}
  })");
}

} // namespace

TEST_CASE("persona::presets_skip_blank_and_non_string_entries_and_collapse_repeats") {
  const Value art = Value::parse(R"({
    "possessions": ["吉他", "  ", 3, "吉他", " 相机 "],
    "wardrobe": ["白色开衫"]
  })");
  const std::vector<Preset> expected{
      {ItemKind::Item, "吉他"},
      {ItemKind::Item, "相机"},
      {ItemKind::Clothing, "白色开衫"},
  };
  REQUIRE(preset_items(art) == expected);
  REQUIRE(preset_items(Value::parse("{}")).empty());
  REQUIRE(preset_items(Value::parse(R"({"wardrobe": "not an array"})")).empty());
}

TEST_CASE("persona::merge_puts_presets_first_and_marks_a_given_preset") {
  const Value art = Value::parse(R"({"possessions": ["吉他"], "wardrobe": ["白色开衫"]})");
  std::vector<PersonaItem> instance{
      it(ItemKind::Clothing, "白色开衫", true),
      it(ItemKind::Clothing, "红色旗袍", true),
      it(ItemKind::Item, "摩托车", false),
  };
  const std::vector<PersonaItem> expected{
      it(ItemKind::Item, "吉他", false),
      it(ItemKind::Clothing, "白色开衫", true),
      it(ItemKind::Clothing, "红色旗袍", true),
      it(ItemKind::Item, "摩托车", false),
  };
  const auto merged = merge_items(art, std::move(instance));
  REQUIRE(merged == expected);
}

TEST_CASE("persona::the_same_name_in_both_lists_stays_two_entries") {
  const Value art = Value::parse(R"({"possessions": ["围巾"]})");
  const auto merged = merge_items(art, {it(ItemKind::Clothing, "围巾", true)});
  REQUIRE(merged.size() == 2);
}

TEST_CASE("persona::a_persona_without_items_deserializes_with_an_empty_list") {
  const auto p = from_value<CompanionPersona>(companion_body());
  REQUIRE(p.items.empty());
}

TEST_CASE("persona::the preset lists trim Unicode white space and keep inner spaces") {
  // U+3000, U+00A0, U+2003, U+0085 and U+2028 are White_Space; U+200B is not.
  const Value art = Value::parse(R"({
    "possessions": ["\u3000吉他\u00a0", "\u0085", "\u200b相机", "\u2003mini  bar\u2028", "\t\r\n"]
  })");
  const std::vector<Preset> expected{
      {ItemKind::Item, "吉他"},
      {ItemKind::Item, "\u200B相机"},
      {ItemKind::Item, "mini  bar"},
  };
  REQUIRE(preset_items(art) == expected);
}

TEST_CASE("persona::presets of a non-object or a mistyped list are empty") {
  REQUIRE(preset_items(Value(nullptr)).empty());
  REQUIRE(preset_items(Value::parse("[]")).empty());
  REQUIRE(preset_items(Value::parse(R"({"possessions": null, "wardrobe": {"a": "b"}})")).empty());
}

TEST_CASE("persona::trimming removes exactly the Unicode White_Space characters") {
  const auto utf8 = [](char32_t c) {
    std::string out;
    if (c < 0x80U) {
      out += static_cast<char>(c);
    } else if (c < 0x800U) {
      out += static_cast<char>(0xC0U | (c >> 6U));
      out += static_cast<char>(0x80U | (c & 0x3FU));
    } else {
      out += static_cast<char>(0xE0U | (c >> 12U));
      out += static_cast<char>(0x80U | ((c >> 6U) & 0x3FU));
      out += static_cast<char>(0x80U | (c & 0x3FU));
    }
    return out;
  };
  const auto name_of = [&utf8](char32_t c) -> std::string {
    const Value art = Value{{"possessions", Value::array({utf8(c) + "x" + utf8(c)})}};
    const auto presets = preset_items(art);
    if (presets.size() != 1) {
      throw std::logic_error("one preset expected");
    }
    return presets.front().second;
  };
  // Every White_Space code point, at both ends of a name.
  std::vector<char32_t> white{0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x20, 0x85, 0xA0, 0x1680};
  for (char32_t c = 0x2000; c <= 0x200A; ++c) {
    white.push_back(c);
  }
  for (const char32_t c : {0x2028, 0x2029, 0x202F, 0x205F, 0x3000}) {
    white.push_back(c);
  }
  for (const char32_t c : white) {
    REQUIRE(name_of(c) == "x");
  }
  // The code points next to each of them are not.
  const auto not_white = std::to_array<char32_t>({
      0x08,   0x0E,   0x1F,   0x21,   0x84,   0x86,   0x9F,   0xA1,   0x167F, 0x1681, 0x180E,
      0x1FFF, 0x200B, 0x200C, 0x2027, 0x202A, 0x202E, 0x2030, 0x205E, 0x2060, 0x2FFF, 0x3001,
  });
  for (const char32_t c : not_white) {
    REQUIRE(name_of(c) == utf8(c) + "x" + utf8(c));
  }
}

TEST_CASE("persona::merge keeps a repeated instance name once and ors the gifted flags") {
  const Value art = Value::parse(R"({"possessions": ["吉他"]})");
  const auto merged = merge_items(art, {
                                           it(ItemKind::Item, "吉他", true),
                                           it(ItemKind::Item, "吉他", false),
                                           it(ItemKind::Item, "笛子", false),
                                           it(ItemKind::Item, "笛子", true),
                                           it(ItemKind::Item, "笛子", false),
                                           it(ItemKind::Item, "鼓", false),
                                       });
  const std::vector<PersonaItem> expected{
      it(ItemKind::Item, "吉他", true),
      it(ItemKind::Item, "笛子", true),
      it(ItemKind::Item, "鼓", false),
  };
  REQUIRE(merged == expected);
}

TEST_CASE("persona::PersonaItem round-trips and rejects a missing required field") {
  const PersonaItem item = it(ItemKind::Clothing, "白色开衫", true);
  const Json value = Json(item);
  REQUIRE(value == parse(R"({"kind": "clothing", "name": "白色开衫", "gifted": true})"));
  REQUIRE(from_value<PersonaItem>(value) == item);

  REQUIRE_THROWS_AS(from_value<PersonaItem>(parse(R"({"name": "x", "gifted": false})")),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<PersonaItem>(parse(R"({"kind": "item", "gifted": false})")),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<PersonaItem>(parse(R"({"kind": "item", "name": "x"})")),
                    Json::exception);
  REQUIRE_THROWS_AS(
      from_value<PersonaItem>(parse(R"({"kind": "item", "name": "x", "gifted": "yes"})")),
      Json::exception);
  REQUIRE_THROWS_AS(
      from_value<PersonaItem>(parse(R"({"kind": "no_such_variant", "name": "x", "gifted": true})")),
      Json::exception);
  REQUIRE_THROWS_AS(from_value<PersonaItem>(parse("[]")), Json::exception);
}

TEST_CASE("persona::PersonaGenome writes absent options as null and reads null or absent as none") {
  const PersonaGenome byoc{
      .id = std::nullopt,
      .name = "A",
      .system_prompt = "p",
      .tip_personality = std::nullopt,
      .art_metadata = Value::parse(R"({"mbti": "INFP"})"),
  };
  const Json value = Json(byoc);
  REQUIRE(value.dump() == R"({"id":null,"name":"A","system_prompt":"p","tip_personality":null,)"
                          R"("art_metadata":{"mbti":"INFP"}})");

  const auto back = from_value<PersonaGenome>(value);
  REQUIRE(back.id == std::nullopt);
  REQUIRE(back.name == "A");
  REQUIRE(back.system_prompt == "p");
  REQUIRE(back.tip_personality == std::nullopt);
  REQUIRE(back.art_metadata == byoc.art_metadata);

  const auto bare =
      from_value<PersonaGenome>(parse(R"({"name": "B", "system_prompt": "q", "art_metadata": 7})"));
  REQUIRE(bare.id == std::nullopt);
  REQUIRE(bare.tip_personality == std::nullopt);
  REQUIRE(bare.art_metadata == Value(7));

  const PersonaGenome full{
      .id = uuid("123e4567-e89b-12d3-a456-426614174000"),
      .name = "C",
      .system_prompt = "r",
      .tip_personality = std::string{"sweet"},
      .art_metadata = Value(nullptr),
  };
  const Json full_value = Json(full);
  REQUIRE(full_value["id"] == "123e4567-e89b-12d3-a456-426614174000");
  REQUIRE(full_value["tip_personality"] == "sweet");
  REQUIRE(full_value["art_metadata"].is_null());
  REQUIRE(from_value<PersonaGenome>(full_value).id == full.id);
}

TEST_CASE(
    "persona::art_metadata is a serde_json::Value, so its keys come out sorted at every depth") {
  const auto genome = from_value<PersonaGenome>(parse(R"({
    "id": null, "name": "n", "system_prompt": "p", "tip_personality": null,
    "art_metadata": {"z": 1, "a": {"d": 1, "c": 2}}
  })"));
  REQUIRE(Json(genome).dump() ==
          R"({"id":null,"name":"n","system_prompt":"p","tip_personality":null,)"
          R"("art_metadata":{"a":{"c":2,"d":1},"z":1}})");

  Json body = companion_body();
  body["genome"]["art_metadata"] = parse(R"({"z": 1, "a": {"d": 1, "c": 2}})");
  body["items"] = parse(R"([{"kind": "item", "name": "x", "gifted": true}])");
  const auto companion = from_value<CompanionPersona>(body);
  REQUIRE(Json(companion).dump() ==
          R"({"instance_id":"00000000-0000-0000-0000-000000000000","genome":{"id":)"
          R"("00000000-0000-0000-0000-000000000000","name":"A","system_prompt":"p",)"
          R"("tip_personality":null,"art_metadata":{"a":{"c":2,"d":1},"z":1}},"instance":{"id":)"
          R"("00000000-0000-0000-0000-000000000000","genome_id":)"
          R"("00000000-0000-0000-0000-000000000000","owner_uid":)"
          R"("00000000-0000-0000-0000-000000000000","status":"active"},"items":[{"kind":"item",)"
          R"("name":"x","gifted":true}]})");

  const auto reordered = from_value<PersonaGenome>(parse(R"({
    "id": null, "name": "n", "system_prompt": "p", "tip_personality": null,
    "art_metadata": {"a": {"c": 2, "d": 1}, "z": 1}
  })"));
  REQUIRE(reordered.art_metadata == genome.art_metadata);
}

TEST_CASE("persona::PersonaGenome rejects a missing required field") {
  const Json valid = parse(R"({"id": null, "name": "A", "system_prompt": "p",
                               "tip_personality": null, "art_metadata": {}})");
  REQUIRE_NOTHROW(from_value<PersonaGenome>(valid));
  for (const char* key : {"name", "system_prompt", "art_metadata"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<PersonaGenome>(broken), Json::exception);
  }
  Json mistyped = valid;
  mistyped["name"] = 5;
  REQUIRE_THROWS_AS(from_value<PersonaGenome>(mistyped), Json::exception);
  Json bad_id = valid;
  bad_id["id"] = "not-a-uuid";
  REQUIRE_THROWS_AS(from_value<PersonaGenome>(bad_id), Json::exception);
  REQUIRE_THROWS_AS(from_value<PersonaGenome>(parse("[]")), Json::exception);
}

TEST_CASE("persona::PersonaInstance round-trips and rejects a missing required field") {
  const Json valid = parse(R"({"id": "00000000-0000-0000-0000-000000000001", "genome_id": null,
                               "owner_uid": "00000000-0000-0000-0000-000000000002",
                               "status": "active", "extra": 1})");
  const auto instance = from_value<PersonaInstance>(valid);
  REQUIRE(instance.id == uuid("00000000-0000-0000-0000-000000000001"));
  REQUIRE(instance.genome_id == std::nullopt);
  REQUIRE(instance.owner_uid == uuid("00000000-0000-0000-0000-000000000002"));
  REQUIRE(instance.status == "active");
  REQUIRE(Json(instance).dump() ==
          R"({"id":"00000000-0000-0000-0000-000000000001","genome_id":null,)"
          R"("owner_uid":"00000000-0000-0000-0000-000000000002","status":"active"})");

  for (const char* key : {"id", "owner_uid", "status"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<PersonaInstance>(broken), Json::exception);
  }
  Json absent_genome = valid;
  absent_genome.erase("genome_id");
  REQUIRE(from_value<PersonaInstance>(absent_genome).genome_id == std::nullopt);
}

TEST_CASE("persona::CompanionPersona round-trips with its items") {
  Json body = companion_body();
  body["items"] = parse(R"([{"kind": "item", "name": "吉他", "gifted": false},
                            {"kind": "clothing", "name": "围巾", "gifted": true}])");
  const auto p = from_value<CompanionPersona>(body);
  REQUIRE(p.instance_id == Uuid::nil());
  REQUIRE(p.genome.name == "A");
  REQUIRE(p.instance.status == "active");
  const std::vector<PersonaItem> expected{
      it(ItemKind::Item, "吉他", false),
      it(ItemKind::Clothing, "围巾", true),
  };
  REQUIRE(p.items == expected);

  const Json written = Json(p);
  REQUIRE(written.dump() == body.dump());
}

TEST_CASE("persona::CompanionPersona writes its items even when empty") {
  const auto p = from_value<CompanionPersona>(companion_body());
  const Json written = Json(p);
  REQUIRE(written.contains("items"));
  REQUIRE(written["items"].is_array());
  REQUIRE(written["items"].empty());
}

TEST_CASE("persona::CompanionPersona rejects a missing required field") {
  const Json valid = companion_body();
  REQUIRE_NOTHROW(from_value<CompanionPersona>(valid));
  for (const char* key : {"instance_id", "genome", "instance"}) {
    Json broken = valid;
    broken.erase(key);
    REQUIRE_THROWS_AS(from_value<CompanionPersona>(broken), Json::exception);
  }
  // `#[serde(default)]` fills an absent list, not a null one.
  Json null_items = valid;
  null_items["items"] = Json(nullptr);
  REQUIRE_THROWS_AS(from_value<CompanionPersona>(null_items), Json::exception);
  Json bad_item = valid;
  bad_item["items"] = parse(R"([{"kind": "item", "name": "x"}])");
  REQUIRE_THROWS_AS(from_value<CompanionPersona>(bad_item), Json::exception);
}

TEST_CASE("persona::the structs read serde's positional array") {
  // `art_metadata` is a serde_json::Value, so its keys come out sorted.
  REQUIRE(round_trip<PersonaGenome>(R"([null,"n","p",null,{"z":1,"a":{"d":1,"c":2}}])") ==
          R"({"id":null,"name":"n","system_prompt":"p","tip_personality":null,)"
          R"("art_metadata":{"a":{"c":2,"d":1},"z":1}})");
  REQUIRE(
      round_trip<PersonaGenome>(R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff","n","p","tip",null])") ==
      R"({"id":"6f9619ff-8b86-d011-b42d-00c04fc964ff","name":"n","system_prompt":"p",)"
      R"("tip_personality":"tip","art_metadata":null})");
  REQUIRE(round_trip<PersonaInstance>(R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff",null,)"
                                      R"("6f9619ff-8b86-d011-b42d-00c04fc964ff","active"])") ==
          R"({"id":"6f9619ff-8b86-d011-b42d-00c04fc964ff","genome_id":null,)"
          R"("owner_uid":"6f9619ff-8b86-d011-b42d-00c04fc964ff","status":"active"})");
  REQUIRE(round_trip<PersonaItem>(R"(["clothing","x",false])") ==
          R"({"kind":"clothing","name":"x","gifted":false})");
  // `Option` fields without `default` are positions; a missing element is a short array.
  const auto rejected = std::to_array<std::string_view>({
      R"([null,"n","p",null])",
      R"(["n","p"])",
      R"([null,"n","p",null,{},null])",
  });
  for (const std::string_view text : rejected) {
    REQUIRE_THROWS_AS(from_value<PersonaGenome>(parse(text)), Json::exception);
  }
  REQUIRE_THROWS_AS(
      from_value<PersonaInstance>(parse(R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
                                        R"("6f9619ff-8b86-d011-b42d-00c04fc964ff","active"])")),
      Json::exception);
  REQUIRE_THROWS_AS(from_value<PersonaItem>(parse(R"(["clothing","x"])")), Json::exception);
}

TEST_CASE("persona::CompanionPersona reads serde's positional array, its items optional") {
  constexpr std::string_view head =
      R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff",[null,"n","p",null,{}],)"
      R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff",null,"6f9619ff-8b86-d011-b42d-00c04fc964ff","s"])";
  constexpr std::string_view written =
      R"({"instance_id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("genome":{"id":null,"name":"n","system_prompt":"p","tip_personality":null,)"
      R"("art_metadata":{}},"instance":{"id":"6f9619ff-8b86-d011-b42d-00c04fc964ff",)"
      R"("genome_id":null,"owner_uid":"6f9619ff-8b86-d011-b42d-00c04fc964ff","status":"s"},)";
  REQUIRE(round_trip<CompanionPersona>(cat({head, "]"})) == cat({written, R"("items":[]})"}));
  REQUIRE(round_trip<CompanionPersona>(cat({head, R"(,[["item","x",true]]])"})) ==
          cat({written, R"("items":[{"kind":"item","name":"x","gifted":true}]})"}));
  REQUIRE_THROWS_AS(from_value<CompanionPersona>(parse(
                        R"(["6f9619ff-8b86-d011-b42d-00c04fc964ff",[null,"n","p",null,{}]])")),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<CompanionPersona>(parse(cat({head, ",[],0]"}))), Json::exception);
}
