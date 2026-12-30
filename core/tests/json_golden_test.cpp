// SPDX-License-Identifier: MIT
// The goldens `tools/json-golden` writes from serde_json 1.0.151, serde 1.0.229,
// serde_path_to_error 0.1.20, zmij 1.0.23, uuid 1.26.1, chrono 0.4.45, base64 0.22.1 and Rust
// 1.98.1's `char`, read back and compared one area at a time. The probe types of `read.typed`
// mirror the generator's
// (`tools/json-golden/src/read_typed.rs`): each reader below does what serde's derive does for that
// type.

#include "eros/core/base64.hpp"
#include "eros/core/debug_str.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_error.hpp"
#include "eros/core/json_path.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace eros::core::json {

namespace {

using Line = nlohmann::json;

std::vector<Line> golden(std::string_view area) {
  const auto path = std::filesystem::path{EROS_REPO_ROOT} / "core" / "tests" / "goldens" / "json" /
                    (std::string{area} + ".jsonl");
  std::ifstream in(path);
  REQUIRE(in.good());
  std::vector<Line> lines;
  std::string text;
  while (std::getline(in, text)) {
    lines.push_back(Line::parse(text));
  }
  return lines;
}

std::string unhex(std::string_view hex) {
  std::string bytes;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    bytes += static_cast<char>(std::stoi(std::string{hex.substr(i, 2)}, nullptr, 16));
  }
  return bytes;
}

// The sweeps' sequence and digest (`tools/json-golden/src/digest.rs`).
struct SplitMix64 {
  std::uint64_t state;
  std::uint64_t next() {
    state += 0x9E3779B97F4A7C15U;
    std::uint64_t z = state;
    z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9U;
    z = (z ^ (z >> 27U)) * 0x94D049BB133111EBU;
    return z ^ (z >> 31U);
  }
  std::uint64_t below(std::uint64_t n) { return next() % n; }
};

struct Fnv1a {
  std::uint64_t state = 0xCBF29CE484222325U;
  void feed(std::string_view bytes) {
    for (const char c : bytes) {
      state ^= static_cast<unsigned char>(c);
      state *= 0x00000100000001B3U;
    }
  }
  [[nodiscard]] std::string hex() const {
    std::string text(16, '0');
    std::uint64_t v = state;
    for (std::size_t i = 16; i-- > 0;) {
      text[i] = "0123456789abcdef"[v & 0xFU];
      v >>= 4U;
    }
    return text;
  }
};

std::string_view category_name(Category category) {
  switch (category) {
  case Category::Syntax:
    return "syntax";
  case Category::Eof:
    return "eof";
  case Category::Data:
    return "data";
  }
  return "";
}

// ---- read.value ----------------------------------------------------------------------------

Line value_result(const std::expected<core::Value, DecodeError>& decoded) {
  if (decoded) {
    return Line{{"ok", value_text(*decoded)}};
  }
  return Line{
      {"err", to_string(decoded.error())},
      {"category", category_name(decoded.error().category)},
  };
}

std::string sweep_output(std::string_view bytes) {
  const auto decoded = parse_value_slice(bytes, {.raw_value_key = true});
  if (decoded) {
    return "ok " + value_text(*decoded) + "\n";
  }
  return "err " + std::string{category_name(decoded.error().category)} + " " +
         to_string(decoded.error()) + "\n";
}

std::string mutate(SplitMix64& rng, const std::vector<std::string>& docs,
                   std::string_view alphabet) {
  std::string doc = docs[rng.below(docs.size())];
  const std::uint64_t count = 1 + rng.below(3);
  for (std::uint64_t k = 0; k < count; ++k) {
    const std::uint64_t op = rng.below(3);
    if (op == 0 || doc.empty()) {
      const auto at = rng.below(doc.size() + 1);
      const char byte = alphabet[rng.below(alphabet.size())];
      doc.insert(doc.begin() + static_cast<std::ptrdiff_t>(at), byte);
    } else if (op == 1) {
      const auto at = rng.below(doc.size());
      doc.erase(at, 1);
    } else {
      const auto at = rng.below(doc.size());
      doc[at] = alphabet[rng.below(alphabet.size())];
    }
  }
  return doc;
}

// ---- read.typed: the probe types ---------------------------------------------------------------

std::string debug(const std::string& s) { return debug_str(s); }
std::string debug(bool b) { return b ? "true" : "false"; }
std::string debug(std::uint8_t n) { return std::to_string(n); }
std::string debug(std::uint32_t n) { return std::to_string(n); }
std::string debug(std::uint64_t n) { return std::to_string(n); }
std::string debug(const core::Uuid& id) { return id.to_string(); }

// Declared ahead: the templates look up the overloads for standard types where they are defined.
template <class T> std::string debug(const std::optional<T>& v);
template <class T> std::string debug(const std::vector<T>& v);
std::string debug(const std::map<std::string, std::uint32_t>& m);

std::string debug(const core::Value& v) {
  if (v.is_null()) {
    return "Null";
  }
  if (v.is_boolean()) {
    return "Bool(" + debug(v.get<bool>()) + ")";
  }
  if (v.is_number()) {
    return "Number(" + value_text(v) + ")";
  }
  if (v.is_string()) {
    return "String(" + debug_str(v.get_ref<const std::string&>()) + ")";
  }
  std::string text = v.is_array() ? "Array [" : "Object {";
  const char* separator = "";
  if (v.is_array()) {
    for (const auto& element : v) {
      text += separator + debug(element);
      separator = ", ";
    }
    return text + "]";
  }
  for (const auto& [key, member] : v.items()) {
    text += separator + debug_str(key) + ": " + debug(member);
    separator = ", ";
  }
  return text + "}";
}

template <class T> std::string debug(const std::optional<T>& v) {
  return v ? "Some(" + debug(*v) + ")" : "None";
}

template <class T> std::string debug(const std::vector<T>& v) {
  std::string text = "[";
  const char* separator = "";
  for (const T& element : v) {
    text += separator + debug(element);
    separator = ", ";
  }
  return text + "]";
}

std::string debug(const std::map<std::string, std::uint32_t>& m) {
  std::string text = "{";
  const char* separator = "";
  for (const auto& [key, n] : m) {
    text += separator + debug_str(key) + ": " + debug(n);
    separator = ", ";
  }
  return text + "}";
}

// serde's derived `visit_seq` over the open sequence: field `i` is read by `field(i)`; past the
// end, a field with a default takes it, and the first without one is `invalid length`.
void read_fields_in_order(JsonReader& r, std::string_view expecting,
                          std::span<const bool> has_default,
                          const std::function<void(std::size_t)>& field) {
  for (std::size_t i = 0; i < has_default.size(); ++i) {
    if (!r.next_element()) {
      for (std::size_t j = i; j < has_default.size(); ++j) {
        if (!has_default[j]) {
          r.invalid_length(j, expecting);
        }
      }
      return;
    }
    field(i);
  }
  r.end_array();
}

