// SPDX-License-Identifier: MIT
// Upstream's `byoc.rs`: admission, the ticket of a key, and opening a sealed card. AES-256-GCM is
// held against the `aes.gcm` goldens of `tools/json-golden`.

#include "byoc.hpp"
#include "error.hpp"
#include "support/app_test.hpp"
#include "support/repo_test.hpp"
#include "support/sealed_card.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/beast/http/message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace byoc = eros::server::byoc;
namespace persona = eros::store::repo::persona;
using eros::core::Uuid;
using eros::core::Value;
using eros::server::AppError;
using eros::server::testing::card_json;
using eros::server::testing::run_until_done;
using eros::server::testing::seal;
using eros::server::testing::test_state;
using eros::store::testing::id;
using eros::store::testing::must;
using Key = std::array<std::uint8_t, 32>;

std::string unhex(const std::string& hex) {
  std::string bytes;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    bytes += static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16));
  }
  return bytes;
}

Key filled(std::uint8_t byte) {
  Key key{};
  key.fill(byte);
  return key;
}

// The status, code and message of a refused read.
struct Refusal {
  unsigned status = 0;
  std::string code;
  std::string message;

  bool operator==(const Refusal&) const = default;
};
Refusal refusal(const AppError& error) {
  REQUIRE(error.kind == AppError::Kind::StreamPre);
  CHECK(error.pre.user_message == "请求无效");
  return {
      .status = error.pre.status,
      .code = std::string{error.pre.code},
      .message = error.pre.message,
  };
}
Refusal refused(const Key& key, std::string_view sealed) {
  const auto card = byoc::open_card(key, sealed);
  REQUIRE_FALSE(card.has_value());
  return refusal(card.error());
}

// What `parse_card_v1` says to `card`; `ok` for a card it takes.
std::string verdict(const Value& card) {
  const auto parsed = byoc::parse_card_v1(card.dump());
  return parsed ? "ok" : std::string{parsed.error()};
}
Value card_of(Value data, std::string_view version = "1") {
  Value card = {{"spec", "eros-character"}, {"spec_version", version}};
  card["data"] = std::move(data);
  return card;
}

} // namespace

TEST_CASE("byoc::aes_256_gcm_opens_what_aes_gcm_opens") {
  std::ifstream in(std::filesystem::path{EROS_REPO_ROOT} / "core/tests/goldens/json/aes.gcm.jsonl");
  REQUIRE(in.good());
  std::size_t opened = 0;
  std::size_t refused = 0;
  for (std::string text; std::getline(in, text);) {
    const auto line = nlohmann::json::parse(text);
    INFO(text);
    const std::string key = unhex(line["key"].get<std::string>());
    const std::string nonce = unhex(line["nonce"].get<std::string>());
    const std::string sealed = unhex(line["sealed"].get<std::string>());
    const auto plaintext = byoc::aes_256_gcm_open(
        std::span(reinterpret_cast<const std::uint8_t*>(key.data()), key.size()), nonce, sealed);
    if (line["opened"].is_null()) {
      CHECK(plaintext == std::nullopt);
      ++refused;
    } else {
      CHECK(plaintext == unhex(line["opened"].get<std::string>()));
      ++opened;
    }
  }
  CHECK(opened == 17);
  CHECK(refused == 80);
}

TEST_CASE("byoc::admit_returns_the_key_the_caller_presented") {
  const std::string own(32, 'o');
  const std::string super(32, 's');
  const std::array<std::string_view, 2> keys{own, super};
  boost::beast::http::request_header<> head;
  const auto refused_as = [&](std::span<const std::string_view> with) {
    const auto admitted = byoc::admit(with, head);
    REQUIRE_FALSE(admitted.has_value());
    return refusal(admitted.error());
  };
  const Refusal wrong{
      .status = 403,
      .code = "byoc_forbidden",
      .message = "byoc caller secret missing or wrong",
  };
  CHECK(refused_as(keys) == wrong);
  head.set("X-Byoc-Caller-Secret", std::string(32, 't'));
  CHECK(refused_as(keys) == wrong);
  for (const std::string& key : {super, own}) {
    head.set("X-Byoc-Caller-Secret", key);
    CHECK(byoc::admit(keys, head) == key);
  }
  CHECK(refused_as({}) == Refusal{
                              .status = 403,
                              .code = "byoc_forbidden",
                              .message = "byoc is not enabled on this deployment",
                          });
}