template <class T>
void set_once(JsonReader& r, std::optional<T>& slot, std::string_view name,
              const std::function<T()>& read) {
  if (slot) {
    r.duplicate_field(name);
  }
  slot = read();
}

std::optional<std::string> read_optional_string(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return r.read_string();
}

std::vector<std::string> read_strings(JsonReader& r) {
  r.begin_array("a sequence");
  std::vector<std::string> out;
  while (r.next_element()) {
    out.push_back(r.read_string());
  }
  return out;
}

struct Plain {
  std::string name;
  std::uint32_t count = 0;
  bool flag = false;
};
std::string debug(const Plain& p) {
  return "Plain { name: " + debug(p.name) + ", count: " + debug(p.count) +
         ", flag: " + debug(p.flag) + " }";
}

Plain read_plain(JsonReader& r) {
  std::optional<std::string> name;
  std::optional<std::uint32_t> count;
  std::optional<bool> flag;
  if (!r.begin_struct("struct Plain")) {
    constexpr std::array kDefaults{false, false, false};
    read_fields_in_order(r, "struct Plain with 3 elements", kDefaults, [&](std::size_t i) {
      if (i == 0) {
        name = r.read_string();
      } else if (i == 1) {
        count = r.read_u32();
      } else {
        flag = r.read_bool();
      }
    });
  } else {
    while (auto key = r.next_key()) {
      if (*key == "name") {
        set_once<std::string>(r, name, "name", [&] { return r.read_string(); });
      } else if (*key == "count") {
        set_once<std::uint32_t>(r, count, "count", [&] { return r.read_u32(); });
      } else if (*key == "flag") {
        set_once<bool>(r, flag, "flag", [&] { return r.read_bool(); });
      } else {
        r.skip_value();
      }
    }
  }
  if (!name) {
    r.missing_field("name");
  }
  if (!count) {
    r.missing_field("count");
  }
  if (!flag) {
    r.missing_field("flag");
  }
  return Plain{.name = *name, .count = *count, .flag = *flag};
}

struct Defaults {
  std::optional<std::string> note;
  std::optional<std::vector<std::string>> tags;
  std::uint64_t limit = 0;
  std::uint32_t level = 7;
  std::optional<std::string> kind;
};
std::string debug(const Defaults& d) {
  return "Defaults { note: " + debug(d.note) + ", tags: " + debug(d.tags) +
         ", limit: " + debug(d.limit) + ", level: " + debug(d.level) + ", kind: " + debug(d.kind) +
         " }";
}

std::optional<std::vector<std::string>> read_optional_strings(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return read_strings(r);
}

Defaults read_defaults(JsonReader& r) {
  std::optional<std::optional<std::string>> note;
  std::optional<std::optional<std::vector<std::string>>> tags;
  std::optional<std::uint64_t> limit;
  std::optional<std::uint32_t> level;
  std::optional<std::optional<std::string>> kind;
  if (!r.begin_struct("struct Defaults")) {
    constexpr std::array kDefaults{true, false, true, true, true};
    read_fields_in_order(r, "struct Defaults with 5 elements", kDefaults, [&](std::size_t i) {
      if (i == 0) {
        note = read_optional_string(r);
      } else if (i == 1) {
        tags = read_optional_strings(r);
      } else if (i == 2) {
        limit = r.read_u64();
      } else if (i == 3) {
        level = r.read_u32();
      } else {
        kind = read_optional_string(r);
      }
    });
  } else {
    while (auto key = r.next_key()) {
      if (*key == "note") {
        set_once<std::optional<std::string>>(r, note, "note",
                                             [&] { return read_optional_string(r); });
      } else if (*key == "tags") {
        set_once<std::optional<std::vector<std::string>>>(r, tags, "tags",
                                                          [&] { return read_optional_strings(r); });
      } else if (*key == "limit") {
        set_once<std::uint64_t>(r, limit, "limit", [&] { return r.read_u64(); });
      } else if (*key == "level") {
        set_once<std::uint32_t>(r, level, "level", [&] { return r.read_u32(); });
      } else if (*key == "type" || *key == "kind") {
        set_once<std::optional<std::string>>(r, kind, "type",
                                             [&] { return read_optional_string(r); });
      } else {
        r.skip_value();
      }
    }
  }
  return Defaults{
      .note = note.value_or(std::nullopt),
      .tags = tags.value_or(std::nullopt),
      .limit = limit.value_or(0),
      .level = level.value_or(7),
      .kind = kind.value_or(std::nullopt),
  };
}

std::optional<std::uint32_t> read_optional_u32(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return r.read_u32();
}

std::optional<bool> read_optional_bool(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return r.read_bool();
}

struct StrictOne {
  std::optional<std::string> only;
};
std::string debug(const StrictOne& s) { return "StrictOne { only: " + debug(s.only) + " }"; }

StrictOne read_strict_one(JsonReader& r) {
  constexpr std::array<std::string_view, 1> kFields{"only"};
  std::optional<std::optional<std::string>> only;
  if (!r.begin_struct("struct StrictOne")) {
    constexpr std::array kDefaults{false};
    read_fields_in_order(r, "struct StrictOne with 1 element", kDefaults,
                         [&](std::size_t) { only = read_optional_string(r); });
  } else {
    while (auto key = r.next_key()) {
      if (*key == "only") {
        set_once<std::optional<std::string>>(r, only, "only",
                                             [&] { return read_optional_string(r); });
      } else {
        r.unknown_field(*key, kFields);
      }
    }
  }
  return StrictOne{.only = only.value_or(std::nullopt)};
}

struct StrictTwo {
  std::optional<std::uint32_t> x;
  std::optional<std::uint32_t> y;
};
std::string debug(const StrictTwo& s) {
  return "StrictTwo { x: " + debug(s.x) + ", y: " + debug(s.y) + " }";
}

StrictTwo read_strict_two(JsonReader& r) {
  constexpr std::array<std::string_view, 2> kFields{"x", "y"};
  std::optional<std::optional<std::uint32_t>> x;
  std::optional<std::optional<std::uint32_t>> y;
  if (!r.begin_struct("struct StrictTwo")) {
    constexpr std::array kDefaults{false, false};
    read_fields_in_order(r, "struct StrictTwo with 2 elements", kDefaults,
                         [&](std::size_t i) { (i == 0 ? x : y) = read_optional_u32(r); });
  } else {
    while (auto key = r.next_key()) {
      if (*key == "x") {
        set_once<std::optional<std::uint32_t>>(r, x, "x", [&] { return read_optional_u32(r); });
      } else if (*key == "y") {
        set_once<std::optional<std::uint32_t>>(r, y, "y", [&] { return read_optional_u32(r); });
      } else {
        r.unknown_field(*key, kFields);
      }
    }
  }
  return StrictTwo{.x = x.value_or(std::nullopt), .y = y.value_or(std::nullopt)};
}

struct StrictThree {
  std::optional<std::string> a;
  std::optional<std::uint32_t> b;
  std::optional<bool> c;
};
std::string debug(const StrictThree& s) {
  return "StrictThree { a: " + debug(s.a) + ", b: " + debug(s.b) + ", c: " + debug(s.c) + " }";
}

StrictThree read_strict_three(JsonReader& r) {
  constexpr std::array<std::string_view, 3> kFields{"a", "b", "c"};
  std::optional<std::optional<std::string>> a;
  std::optional<std::optional<std::uint32_t>> b;
  std::optional<std::optional<bool>> c;
  if (!r.begin_struct("struct StrictThree")) {
    constexpr std::array kDefaults{true, true, true};
    read_fields_in_order(r, "struct StrictThree with 3 elements", kDefaults, [&](std::size_t i) {
      if (i == 0) {
        a = read_optional_string(r);
      } else if (i == 1) {
        b = read_optional_u32(r);
      } else {
        c = read_optional_bool(r);
      }
    });
  } else {
    while (auto key = r.next_key()) {
      if (*key == "a") {
        set_once<std::optional<std::string>>(r, a, "a", [&] { return read_optional_string(r); });
      } else if (*key == "b") {
        set_once<std::optional<std::uint32_t>>(r, b, "b", [&] { return read_optional_u32(r); });
      } else if (*key == "c") {
        set_once<std::optional<bool>>(r, c, "c", [&] { return read_optional_bool(r); });
      } else {
        r.unknown_field(*key, kFields);
      }
    }
  }
  return StrictThree{
      .a = a.value_or(std::nullopt),
      .b = b.value_or(std::nullopt),
      .c = c.value_or(std::nullopt),
  };
}

struct Clothing {
  enum class Kind : std::uint8_t { FullNaked, HalfNaked, Custom };
  Kind kind = Kind::FullNaked;
  std::string custom;
};
std::string debug(const Clothing& c) {
  switch (c.kind) {
  case Clothing::Kind::FullNaked:
    return "FullNaked";
  case Clothing::Kind::HalfNaked:
    return "HalfNaked";
  case Clothing::Kind::Custom:
    return "Custom(" + debug(c.custom) + ")";
  }
  return "";
}

Clothing read_clothing(JsonReader& r) {
  constexpr std::array<std::string_view, 3> kVariants{"full_naked", "half_naked", "custom"};
  const JsonReader::Variant variant = r.begin_variant(kVariants);
  Clothing clothing{.kind = static_cast<Clothing::Kind>(variant.index), .custom = {}};
  if (clothing.kind == Clothing::Kind::Custom) {
    if (!variant.has_payload) {
      r.fail_unplaced("invalid type: unit variant, expected newtype variant");
    }
    clothing.custom = r.read_string();
  } else {
    r.unit_variant(variant);
  }
  r.end_variant(variant);
  return clothing;
}

std::optional<Clothing> read_optional_clothing(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return read_clothing(r);
}

struct Sides {
  std::optional<Clothing> active;
  std::optional<Clothing> passive;
};
std::string debug(const Sides& s) {
  return "Sides { active: " + debug(s.active) + ", passive: " + debug(s.passive) + " }";
}

Sides read_sides(JsonReader& r) {
  constexpr std::array<std::string_view, 2> kFields{"active", "passive"};
  std::optional<std::optional<Clothing>> active;
  std::optional<std::optional<Clothing>> passive;
  if (!r.begin_struct("struct Sides")) {
    constexpr std::array kDefaults{true, true};
    read_fields_in_order(r, "struct Sides with 2 elements", kDefaults, [&](std::size_t i) {
      (i == 0 ? active : passive) = read_optional_clothing(r);
    });
  } else {
    while (auto key = r.next_key()) {
      if (*key == "active") {
        set_once<std::optional<Clothing>>(r, active, "active",
                                          [&] { return read_optional_clothing(r); });
      } else if (*key == "passive") {
        set_once<std::optional<Clothing>>(r, passive, "passive",
                                          [&] { return read_optional_clothing(r); });
      } else {
        r.unknown_field(*key, kFields);
      }
    }
  }
  return Sides{.active = active.value_or(std::nullopt), .passive = passive.value_or(std::nullopt)};
}

struct Remain {
  std::optional<bool> flag;
  Sides sides;
};
std::string debug(const Remain& v) {
  return v.flag ? "Flag(" + debug(*v.flag) + ")" : "Sides(" + debug(v.sides) + ")";
}

// `#[serde(untagged)]`: the value buffered, then each variant tried on it in order.
Remain read_remain(JsonReader& r) {
  const std::string_view content = r.buffer_value();
  const auto attempt = [&](auto read) -> std::optional<Remain> {
    JsonReader sub(content, JsonReader::Source::Str, {.raw_value_key = false});
    try {
      return read(sub);
    } catch (const DecodeFailure&) {
      return std::nullopt;
    }
  };
  if (auto flag =
          attempt([](JsonReader& sub) { return Remain{.flag = sub.read_bool(), .sides = {}}; })) {
    return *flag;
  }
  if (auto sides = attempt(
          [](JsonReader& sub) { return Remain{.flag = std::nullopt, .sides = read_sides(sub)}; })) {
    return *sides;
  }
  r.fail_unplaced("data did not match any variant of untagged enum Remain");
}

struct Inner {
  std::uint32_t x = 0;
  std::optional<std::string> y;
};
std::string debug(const Inner& i) {
  return "Inner { x: " + debug(i.x) + ", y: " + debug(i.y) + " }";
}

Inner read_inner(JsonReader& r) {
  std::optional<std::uint32_t> x;
  std::optional<std::optional<std::string>> y;
  if (!r.begin_struct("struct Inner")) {
    constexpr std::array kDefaults{false, true};
    read_fields_in_order(r, "struct Inner with 2 elements", kDefaults, [&](std::size_t i) {
      if (i == 0) {
        x = r.read_u32();
      } else {
        y = read_optional_string(r);
      }
    });
  } else {
    while (auto key = r.next_key()) {
      if (*key == "x") {
        set_once<std::uint32_t>(r, x, "x", [&] { return r.read_u32(); });
      } else if (*key == "y") {
        set_once<std::optional<std::string>>(r, y, "y", [&] { return read_optional_string(r); });
      } else {
        r.skip_value();
      }
    }
  }
  if (!x) {
    r.missing_field("x");
  }
  return Inner{.x = *x, .y = y.value_or(std::nullopt)};
}