TEST_CASE("byoc::ticket_binds_secret_user_and_key") {
  const std::string secret(32, 's');
  const Uuid user = id("00000000-0000-0000-0000-0000000000c1");
  Key key{};
  for (std::uint8_t next = 0; std::uint8_t& byte : key) {
    byte = next++;
  }
  const auto ticket = byoc::ticket(secret, user, key);
  // Python's `hmac` over the same bytes.
  const std::string expected =
      unhex("ddacd8dc9b8f5cf05f4787e4e8944c5701e3012291d13c99a98c7b76078d5549");
  CHECK(std::ranges::equal(
      ticket, expected, [](std::uint8_t a, char b) { return a == static_cast<std::uint8_t>(b); }));

  CHECK(byoc::verify_ticket(secret, user, key, ticket));
  CHECK_FALSE(byoc::verify_ticket(std::string(32, 't'), user, key, ticket));
  CHECK_FALSE(byoc::verify_ticket(secret, id("00000000-0000-0000-0000-0000000000c2"), key, ticket));
  CHECK_FALSE(byoc::verify_ticket(secret, user, filled(4), ticket));
  CHECK_FALSE(byoc::verify_ticket(secret, user, key, std::span(ticket).first(31)));
  CHECK_FALSE(byoc::verify_ticket(secret, user, key, {}));

  CHECK(byoc::mint_key() != byoc::mint_key());
}

TEST_CASE("byoc::a_sealed_card_opens") {
  const Key key = filled(7);
  std::string sealed =
      seal(key, card_json("Aria", "You are Aria", {{"appearance", "auburn hair"}}));
  const auto card = byoc::open_card(key, sealed);
  REQUIRE(card);
  CHECK(card->name == "Aria");
  CHECK(card->system_prompt == "You are Aria");
  CHECK(card->tip_personality == std::nullopt);
  CHECK(card->art_metadata == Value{{"appearance", "auburn hair"}});

  // Padding is accepted, and changes nothing.
  REQUIRE(sealed.size() % 4 != 0);
  while (sealed.size() % 4 != 0) {
    sealed += '=';
  }
  CHECK(byoc::open_card(key, sealed).has_value());
}