struct Outer {
  Inner inner;
  std::vector<Inner> items;
  std::optional<Clothing> clothing;
  std::optional<std::vector<Clothing>> clothes;
  std::optional<Remain> remain;
  std::optional<core::Value> meta;
  std::optional<core::Uuid> id;
  std::optional<std::map<std::string, std::uint32_t>> labels;
};
std::string debug(const Outer& o) {
  return "Outer { inner: " + debug(o.inner) + ", items: " + debug(o.items) +
         ", clothing: " + debug(o.clothing) + ", clothes: " + debug(o.clothes) +
         ", remain: " + debug(o.remain) + ", meta: " + debug(o.meta) + ", id: " + debug(o.id) +
         ", labels: " + debug(o.labels) + " }";
}

Outer read_outer(JsonReader& r) {
  std::optional<Inner> inner;
  std::optional<std::vector<Inner>> items;
  std::optional<std::optional<Clothing>> clothing;
  std::optional<std::optional<std::vector<Clothing>>> clothes;
  std::optional<std::optional<Remain>> remain;
  std::optional<std::optional<core::Value>> meta;
  std::optional<std::optional<core::Uuid>> id;
  std::optional<std::optional<std::map<std::string, std::uint32_t>>> labels;
  const auto read_items = [&] {
    r.begin_array("a sequence");
    std::vector<Inner> out;
    while (r.next_element()) {
      out.push_back(read_inner(r));
    }
    return out;
  };
  const auto read_clothes = [&] -> std::optional<std::vector<Clothing>> {
    if (r.read_null()) {
      return std::nullopt;
    }
    r.begin_array("a sequence");
    std::vector<Clothing> out;
    while (r.next_element()) {
      out.push_back(read_clothing(r));
    }
    return out;
  };
  const auto read_remain_option = [&] -> std::optional<Remain> {
    if (r.read_null()) {
      return std::nullopt;
    }
    return read_remain(r);
  };
  const auto read_meta = [&] -> std::optional<core::Value> {
    if (r.read_null()) {
      return std::nullopt;
    }
    return r.read_value();
  };
  const auto read_id = [&] -> std::optional<core::Uuid> {
    if (r.read_null()) {
      return std::nullopt;
    }
    return read_uuid(r);
  };
  const auto read_labels = [&] -> std::optional<std::map<std::string, std::uint32_t>> {
    if (r.read_null()) {
      return std::nullopt;
    }
    r.begin_object("a map");
    std::map<std::string, std::uint32_t> out;
    while (auto key = r.next_key()) {
      out[*key] = r.read_u32();
    }
    return out;
  };
  const auto field = [&](std::size_t i) {
    switch (i) {
    case 0:
      inner = read_inner(r);
      break;
    case 1:
      items = read_items();
      break;
    case 2:
      clothing = read_optional_clothing(r);
      break;
    case 3:
      clothes = read_clothes();
      break;
    case 4:
      remain = read_remain_option();
      break;
    case 5:
      meta = read_meta();
      break;
    case 6:
      id = read_id();
      break;
    default:
      labels = read_labels();
      break;
    }
  };
  if (!r.begin_struct("struct Outer")) {
    constexpr std::array kDefaults{false, true, true, true, true, true, true, true};
    read_fields_in_order(r, "struct Outer with 8 elements", kDefaults, field);
  } else {
    constexpr std::array<std::string_view, 8> kFields{
        "inner", "items", "clothing", "clothes", "remain", "meta", "id", "labels",
    };
    std::array<bool, kFields.size()> seen{};
    while (auto key = r.next_key()) {
      const auto* const at = std::ranges::find(kFields, *key);
      if (at == kFields.end()) {
        r.skip_value();
        continue;
      }
      const auto i = static_cast<std::size_t>(at - kFields.begin());
      if (seen.at(i)) {
        r.duplicate_field(*at);
      }
      seen.at(i) = true;
      field(i);
    }
  }
  if (!inner) {
    r.missing_field("inner");
  }
  return Outer{
      .inner = *inner,
      .items = items.value_or(std::vector<Inner>{}),
      .clothing = clothing.value_or(std::nullopt),
      .clothes = clothes.value_or(std::nullopt),
      .remain = remain.value_or(std::nullopt),
      .meta = meta.value_or(std::nullopt),
      .id = id.value_or(std::nullopt),
      .labels = labels.value_or(std::nullopt),
  };
}

enum class Item : std::uint8_t { Flower, Chocolate };
std::string debug(Item item) { return item == Item::Flower ? "Flower" : "Chocolate"; }

Item read_item(JsonReader& r) {
  constexpr std::array<std::string_view, 2> kVariants{"flower", "chocolate"};
  return static_cast<Item>(r.read_unit_variant(kVariants));
}

std::optional<Item> read_optional_item(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return read_item(r);
}

std::optional<std::uint8_t> read_optional_u8(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return r.read_u8();
}

// `#[serde(tag = "type")]`, shaped as upstream's `UserAction`.
struct Action {
  enum class Kind : std::uint8_t { Give, Kiss, DanceTogether };
  Kind kind;
  Item item;
  std::optional<std::string> name;
  std::uint8_t quantity;
  std::optional<std::string> style;
};
std::string debug(const Action& a) {
  switch (a.kind) {
  case Action::Kind::Give:
    return "Give { item: " + debug(a.item) + ", name: " + debug(a.name) +
           ", quantity: " + debug(a.quantity) + " }";
  case Action::Kind::Kiss:
    return "Kiss";
  case Action::Kind::DanceTogether:
    return "DanceTogether { style: " + debug(a.style) + ", name: " + debug(a.name) + " }";
  }
  return "";
}

// The fields of `Action::Give`, from its buffered entries.
Action read_give(JsonReader& r) {
  std::optional<Item> item;
  std::optional<std::optional<std::string>> name;
  std::optional<std::uint8_t> quantity;
  r.begin_struct("struct variant Action::Give");
  while (auto key = r.next_key()) {
    if (*key == "item") {
      set_once<Item>(r, item, "item", [&] { return read_item(r); });
    } else if (*key == "name") {
      set_once<std::optional<std::string>>(r, name, "name",
                                           [&] { return read_optional_string(r); });
    } else if (*key == "quantity") {
      set_once<std::uint8_t>(r, quantity, "quantity", [&] { return r.read_u8(); });
    } else {
      r.skip_value();
    }
  }
  if (!item) {
    r.missing_field("item");
  }
  if (!quantity) {
    r.missing_field("quantity");
  }
  return Action{
      .kind = Action::Kind::Give,
      .item = *item,
      .name = name.value_or(std::nullopt),
      .quantity = *quantity,
      .style = std::nullopt,
  };
}

// The fields of `Action::DanceTogether`, from its buffered entries.
Action read_dance_together(JsonReader& r) {
  std::optional<std::optional<std::string>> style;
  std::optional<std::optional<std::string>> name;
  r.begin_struct("struct variant Action::DanceTogether");
  while (auto key = r.next_key()) {
    if (*key == "style") {
      set_once<std::optional<std::string>>(r, style, "style",
                                           [&] { return read_optional_string(r); });
    } else if (*key == "name") {
      set_once<std::optional<std::string>>(r, name, "name",
                                           [&] { return read_optional_string(r); });
    } else {
      r.skip_value();
    }
  }
  return Action{
      .kind = Action::Kind::DanceTogether,
      .item = Item::Flower,
      .name = name.value_or(std::nullopt),
      .quantity = 0,
      .style = style.value_or(std::nullopt),
  };
}

Action read_action(JsonReader& r) {
  // serde's variant list: an alias comes before its variant's name.
  constexpr std::array<std::string_view, 4> kVariants{
      "give",
      "kiss",
      "ask_for_dance",
      "dance_together",
  };
  const TaggedContent tagged =
      read_internally_tagged(r, "type", kVariants, "internally tagged enum Action");
  std::expected<Action, std::string> action;
  if (tagged.index == 0) {
    action = read_content(tagged.content, &read_give);
  } else if (tagged.index == 1) {
    // A unit variant takes any other fields.
    action = Action{
        .kind = Action::Kind::Kiss,
        .item = Item::Flower,
        .name = std::nullopt,
        .quantity = 0,
        .style = std::nullopt,
    };
  } else {
    action = read_content(tagged.content, &read_dance_together);
  }
  if (!action) {
    r.fail_unplaced(action.error());
  }
  return *action;
}

std::optional<Action> read_optional_action(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return read_action(r);
}

// `flatten`, shaped as upstream's `UserActionView` and `UserActionDto`.
struct ActionDto {
  bool kiss;
  std::optional<Item> item;
  std::optional<std::string> item_kind;
  std::optional<std::string> name;
  std::optional<std::uint8_t> quantity;
};
std::string debug(const ActionDto& d) {
  return std::string{"ActionDto { kind: "} + (d.kiss ? "Kiss" : "Give") +
         ", item: " + debug(d.item) + ", item_kind: " + debug(d.item_kind) +
         ", name: " + debug(d.name) + ", quantity: " + debug(d.quantity) + " }";
}

ActionDto read_action_dto(JsonReader& r) {
  constexpr std::array<std::string_view, 2> kKinds{"give", "kiss"};
  std::optional<bool> kiss;
  std::optional<std::optional<Item>> item;
  std::optional<std::optional<std::string>> item_kind;
  std::optional<std::optional<std::string>> name;
  std::optional<std::optional<std::uint8_t>> quantity;
  r.begin_struct("struct ActionDto");
  while (auto key = r.next_key()) {
    if (*key == "type") {
      set_once<bool>(r, kiss, "type", [&] { return r.read_unit_variant(kKinds) == 1; });
    } else if (*key == "item") {
      set_once<std::optional<Item>>(r, item, "item", [&] { return read_optional_item(r); });
    } else if (*key == "kind") {
      set_once<std::optional<std::string>>(r, item_kind, "kind",
                                           [&] { return read_optional_string(r); });
    } else if (*key == "name") {
      set_once<std::optional<std::string>>(r, name, "name",
                                           [&] { return read_optional_string(r); });
    } else if (*key == "quantity") {
      set_once<std::optional<std::uint8_t>>(r, quantity, "quantity",
                                            [&] { return read_optional_u8(r); });
    } else {
      r.skip_value();
    }
  }
  if (!kiss) {
    r.missing_field("type");
  }
  return ActionDto{
      .kiss = *kiss,
      .item = item.value_or(std::nullopt),
      .item_kind = item_kind.value_or(std::nullopt),
      .name = name.value_or(std::nullopt),
      .quantity = quantity.value_or(std::nullopt),
  };
}

enum class Response : std::uint8_t { Accept, Refuse };
std::string debug(Response r) { return r == Response::Accept ? "Accept" : "Refuse"; }

std::optional<Response> read_optional_response(JsonReader& r) {
  constexpr std::array<std::string_view, 2> kVariants{"accept", "refuse"};
  if (r.read_null()) {
    return std::nullopt;
  }
  return static_cast<Response>(r.read_unit_variant(kVariants));
}

struct View {
  ActionDto action;
  std::optional<Response> response;
};
std::string debug(const View& v) {
  return "View { action: " + debug(v.action) + ", response: " + debug(v.response) + " }";
}

// A struct with a `flatten`ed field is read as a map: the keys it names itself as usual, the rest
// buffered for the flattened struct, which is read once the map has ended.
View read_view(JsonReader& r) {
  std::optional<std::optional<Response>> response;
  ContentMap rest;
  r.begin_object("struct View");
  while (auto key = r.next_key()) {
    if (*key == "response") {
      set_once<std::optional<Response>>(r, response, "response",
                                        [&] { return read_optional_response(r); });
    } else {
      rest.add(r, *key);
    }
  }
  auto action = read_content(rest.text(), &read_action_dto);
  if (!action) {
    r.fail(action.error());
  }
  return View{.action = *action, .response = response.value_or(std::nullopt)};
}

std::optional<View> read_optional_view(JsonReader& r) {
  if (r.read_null()) {
    return std::nullopt;
  }
  return read_view(r);
}

struct Holder {
  std::optional<Action> action;
  std::vector<Action> actions;
  std::optional<View> view;
  std::uint32_t n;
};
std::string debug(const Holder& h) {
  return "Holder { action: " + debug(h.action) + ", actions: " + debug(h.actions) +
         ", view: " + debug(h.view) + ", n: " + debug(h.n) + " }";
}

Holder read_holder(JsonReader& r) {
  std::optional<std::optional<Action>> action;
  std::optional<std::vector<Action>> actions;
  std::optional<std::optional<View>> view;
  std::optional<std::uint32_t> n;
  const auto read_actions = [&] {
    r.begin_array("a sequence");
    std::vector<Action> out;
    while (r.next_element()) {
      out.push_back(read_action(r));
    }
    return out;
  };
  if (!r.begin_struct("struct Holder")) {
    constexpr std::array kDefaults{true, true, true, true};
    read_fields_in_order(r, "struct Holder with 4 elements", kDefaults, [&](std::size_t i) {
      if (i == 0) {
        action = read_optional_action(r);
      } else if (i == 1) {
        actions = read_actions();
      } else if (i == 2) {
        view = read_optional_view(r);
      } else {
        n = r.read_u32();
      }
    });
  } else {
    while (auto key = r.next_key()) {
      if (*key == "action") {
        set_once<std::optional<Action>>(r, action, "action",
                                        [&] { return read_optional_action(r); });
      } else if (*key == "actions") {
        set_once<std::vector<Action>>(r, actions, "actions", read_actions);
      } else if (*key == "view") {
        set_once<std::optional<View>>(r, view, "view", [&] { return read_optional_view(r); });
      } else if (*key == "n") {
        set_once<std::uint32_t>(r, n, "n", [&] { return r.read_u32(); });
      } else {
        r.skip_value();
      }
    }
  }
  return Holder{
      .action = action.value_or(std::nullopt),
      .actions = actions.value_or(std::vector<Action>{}),
      .view = view.value_or(std::nullopt),
      .n = n.value_or(0),
  };
}