TEST_CASE("byoc::what_does_not_open") {
  const Refusal malformed{
      .status = 400,
      .code = "invalid_payload",
      .message = "character must be a base64url sealed card of at most 96 KiB",
  };
  const Refusal rejected{
      .status = 403,
      .code = "byoc_card_rejected",
      .message = "character does not open under this instance's key",
  };
  const Key key = filled(1);
  CHECK(refused(key, "") == malformed);
  CHECK(refused(key, "!!!not-base64!!!") == malformed);
  CHECK(refused(key, byoc::b64_encode(std::vector<std::uint8_t>(27))) == malformed);
  CHECK(refused(key, byoc::b64_encode(std::vector<std::uint8_t>(28))) == rejected);
  // The limit is on the text: 98304 characters decode to a card that is then tried.
  CHECK(refused(key, std::string(98'304, 'A')) == rejected);
  CHECK(refused(key, std::string(98'305, 'A')) == malformed);

  const std::string sealed = seal(key, card_json("A", "p"));
  CHECK(refused(filled(2), sealed) == rejected);
  std::string tampered = sealed;
  tampered[20] = tampered[20] == 'A' ? 'B' : 'A';
  CHECK(refused(key, tampered) == rejected);
  const auto short_key = byoc::open_card(std::span(key).first(31), sealed);
  REQUIRE_FALSE(short_key.has_value());
  CHECK(refusal(short_key.error()) == rejected);
}

TEST_CASE("byoc::the_plaintext_limit_is_64_kib") {
  const Key key = filled(7);
  const std::size_t base = card_json("A", "").size();
  const std::string at = card_json("A", std::string(65'536 - base, 'x'));
  REQUIRE(at.size() == 65'536);
  CHECK(byoc::open_card(key, seal(key, at)).has_value());
  const std::string over = card_json("A", std::string(65'537 - base, 'x'));
  CHECK(refused(key, seal(key, over)) == Refusal{
                                             .status = 400,
                                             .code = "invalid_payload",
                                             .message = "character plaintext exceeds 64 KiB",
                                         });
}

TEST_CASE("byoc::parse_card_v1_rules") {
  const Value data = {{"name", "A"}, {"system_prompt", "p"}};
  for (const char* version : {
           "1",
           "1.1",
           "1.2",
           "1.3",
           "1.4",
           "1.5",
           "1.6",
           "1.6.1",
           "1.6.2",
           "1.7",
           "1.7.1",
           "1.7.2",
           "1.7.3",
       }) {
    CHECK(verdict(card_of(data, version)) == "ok");
  }
  for (const char* version : {"", "2", "1.0", "1.8", "1.7.4", "1.6.3", "1.7 "}) {
    CHECK(verdict(card_of(data, version)) == "unsupported spec_version");
  }
  const auto with = [&data](const char* key, Value value) {
    Value changed = data;
    changed[key] = std::move(value);
    return card_of(std::move(changed));
  };

  // Absent and null are the same, for either optional field.
  for (const Value& card : {card_of(data), with("art_metadata", nullptr)}) {
    const auto parsed = byoc::parse_card_v1(card.dump());
    REQUIRE(parsed);
    CHECK(parsed->art_metadata == Value::object());
  }
  CHECK(verdict(with("tip_personality", nullptr)) == "ok");
  const auto shy = byoc::parse_card_v1(with("tip_personality", " ").dump());
  REQUIRE(shy);
  CHECK(shy->tip_personality == " ");

  for (const char* text : {"", "{", "{} x", "\xff", R"({"spec":"\ud800"})"}) {
    CHECK(byoc::parse_card_v1(text).error() == "not valid JSON");
  }
  // The 128th nested array is over serde_json's recursion limit.
  CHECK(byoc::parse_card_v1(std::string(128, '[') + std::string(128, ']')).error() ==
        "not valid JSON");
  CHECK(verdict(Value::array()) == "not a JSON object");
  CHECK(verdict(Value::object()) == "spec must be \"eros-character\"");
  CHECK(verdict({{"spec", "chara_card_v2"}, {"spec_version", "1"}}) ==
        "spec must be \"eros-character\"");
  CHECK(verdict({{"spec", "eros-character"}, {"spec_version", 1}}) == "unsupported spec_version");
  Value more = card_of(data);
  more["x"] = 1;
  CHECK(verdict(more) == "unknown top-level field");
  CHECK(verdict({{"spec", "eros-character"}, {"spec_version", "1"}}) == "data must be an object");
  CHECK(verdict(card_of(Value::array())) == "data must be an object");
  CHECK(verdict(with("lorebook", Value::array())) == "unknown field in data");
  // U+3000 is white space too.
  CHECK(verdict(with("name", " \t\u3000")) == "data.name must be a non-blank string");
  CHECK(verdict(with("name", 5)) == "data.name must be a non-blank string");
  CHECK(verdict(card_of({{"name", "A"}})) == "data.system_prompt must be a non-blank string");
  CHECK(verdict(with("tip_personality", 3)) == "data.tip_personality must be a string or null");
  CHECK(verdict(with("art_metadata", Value::array())) ==
        "data.art_metadata must be an object or null");
  // Of a key given twice the last counts.
  CHECK(byoc::parse_card_v1(R"({"spec":"x","spec":"eros-character","spec_version":"1","data":)"
                            R"({"name":" ","name":"B","system_prompt":"p"}})")
            .has_value());
}

TEST_CASE("byoc::errors_never_quote_the_card") {
  const Key key = filled(7);
  const std::string marker = "CARD-TEXT-MARKER";
  Value unknown = {{"name", marker}, {"system_prompt", "p"}};
  unknown[marker] = 1;
  for (const std::string& plaintext : {R"({"spec":")" + marker + '"', card_of(unknown).dump()}) {
    const Refusal error = refused(key, seal(key, plaintext));
    CHECK(error.message.starts_with("character: "));
    CHECK_FALSE(error.message.contains(marker));
  }
}

TEST_CASE("byoc::load_instance_and_into_persona", "[db]") {
  const eros::store::testing::TestDatabase database;
  asio::io_context io;
  const auto pool = run_until_done(io, eros::store::testing::seeded_pool(database.url(), ""));
  const auto state = test_state(pool);
  const Uuid owner = id("00000000-0000-0000-0000-0000000000c1");
  const Uuid genome = id("00000000-0000-0000-0000-0000000000b1");
  const Key key = filled(9);
  const Uuid instance = run_until_done(io, persona::create_byoc_instance(pool, owner, key)).value();
  REQUIRE(run_until_done(
      io, persona::insert_item(pool, instance, eros::core::ItemKind::Item, "摩托车")));
  const std::string sealed =
      seal(key, card_json("Nova", "You are Nova.", {{"possessions", Value::array({"吉他"})}}));
  const auto load = [&](const Uuid& which) {
    return run_until_done(io, byoc::load_instance(state, which)).value();
  };
  const Refusal needed{
      .status = 400,
      .code = "invalid_payload",
      .message = "character is required for a BYOC instance",
  };
  const Refusal unwanted{
      .status = 400,
      .code = "invalid_payload",
      .message = "character is only accepted for a BYOC instance",
  };

  const auto found = [&](const Uuid& which) {
    const auto loaded = load(which);
    return must(loaded);
  };

  CHECK(found(instance).byoc() != nullptr);
  CHECK(found(instance).owner_uid() == owner);
  const auto opened = found(instance).into_persona(sealed);
  REQUIRE(opened);
  CHECK(opened->instance_id == instance);
  CHECK(opened->genome.id == std::nullopt);
  CHECK(opened->genome.name == "Nova");
  CHECK(opened->genome.system_prompt == "You are Nova.");
  CHECK(opened->instance.id == instance);
  CHECK(opened->instance.genome_id == std::nullopt);
  CHECK(opened->instance.owner_uid == owner);
  CHECK(opened->instance.status == "active");
  std::vector<std::string> names;
  for (const auto& item : opened->items) {
    names.push_back(item.name);
  }
  std::ranges::sort(names);
  CHECK(names == std::vector<std::string>{"吉他", "摩托车"});

  const auto bare = found(instance).into_persona(std::nullopt);
  REQUIRE_FALSE(bare.has_value());
  CHECK(refusal(bare.error()) == needed);

  CHECK(found(genome).byoc() == nullptr);
  CHECK(found(genome).owner_uid() == owner);
  const auto carded = found(genome).into_persona(sealed);
  REQUIRE_FALSE(carded.has_value());
  CHECK(refusal(carded.error()) == unwanted);
  const auto aria = found(genome).into_persona(std::nullopt);
  REQUIRE(aria);
  CHECK(aria->genome.name == "Aria");

  CHECK_FALSE(load(id("00000000-0000-0000-0000-0000000000ff")).has_value());
  run_until_done(io, eros::store::testing::run_script(
                         pool, "UPDATE engine.persona_instances SET status = 'archived';"));
  CHECK_FALSE(load(instance).has_value());
  CHECK_FALSE(load(genome).has_value());
}