template <class T> Line typed_result(std::string_view bytes, T (*read)(JsonReader&)) {
  const auto decoded = from_slice_with_path(bytes, read, {.raw_value_key = true});
  if (decoded) {
    return Line{{"ok", debug(*decoded)}};
  }
  const DecodeError& error = decoded.error().error;
  return Line{
      {
          "err",
          {
              {"display", path_prefixed(decoded.error().path, error)},
              {"inner", to_string(error)},
              {"category", category_name(error.category)},
          },
      },
  };
}

Line typed_result(std::string_view probe, std::string_view bytes) {
  if (probe == "Plain") {
    return typed_result(bytes, &read_plain);
  }
  if (probe == "Defaults") {
    return typed_result(bytes, &read_defaults);
  }
  if (probe == "StrictOne") {
    return typed_result(bytes, &read_strict_one);
  }
  if (probe == "StrictTwo") {
    return typed_result(bytes, &read_strict_two);
  }
  if (probe == "StrictThree") {
    return typed_result(bytes, &read_strict_three);
  }
  if (probe == "Clothing") {
    return typed_result(bytes, &read_clothing);
  }
  if (probe == "Remain") {
    return typed_result(bytes, &read_remain);
  }
  if (probe == "Action") {
    return typed_result(bytes, &read_action);
  }
  if (probe == "View") {
    return typed_result(bytes, &read_view);
  }
  if (probe == "Holder") {
    return typed_result(bytes, &read_holder);
  }
  return typed_result(bytes, &read_outer);
}

std::string body_of(const Line& line) {
  if (line.contains("hex")) {
    return unhex(line["hex"].get<std::string>());
  }
  if (line.contains("spaces")) {
    std::string spaces(line["spaces"].get<std::size_t>(), ' ');
    return spaces;
  }
  return line["text"].get<std::string>();
}

// ---- write.float -------------------------------------------------------------------------------

constexpr std::size_t kF32Chunks = 512;

std::string f32_chunk_digest(std::uint32_t chunk) {
  const std::uint32_t base = ((chunk / 256U) << 31U) | ((chunk % 256U) << 23U);
  Fnv1a digest;
  for (std::uint32_t mantissa = 0; mantissa < (1U << 23U); ++mantissa) {
    digest.feed(f32_text(std::bit_cast<float>(base | mantissa)));
    digest.feed("\n");
  }
  return digest.hex();
}

double f64_sweep_value(SplitMix64& rng, std::uint64_t i) {
  if (i % 2 == 0) {
    return std::bit_cast<double>(rng.next());
  }
  const std::uint64_t digits = 1 + rng.below(17);
  std::uint64_t bound = 1;
  for (std::uint64_t k = 0; k < digits; ++k) {
    bound *= 10;
  }
  const std::uint64_t m = rng.below(bound);
  const auto e = static_cast<std::int64_t>(rng.below(41)) - 20;
  const std::string decimal = std::to_string(m) + "e" + std::to_string(e);
  return std::strtod(decimal.c_str(), nullptr);
}

std::string written(double x) { return StructWriter{}.value(x).text(); }
std::string written(float x) { return StructWriter{}.value(x).text(); }

// ---- write.struct ------------------------------------------------------------------------------

struct Frame {
  std::string kind;
  std::uint32_t n;
  double ratio;
  float small;
  std::optional<std::string> note;
  std::optional<std::string> skipped;
  std::vector<std::int64_t> list;
  bool flag;
  bool shown;
  core::Value meta;
};

// The generator's `frame(ratio, small)`: every field that can be left out is.
Frame frame(double ratio, float small) {
  return Frame{
      .kind = "k",
      .n = 1,
      .ratio = ratio,
      .small = small,
      .note = std::nullopt,
      .skipped = std::nullopt,
      .list = {},
      .flag = false,
      .shown = false,
      .meta = core::Value::parse(R"({"b":1,"a":[true,null]})"),
  };
}

std::string frame_text(const Frame& f) {
  StructWriter w;
  w.begin_object()
      .field("kind")
      .value(f.kind)
      .field("n")
      .value(f.n)
      .field("ratio")
      .value(f.ratio)
      .field("small")
      .value(f.small)
      .field("note")
      .value(f.note)
      .skip_if(!f.skipped)
      .field("skipped")
      .value(f.skipped)
      .skip_if(f.list.empty())
      .field("list")
      .begin_array();
  for (const std::int64_t x : f.list) {
    w.value(x);
  }
  w.end_array()
      .skip_if(!f.flag)
      .field("flag")
      .value(f.flag)
      .skip_if(!f.shown)
      .field("shown")
      .value(f.shown)
      .field("meta")
      .value(f.meta)
      .end_object();
  return std::move(w).text();
}

void write_clothing(StructWriter& w, const Clothing& c) {
  if (c.kind == Clothing::Kind::Custom) {
    w.begin_object().field("custom").value(c.custom).end_object();
  } else {
    w.value(c.kind == Clothing::Kind::FullNaked ? "full_naked" : "half_naked");
  }
}

void write_sides(StructWriter& w, const Sides& s) {
  w.begin_object();
  for (const auto& [name, side] : {std::pair{"active", &s.active}, {"passive", &s.passive}}) {
    w.skip_if(!*side).field(name);
    if (*side) {
      write_clothing(w, **side);
    } else {
      w.value(nullptr);
    }
  }
  w.end_object();
}

std::map<std::string, std::string, std::less<>> struct_texts() {
  std::map<std::string, std::string, std::less<>> texts;
  texts["frame.skipped"] = frame_text(frame(0.5, 0.7F));
  texts["frame.full"] = frame_text(Frame{
      .kind = "a\"b\\c\n\x01\x7f\xc3\xa9",
      .n = 4294967295U,
      .ratio = -0.0,
      .small = 1e-7F,
      .note = "n",
      .skipped = "",
      .list = {1, -2},
      .flag = true,
      .shown = true,
      .meta = nullptr,
  });
  texts["frame.not_finite"] = frame_text(
      frame(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<float>::infinity()));
  texts["frame.large_floats"] = frame_text(frame(1e16, 1e13F));
  {
    StructWriter w;
    write_clothing(w, Clothing{.kind = Clothing::Kind::FullNaked, .custom = {}});
    texts["clothing.unit"] = w.text();
  }
  {
    StructWriter w;
    write_clothing(w, Clothing{.kind = Clothing::Kind::Custom, .custom = "jeans"});
    texts["clothing.newtype"] = w.text();
  }
  texts["proto.meta"] = StructWriter{}
                            .begin_object()
                            .field("type")
                            .value("meta")
                            .field("session_id")
                            .value("s")
                            .field("n")
                            .value(std::numeric_limits<std::uint64_t>::max())
                            .end_object()
                            .text();
  texts["proto.delta"] = StructWriter{}
                             .begin_object()
                             .field("type")
                             .value("delta")
                             .field("text")
                             .value("line\nnext\xe2\x80\xa8")
                             .end_object()
                             .text();
  texts["proto.done"] =
      StructWriter{}.begin_object().field("type").value("done").end_object().text();
  const auto final_text = [](const std::optional<std::string>& error, const Clothing& clothing) {
    StructWriter w;
    w.begin_object().field("type").value("final").skip_if(!error).field("error").value(error).field(
        "clothing");
    write_clothing(w, clothing);
    w.end_object();
    return std::move(w).text();
  };
  texts["proto.final_without_error"] =
      final_text(std::nullopt, Clothing{.kind = Clothing::Kind::FullNaked, .custom = {}});
  texts["proto.final_with_error"] =
      final_text("e", Clothing{.kind = Clothing::Kind::Custom, .custom = "c"});
  texts["remain.flag"] = StructWriter{}.value(true).text();
  {
    StructWriter w;
    write_sides(w, Sides{
                       .active = std::nullopt,
                       .passive = Clothing{.kind = Clothing::Kind::FullNaked, .custom = {}},
                   });
    texts["remain.sides"] = w.text();
  }
  texts["view.flatten"] = StructWriter{}
                              .begin_object()
                              .field("type")
                              .value("give")
                              .field("name")
                              .value(std::optional<std::string>{})
                              .skip_if(false)
                              .field("response")
                              .value("accepted")
                              .end_object()
                              .text();
  {
    StructWriter w;
    w.begin_object().field("frames").begin_array();
    w.begin_object().field("type").value("done").end_object();
    w.begin_object().field("type").value("delta").field("text").value("d").end_object();
    w.end_array().field("empty").begin_array().end_array().field("remains").begin_array();
    w.value(false);
    write_sides(w, Sides{});
    w.end_array().end_object();
    texts["batch"] = w.text();
  }
  return texts;
}

} // namespace

TEST_CASE("json_golden::the sweep sequence and digest match their reference values") {
  SplitMix64 rng{0};
  CHECK(rng.next() == 0xE220A8397B1DCDAFU);
  CHECK(rng.next() == 0x6E789E6AA1B965F4U);
  CHECK(Fnv1a{}.hex() == "cbf29ce484222325");
  Fnv1a a;
  a.feed("a");
  CHECK(a.hex() == "af63dc4c8601ec8c");
}

TEST_CASE("json_golden::read value") {
  std::size_t cases = 0;
  for (const Line& line : golden("read.value")) {
    if (!line.contains("id")) {
      break;
    }
    ++cases;
    const std::string id = line["id"].get<std::string>();
    const std::string bytes = body_of(line);
    INFO(id);
    if (line.contains("text")) {
      CHECK(value_result(parse_value(bytes, {.raw_value_key = true})) == line["str"]);
      CHECK(value_result(parse_value(bytes, {.raw_value_key = false})) == line["plain_str"]);
    }
    CHECK(value_result(parse_value_slice(bytes, {.raw_value_key = true})) == line["slice"]);
    CHECK(value_result(parse_value_slice(bytes, {.raw_value_key = false})) == line["plain_slice"]);
  }
  CHECK(cases > 100);
}

TEST_CASE("json_golden::read value sweep") {
  const std::vector<Line> lines = golden("read.value");
  const auto header =
      std::ranges::find_if(lines, [](const Line& l) { return l.contains("sweep"); });
  REQUIRE(header != lines.end());
  const Line& sweep = (*header)["sweep"];
  std::vector<std::string> docs;
  for (const auto& doc : sweep["docs"]) {
    docs.push_back(unhex(doc.get<std::string>()));
  }
  const std::string alphabet = unhex(sweep["alphabet"].get<std::string>());
  const auto chunk = sweep["chunk"].get<std::uint64_t>();
  SplitMix64 rng{sweep["seed"].get<std::uint64_t>()};
  std::size_t chunks = 0;
  for (auto it = header + 1; it != lines.end(); ++it, ++chunks) {
    Fnv1a digest;
    for (std::uint64_t k = 0; k < chunk; ++k) {
      digest.feed(sweep_output(mutate(rng, docs, alphabet)));
    }
    INFO("first chunk whose digest differs: " << (*it)["chunk"].get<std::uint64_t>());
    REQUIRE(digest.hex() == (*it)["digest"].get<std::string>());
  }
  CHECK(chunks * chunk == sweep["cases"].get<std::uint64_t>());
}

TEST_CASE("json_golden::read typed") {
  std::size_t cases = 0;
  for (const Line& line : golden("read.typed")) {
    if (line["result"].is_null()) {
      continue;
    }
    ++cases;
    INFO(line["id"].get<std::string>());
    CHECK(typed_result(line["probe"].get<std::string>(), body_of(line)) == line["result"]);
  }
  CHECK(cases > 100);
}

TEST_CASE("json_golden::write float") {
  std::size_t cases = 0;
  for (const Line& line : golden("write.float")) {
    if (line.contains("f64") && line.contains("text")) {
      const auto bits = std::stoull(line["f64"].get<std::string>(), nullptr, 16);
      INFO(line["f64"].get<std::string>());
      CHECK(written(std::bit_cast<double>(bits)) == line["text"].get<std::string>());
      ++cases;
    } else if (line.contains("f32") && line.contains("text")) {
      const auto bits =
          static_cast<std::uint32_t>(std::stoul(line["f32"].get<std::string>(), nullptr, 16));
      INFO(line["f32"].get<std::string>());
      CHECK(written(std::bit_cast<float>(bits)) == line["text"].get<std::string>());
      ++cases;
    }
  }
  CHECK(cases > 100);
}

TEST_CASE("json_golden::write float f64 sweep") {
  const std::vector<Line> lines = golden("write.float");
  const auto header =
      std::ranges::find_if(lines, [](const Line& l) { return l.contains("f64_sweep"); });
  REQUIRE(header != lines.end());
  const Line& sweep = (*header)["f64_sweep"];
  const auto chunk = sweep["chunk"].get<std::uint64_t>();
  SplitMix64 rng{sweep["seed"].get<std::uint64_t>()};
  std::uint64_t i = 0;
  std::size_t chunks = 0;
  for (auto it = header + 1; it != lines.end() && it->contains("f64_chunk"); ++it, ++chunks) {
    Fnv1a digest;
    for (std::uint64_t k = 0; k < chunk; ++k, ++i) {
      digest.feed(written(f64_sweep_value(rng, i)));
      digest.feed("\n");
    }
    INFO("first chunk whose digest differs: " << (*it)["f64_chunk"].get<std::uint64_t>());
    REQUIRE(digest.hex() == (*it)["digest"].get<std::string>());
  }
  CHECK(chunks * chunk == sweep["cases"].get<std::uint64_t>());
}

// Every f32 takes minutes unoptimised; there a chunk (one sign and exponent) of each kind is
// checked: zero and the subnormals, the edges of fixed notation (2^-20 and 2^40), around 1, the
// largest finite, infinities and NaNs, and negatives.
std::vector<std::uint32_t> f32_chunks() {
#ifdef __OPTIMIZE__
  std::vector<std::uint32_t> chunks(kF32Chunks);
  std::iota(chunks.begin(), chunks.end(), 0U);
  return chunks;
#else
  return {0, 107, 127, 167, 254, 255, 383};
#endif
}

TEST_CASE("json_golden::write float every f32", "[slow]") {
  std::vector<std::string> expected(kF32Chunks);
  for (const Line& line : golden("write.float")) {
    if (line.contains("f32_chunk")) {
      expected.at(line["f32_chunk"].get<std::size_t>()) = line["digest"].get<std::string>();
    }
  }
  const std::vector<std::uint32_t> chunks = f32_chunks();
  std::vector<std::string> digests(chunks.size());
  const std::size_t threads = std::max(1U, std::thread::hardware_concurrency());
  std::vector<std::thread> pool;
  pool.reserve(threads);
  for (std::size_t t = 0; t < threads; ++t) {
    pool.emplace_back([&chunks, &digests, t, threads] {
      for (std::size_t k = t; k < chunks.size(); k += threads) {
        digests[k] = f32_chunk_digest(chunks[k]);
      }
    });
  }
  for (std::thread& thread : pool) {
    thread.join();
  }
  for (std::size_t k = 0; k < chunks.size(); ++k) {
    INFO("first chunk whose digest differs: " << chunks[k]);
    REQUIRE(digests[k] == expected[chunks[k]]);
  }
}

TEST_CASE("json_golden::write value") {
  for (const Line& line : golden("write.value")) {
    INFO(line["id"].get<std::string>());
    const auto value = parse_value(line["input"].get<std::string>());
    REQUIRE(value);
    CHECK(value_text(*value) == line["text"].get<std::string>());
    CHECK(StructWriter{}.value(*value).text() == line["text"].get<std::string>());
  }
}

TEST_CASE("json_golden::write pretty") {
  for (const Line& line : golden("write.pretty")) {
    INFO(line["id"].get<std::string>());
    const auto value = parse_value(line["input"].get<std::string>());
    REQUIRE(value);
    CHECK(pretty_text(*value) == line["text"].get<std::string>());
  }
}

TEST_CASE("json_golden::write struct") {
  const auto texts = struct_texts();
  std::size_t cases = 0;
  for (const Line& line : golden("write.struct")) {
    const std::string id = line["id"].get<std::string>();
    INFO(id);
    const auto text = texts.find(id);
    REQUIRE(text != texts.end());
    CHECK(text->second == line["text"].get<std::string>());
    ++cases;
  }
  CHECK(cases == texts.size());
}

TEST_CASE("json_golden::uuid parse") {
  for (const Line& line : golden("uuid.parse")) {
    const std::string input = line["input"].get<std::string>();
    INFO(input);
    const auto parsed = core::Uuid::parse_str(input);
    if (line.contains("ok")) {
      REQUIRE(parsed);
      CHECK(parsed->to_string() == line["ok"].get<std::string>());
    } else {
      REQUIRE(!parsed.has_value());
      CHECK(parsed.error().to_string() == line["err"].get<std::string>());
    }
  }
}

TEST_CASE("json_golden::time parse") {
  const auto check = [](const std::expected<Timestamp, TimeParseError>& parsed, const Line& want) {
    if (want.contains("ok")) {
      REQUIRE(parsed);
      CHECK(format_rfc3339(*parsed) == want["ok"].get<std::string>());
    } else {
      REQUIRE(!parsed.has_value());
      CHECK(core::to_string(parsed.error()) == want["err"].get<std::string>());
    }
  };
  for (const Line& line : golden("time.parse")) {
    const std::string input = line["input"].get<std::string>();
    INFO(input);
    check(try_parse_rfc3339(input), line["relaxed"]);
    check(parse_rfc3339_strict(input), line["strict"]);
  }
}

TEST_CASE("json_golden::base64 codec") {
  const auto check = [](std::string_view text, const base64::Engine& engine, const Line& want) {
    const auto decoded = base64::decode(text, engine);
    if (want.contains("ok")) {
      REQUIRE(decoded);
      CHECK(*decoded == unhex(want["ok"].get<std::string>()));
    } else {
      REQUIRE(!decoded.has_value());
      CHECK(base64::to_string(decoded.error()) == want["err"].get<std::string>());
    }
  };
  for (const Line& line : golden("base64")) {
    if (line.contains("bytes")) {
      const std::string bytes = unhex(line["bytes"].get<std::string>());
      INFO(line["bytes"]);
      CHECK(base64::encode(bytes, base64::STANDARD) == line["standard"].get<std::string>());
      CHECK(base64::encode(bytes, base64::URL_SAFE_NO_PAD) == line["url_safe"].get<std::string>());
      CHECK(base64::encode(bytes, base64::URL_SAFE_ANY_PAD) == line["url_safe"].get<std::string>());
      continue;
    }
    const std::string text = line["text"].get<std::string>();
    INFO(text);
    check(text, base64::STANDARD, line["standard"]);
    check(text, base64::URL_SAFE_NO_PAD, line["url_safe"]);
    check(text, base64::URL_SAFE_ANY_PAD, line["either_padding"]);
  }
}

// Every code point, in the ranges `is_alphanumeric` accepts.
TEST_CASE("json_golden::char alphanumeric") {
  const auto lines = golden("char.alphanumeric");
  REQUIRE(lines.size() == 1);
  Line ranges = Line::array();
  bool open = false;
  for (char32_t c = 0; c <= 0x10FFFF; ++c) {
    if (!is_alphanumeric(c)) {
      open = false;
      continue;
    }
    if (open) {
      ranges.back()[1] = static_cast<std::uint32_t>(c);
    } else {
      ranges.push_back(Line::array({static_cast<std::uint32_t>(c), static_cast<std::uint32_t>(c)}));
      open = true;
    }
  }
  CHECK(ranges == lines[0]["ranges"]);
}

} // namespace eros::core::json
