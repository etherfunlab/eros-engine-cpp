// SPDX-License-Identifier: MIT
#include "eros/core/group.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/types_fwd.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace eros::core;

namespace {

DirectorEntry entry(std::string member, DirectorAction action) {
  return DirectorEntry{
      .member = std::move(member),
      .action = action,
      .inner_state = std::nullopt,
      .reply_mode = std::nullopt,
      .clothing = std::nullopt,
      .with = std::nullopt,
  };
}

DirectorEntry entry_with(std::string member, DirectorAction action, std::string with) {
  DirectorEntry e = entry(std::move(member), action);
  e.with = std::move(with);
  return e;
}

DirectorVerdict verdict(std::vector<DirectorEntry> speakers) {
  return DirectorVerdict{.speakers = std::move(speakers), .reason = std::nullopt};
}

std::vector<std::optional<std::size_t>> withs(const std::vector<Cue>& cues) {
  std::vector<std::optional<std::size_t>> out;
  out.reserve(cues.size());
  for (const Cue& c : cues) {
    out.push_back(c.with);
  }
  return out;
}

std::vector<std::size_t> seats_of(const std::vector<Cue>& cues) {
  std::vector<std::size_t> out;
  out.reserve(cues.size());
  for (const Cue& c : cues) {
    out.push_back(c.seat);
  }
  return out;
}

template <class T> const T& unwrap(const std::optional<T>& value) {
  if (!value) {
    throw std::logic_error("empty optional");
  }
  return *value;
}

std::string repeat(std::string_view unit, std::size_t times) {
  std::string out;
  for (std::size_t i = 0; i < times; ++i) {
    out += unit;
  }
  return out;
}

using Title = std::optional<std::string>;
using Opt = std::optional<std::size_t>;

Json parse(std::string_view text) { return Json::parse(text); }

template <class T> Json to_value(const T& value) { return Json(value); }

template <class T> T from_value(const Json& value) { return value.get<T>(); }

// The bytes serde_json prints for `text` read as a `T`.
template <class T> std::string round_trip(std::string_view text) {
  return Json(from_value<T>(parse(text))).dump();
}

} // namespace

TEST_CASE("group::normalize_keeps_a_companion_only_for_another_seated_member_on_an_image_action") {
  const DirectorVerdict v = verdict({
      entry_with("m1", DirectorAction::ReplyImage, "m2"),
      entry_with("m2", DirectorAction::ReplyTextImage, "m9"),
      entry_with("m3", DirectorAction::ReplyImage, "m3"),
  });
  const auto cues = normalize(v, 3, true);
  REQUIRE(withs(cues) == std::vector<Opt>{Opt{1}, std::nullopt, std::nullopt});
  const DirectorVerdict text = verdict({entry_with("m1", DirectorAction::ReplyText, "m2")});
  REQUIRE(normalize(text, 2, true).at(0).with == std::nullopt);
  const DirectorVerdict image = verdict({entry_with("m1", DirectorAction::ReplyImage, "m2")});
  // Downgraded to text.
  REQUIRE(normalize(image, 2, false).at(0).with == std::nullopt);
  REQUIRE(normalize(image, 2, true).at(0).with == Opt{1});
  const auto fallback = fallback_cues(2);
  REQUIRE(std::ranges::all_of(fallback, [](const Cue& c) { return !c.with.has_value(); }));
}

TEST_CASE("group::handles_are_one_based") {
  REQUIRE(handle(0) == "m1");
  REQUIRE(handle(2) == "m3");
}

TEST_CASE("group::parse_verdict_accepts_plain_and_fenced_json") {
  const std::string plain = R"({"speakers":[{"member":"m2","action":"reply_text"}],"reason":null})";
  const auto v = parse_verdict(plain);
  REQUIRE(unwrap(v).speakers == std::vector<DirectorEntry>{entry("m2", DirectorAction::ReplyText)});
  const std::string fenced = "```json\n" + plain + "\n```";
  REQUIRE(parse_verdict(fenced) == v);
  REQUIRE(!parse_verdict("m2 先说").has_value());
}

TEST_CASE("group::normalize_drops_unseated_and_duplicates") {
  const DirectorVerdict v = verdict({
      entry("m3", DirectorAction::ReplyText), // only two seats
      entry("m2", DirectorAction::ReplyText),
      entry("x", DirectorAction::ReplyText),
      entry("m2", DirectorAction::ReplyImage), // repeat
      entry("m1", DirectorAction::ReplyText),
  });
  const auto cues = normalize(v, 2, true);
  REQUIRE(seats_of(cues) == std::vector<std::size_t>{1, 0});
  // The first occurrence wins.
  REQUIRE(cues.at(0).action == ActionType::ReplyText);
}

TEST_CASE("group::normalize_degrades_images_without_availability") {
  const DirectorVerdict v = verdict({
      entry("m1", DirectorAction::ReplyImage),
      entry("m2", DirectorAction::ReplyTextImage),
  });
  const auto off = normalize(v, 2, false);
  REQUIRE(std::ranges::all_of(off, [](const Cue& c) { return c.action == ActionType::ReplyText; }));
  const auto on = normalize(v, 2, true);
  REQUIRE(on.at(0).action == ActionType::ReplyImage);
  REQUIRE(on.at(1).action == ActionType::ReplyTextImage);
}

TEST_CASE("group::normalize_of_an_empty_list_is_empty") {
  const DirectorVerdict v = verdict({});
  REQUIRE(normalize(v, 3, true).empty());
}

TEST_CASE("group::fallback_cues_are_every_seat_text_in_order") {
  const auto cues = fallback_cues(3);
  REQUIRE(seats_of(cues) == std::vector<std::size_t>{0, 1, 2});
  REQUIRE(std::ranges::all_of(cues, [](const Cue& c) {
    return c.action == ActionType::ReplyText && !c.inner_state.has_value();
  }));
}

TEST_CASE("group::render_line_maps_roles_and_prefixes") {
  using Line = std::pair<std::string_view, std::string>;
  REQUIRE(render_line(LineSpeaker{LineSpeaker::User{}}, "早") == Line{"user", "用户：早"});
  REQUIRE(render_line(LineSpeaker{LineSpeaker::Me{}}, "早呀") == Line{"assistant", "早呀"});
  REQUIRE(render_line(LineSpeaker{LineSpeaker::Other{"小美"}}, "早上好") ==
          Line{"user", "小美：早上好"});
}

TEST_CASE("group::normalize_title_trims_unicode_and_bounds_length") {
  REQUIRE(normalize_title("  周末爬山　") == Title{"周末爬山"});
  REQUIRE(normalize_title(repeat("字", 64)) == Title{repeat("字", 64)});
  REQUIRE(normalize_title(repeat("字", 65)) == std::nullopt);
}

TEST_CASE("group::normalize_title_rejects_blank_unicode_and_control_chars") {
  REQUIRE(normalize_title("　　") == std::nullopt);
  REQUIRE(normalize_title("") == std::nullopt);
  REQUIRE(normalize_title("周末\x07爬山") == std::nullopt);
}

// The extra checks below pin the JSON surface and the edges the ported upstream tests leave
// alone: wire strings written out literally, serde's rejections, the forms a handle may take and
// the characters a title is counted in.

TEST_CASE("group::DirectorAction wire string table round-trips") {
  const auto table = std::to_array<std::pair<DirectorAction, std::string_view>>({
      {DirectorAction::ReplyText, "reply_text"},
      {DirectorAction::ReplyImage, "reply_image"},
      {DirectorAction::ReplyTextImage, "reply_text_image"},
  });
  for (const auto& [value, wire] : table) {
    REQUIRE(to_value(value) == Json(std::string{wire}));
    REQUIRE(from_value<DirectorAction>(Json(std::string{wire})) == value);
  }
}

TEST_CASE("group::DirectorAction rejects an unknown wire string") {
  REQUIRE_THROWS_AS(from_value<DirectorAction>(Json("no_such_variant")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DirectorAction>(Json("ReplyText")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DirectorAction>(Json(1)), Json::exception);
}

TEST_CASE("group::DirectorEntry rejects a missing required field") {
  REQUIRE_THROWS_AS(from_value<DirectorEntry>(parse(R"({"action": "reply_text"})")),
                    Json::exception);
  REQUIRE_THROWS_AS(from_value<DirectorEntry>(parse(R"({"member": "m1"})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DirectorEntry>(parse(R"({"member": 1, "action": "reply_text"})")),
                    Json::exception);
}

TEST_CASE("group::DirectorVerdict rejects a missing required field") {
  REQUIRE_THROWS_AS(from_value<DirectorVerdict>(parse(R"({"reason": "r"})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DirectorVerdict>(parse(R"({"speakers": null})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DirectorVerdict>(parse(R"({"speakers": {}})")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DirectorVerdict>(parse(R"({"speakers": [{"member": "m1"}]})")),
                    Json::exception);
}

TEST_CASE("group::DirectorEntry and DirectorVerdict write every field and read the defaults") {
  const auto v = from_value<DirectorVerdict>(parse(R"({
    "speakers": [
      {"member": "m1", "action": "reply_image", "inner_state": "紧张", "reply_mode": "listen",
       "clothing": "白衬衫", "with": "m2", "unknown": [1, 2]},
      {"member": "m2", "action": "reply_text", "inner_state": null}
    ],
    "reason": "r"
  })"));
  REQUIRE(v.speakers.size() == 2);
  REQUIRE(v.speakers.at(0).inner_state == Title{"紧张"});
  REQUIRE(v.speakers.at(0).reply_mode == std::optional{ReplyMode::Listen});
  REQUIRE(v.speakers.at(0).clothing == Title{"白衬衫"});
  REQUIRE(v.speakers.at(0).with == Title{"m2"});
  REQUIRE(v.speakers.at(1) == entry("m2", DirectorAction::ReplyText));
  REQUIRE(v.reason == Title{"r"});
  // Every field is written, an absent option as null.
  REQUIRE(to_value(v).dump() ==
          R"({"speakers":[{"member":"m1","action":"reply_image","inner_state":"紧张",)"
          R"("reply_mode":"listen","clothing":"白衬衫","with":"m2"},)"
          R"({"member":"m2","action":"reply_text","inner_state":null,"reply_mode":null,)"
          R"("clothing":null,"with":null}],"reason":"r"})");
  REQUIRE(to_value(verdict({})).dump() == R"({"speakers":[],"reason":null})");
  REQUIRE_THROWS_AS(from_value<DirectorEntry>(parse(
                        R"({"member": "m1", "action": "reply_text", "reply_mode": "Listen"})")),
                    Json::exception);
}

TEST_CASE("group::parse_verdict takes what serde_json takes") {
  const std::string plain = R"({"speakers":[{"member":"m2","action":"reply_text"}],"reason":null})";
  const auto expected = parse_verdict(plain);
  REQUIRE(expected.has_value());
  for (const std::string& text : std::vector<std::string>{
           "```\n" + plain + "\n```",
           "  ```json\n" + plain + "```  ",
           "```json" + plain + "```",
           "```json\n" + plain,
           plain + "\n```",
           plain + "　```",
           "```json　" + plain + "```",
           "　　" + plain + "　",
           "\n\t " + plain + " \r\n",
       }) {
    CAPTURE(text);
    REQUIRE(parse_verdict(text) == expected);
  }
  // Only the first fence is stripped from the front, only the last from the back.
  REQUIRE(!parse_verdict("```\n```json\n" + plain + "\n```\n```").has_value());
  REQUIRE(!parse_verdict("```json```" + plain).has_value());
  REQUIRE(!parse_verdict(plain + "``````").has_value());
  for (const std::string& text : std::vector<std::string>{
           "",
           "   ",
           "```",
           "```json",
           "null",
           "[]",
           "{}",
           R"({"speakers":null})",
           R"({"speakers":[{"member":"m1"}]})",
           R"({"speakers":[{"member":"m1","action":"reply_video"}]})",
           R"({"speakers":[{"member":"m1","action":"reply_text","reply_mode":"bogus"}]})",
           plain + " trailing",
           plain + plain,
       }) {
    CAPTURE(text);
    REQUIRE(!parse_verdict(text).has_value());
  }
  const auto empty = parse_verdict(R"({"speakers":[]})");
  REQUIRE(unwrap(empty).speakers.empty());
  REQUIRE(unwrap(empty).reason == std::nullopt);
}

TEST_CASE("group::a handle is read as usize::from_str reads it") {
  using Seats = std::vector<std::size_t>;
  // A hundred seats, so that a misread digit shows up as a seat.
  const std::vector<std::pair<std::string, Seats>> cases{
      {"m1", {0}},
      {"m2", {1}},
      {"m3", {2}},
      {"m4", {3}},
      {"m100", {99}},
      {"m101", {}},
      {"m0", {}},
      {"m", {}},
      {"", {}},
      {"1", {}},
      {"M1", {}},
      {"mm1", {}},
      {" m2 ", {1}},
      {"m1 ", {0}},
      {"\tm3", {2}},
      {"m 1", {}},
      {"　m2　", {1}},
      {"\302\205m2\302\205", {1}},
      {"m2\342\200\213", {}},
      {"m+1", {0}},
      {"m+", {}},
      {"m++1", {}},
      {"m-1", {}},
      {"m-0", {}},
      {"m01", {0}},
      {"m003", {2}},
      {"m1_0", {}},
      {"m1.0", {}},
      {"m1e0", {}},
      {"m0x1", {}},
      {"m:", {}},
      {"m/", {}},
      {"ma", {}},
      {"m1a", {}},
      {"m１", {}},
      {"m٢", {}},
      {"m99999999999999999999999", {}},
      {"m18446744073709551615", {}},
      {"m18446744073709551616", {}},
      {"m18446744073709551617", {}},
      {"m18446744073709551619", {}},
      {"m36893488147419103233", {}},
  };
  for (const auto& [member, want] : cases) {
    CAPTURE(member);
    REQUIRE(seats_of(normalize(verdict({entry(member, DirectorAction::ReplyText)}), 100, false)) ==
            want);
  }
  // Three seats: the handle past the last one is no seat.
  REQUIRE(seats_of(normalize(verdict({entry("m3", DirectorAction::ReplyText)}), 3, false)) ==
          std::vector<std::size_t>{2});
  REQUIRE(seats_of(normalize(verdict({entry("m4", DirectorAction::ReplyText)}), 3, false)).empty());
  // The same reading applies to `with`.
  const DirectorVerdict v = verdict({
      entry_with("m1", DirectorAction::ReplyImage, " m+2 "),
      entry_with("m2", DirectorAction::ReplyImage, "m02"),
      entry_with("m3", DirectorAction::ReplyImage, "m1"),
  });
  REQUIRE(withs(normalize(v, 3, true)) == std::vector<Opt>{Opt{1}, std::nullopt, Opt{0}});
}

TEST_CASE("group::a speaker's picture companion needs a picture") {
  // An image action on a turn with images keeps a seated companion other than itself.
  const DirectorVerdict v = verdict({
      entry_with("m1", DirectorAction::ReplyTextImage, "m2"),
      entry("m2", DirectorAction::ReplyText),
  });
  REQUIRE(withs(normalize(v, 2, true)) == std::vector<Opt>{Opt{1}, std::nullopt});
  REQUIRE(withs(normalize(v, 2, false)) == std::vector<Opt>{std::nullopt, std::nullopt});
  // The prose and the mode ride along unchanged.
  DirectorEntry e = entry("m2", DirectorAction::ReplyImage);
  e.inner_state = "a";
  e.reply_mode = ReplyMode::Ask;
  e.clothing = "b";
  const auto cues = normalize(verdict({e}), 2, true);
  REQUIRE(cues.size() == 1);
  REQUIRE(cues.at(0) == Cue{
                            .seat = 1,
                            .action = ActionType::ReplyImage,
                            .inner_state = "a",
                            .reply_mode = ReplyMode::Ask,
                            .clothing = "b",
                            .with = std::nullopt,
                        });
}

TEST_CASE("group::render_line keeps the text as it is") {
  using Line = std::pair<std::string_view, std::string>;
  REQUIRE(render_line(LineSpeaker{LineSpeaker::User{}}, "") == Line{"user", "用户："});
  REQUIRE(render_line(LineSpeaker{LineSpeaker::Me{}}, " 早 \n") == Line{"assistant", " 早 \n"});
  REQUIRE(render_line(LineSpeaker{LineSpeaker::Other{""}}, "x") == Line{"user", "：x"});
  REQUIRE(LineSpeaker{LineSpeaker::Other{"a"}} == LineSpeaker{LineSpeaker::Other{"a"}});
  REQUIRE(!(LineSpeaker{LineSpeaker::Other{"a"}} == LineSpeaker{LineSpeaker::Me{}}));
}

TEST_CASE("group::normalize_title counts characters and rejects C0 and C1 controls") {
  // 64 two-byte and four-byte characters fit; 65 do not.
  REQUIRE(normalize_title(repeat("é", 64)) == Title{repeat("é", 64)});
  REQUIRE(normalize_title(repeat("é", 65)) == std::nullopt);
  REQUIRE(normalize_title(repeat("\xF0\x9F\x98\x80", 64)) == Title{repeat("\xF0\x9F\x98\x80", 64)});
  REQUIRE(normalize_title(repeat("\xF0\x9F\x98\x80", 65)) == std::nullopt);
  REQUIRE(normalize_title(repeat("a", 64)) == Title{repeat("a", 64)});
  REQUIRE(normalize_title(repeat("a", 65)) == std::nullopt);
  // The length is taken after trimming.
  REQUIRE(normalize_title(" " + repeat("字", 64) + "　") == Title{repeat("字", 64)});
  // Controls: C0, DEL and C1 are rejected inside the text (octal escapes keep the next letter out
  // of the escape); at the edges the white space among them (TAB, NEL) is trimmed first.
  for (const std::string& title : std::vector<std::string>{
           "a\001b",
           "a\037",
           "a\177",
           "a\302\200b",
           "a\302\237b",
           "a\tb",
           "a\nb",
       }) {
    CAPTURE(title);
    REQUIRE(normalize_title(title) == std::nullopt);
  }
  REQUIRE(normalize_title("\ta\t") == Title{"a"});
  REQUIRE(normalize_title("\302\205a\302\205") == Title{"a"});
  // Just outside the controls, and inside the text: kept (no-break space, space, zero-width
  // space).
  REQUIRE(normalize_title("a\302\240b") == Title{"a\302\240b"});
  REQUIRE(normalize_title("a b") == Title{"a b"});
  REQUIRE(normalize_title("a\342\200\213b") == Title{"a\342\200\213b"});
}

TEST_CASE("group::the limits and the unknown speaker") {
  REQUIRE(MAX_GROUP_MEMBERS == 7);
  REQUIRE(GROUP_TITLE_MAX_CHARS == 64);
  REQUIRE(UNKNOWN_SPEAKER == "某位群友");
}

TEST_CASE("group::DirectorEntry and DirectorVerdict read serde's positional array") {
  const std::string bare = R"({"member":"m1","action":"reply_text","inner_state":null,)"
                           R"("reply_mode":null,"clothing":null,"with":null})";
  REQUIRE(round_trip<DirectorEntry>(R"(["m1","reply_text"])") == bare);
  REQUIRE(round_trip<DirectorEntry>(R"(["m1","reply_text",null,"listen",null,"w"])") ==
          R"({"member":"m1","action":"reply_text","inner_state":null,"reply_mode":"listen",)"
          R"("clothing":null,"with":"w"})");
  REQUIRE_THROWS_AS(from_value<DirectorEntry>(parse(R"(["m1"])")), Json::exception);
  REQUIRE_THROWS_AS(
      from_value<DirectorEntry>(parse(R"(["m1","reply_text",null,null,null,null,null])")),
      Json::exception);
  REQUIRE(round_trip<DirectorVerdict>(R"([[["m1","reply_text"]],"r"])") ==
          R"({"speakers":[)" + bare + R"(],"reason":"r"})");
  REQUIRE(round_trip<DirectorVerdict>("[[]]") == R"({"speakers":[],"reason":null})");
  REQUIRE(round_trip<DirectorVerdict>("[[],null]") == R"({"speakers":[],"reason":null})");
  REQUIRE_THROWS_AS(from_value<DirectorVerdict>(parse("[]")), Json::exception);
  REQUIRE_THROWS_AS(from_value<DirectorVerdict>(parse("[[],null,null]")), Json::exception);
}

TEST_CASE("group::parse_verdict reads a verdict written as an array") {
  const auto verdict = parse_verdict("```json\n[[],\"x\"]\n```");
  REQUIRE(verdict == DirectorVerdict{.speakers = {}, .reason = "x"});
  REQUIRE(!parse_verdict("[]"));
  REQUIRE(!parse_verdict("[[],null,null]"));
}

// `parse_verdict` is `serde_json::from_str::<DirectorVerdict>`: a repeated field is refused, an
// unknown one is skipped unread, and each error is serde's. Every expected text is what serde_json
// 1.0.151 with serde 1.0.229's derive reports for the same input.
TEST_CASE("group::verdict reads as serde does") {
  const auto error_of = [](std::string_view text) {
    const auto read = json::from_str(text, read_director_verdict);
    return read ? std::string{} : to_string(read.error());
  };
  const std::string duplicate = R"({"speakers":[],"speakers":[]})";
  CHECK(error_of(duplicate) == "duplicate field `speakers` at line 1 column 25");
  CHECK(!parse_verdict(duplicate).has_value());
  CHECK(error_of(R"({"speakers":[{"member":"m1","member":"m2","action":"reply_text"}]})") ==
        "duplicate field `member` at line 1 column 36");

  // An unknown field is checked for its form only: a number beyond `f64` and a lone surrogate pass.
  for (const std::string& text : std::vector<std::string>{
           R"({"speakers":[{"member":"m1","action":"reply_text"}],"note":1e400})",
           R"({"speakers":[{"member":"m1","action":"reply_text","x":"\ud800"}]})",
       }) {
    CAPTURE(text);
    CHECK(unwrap(parse_verdict(text)).speakers ==
          std::vector<DirectorEntry>{entry("m1", DirectorAction::ReplyText)});
  }
  const auto tagged = parse_verdict(
      R"({"speakers":[{"member":"m1","action":{"reply_image":null},"reply_mode":"judge"}],)"
      R"("reason":"r"})");
  CHECK(unwrap(tagged).speakers.at(0).action == DirectorAction::ReplyImage);
  CHECK(unwrap(tagged).speakers.at(0).reply_mode == std::optional{ReplyMode::Judge});
  CHECK(unwrap(tagged).reason == Title{"r"});

  CHECK(error_of(R"({"speakers":[{"member":"m1","action":"reply_video"}]})") ==
        "unknown variant `reply_video`, expected one of `reply_text`, `reply_image`, "
        "`reply_text_image` at line 1 column 50");
  CHECK(error_of(R"({"speakers":[{"member":"m1","action":"reply_text","reply_mode":"bogus"}]})") ==
        "unknown variant `bogus`, expected one of `listen`, `follow`, `ask`, `judge` at line 1 "
        "column 70");
  CHECK(error_of(R"({"speakers":[{"member":"m1"}]})") ==
        "missing field `action` at line 1 column 28");
  CHECK(error_of(R"({"reason":"r"})") == "missing field `speakers` at line 1 column 14");
  CHECK(error_of("[]") ==
        "invalid length 0, expected struct DirectorVerdict with 2 elements at line 1 column 2");
  CHECK(error_of("[[],null,null]") == "trailing characters at line 1 column 10");
  CHECK(error_of(R"([[["m1"]]])") ==
        "invalid length 1, expected struct DirectorEntry with 6 elements at line 1 column 8");
  CHECK(error_of(R"([[["m1","reply_text",null,"ask",null,"m2","x"]]])") ==
        "trailing characters at line 1 column 43");
  CHECK(error_of(R"({"speakers":{}})") ==
        "invalid type: map, expected a sequence at line 1 column 12");
  CHECK(error_of(R"({"speakers":null})") ==
        "invalid type: null, expected a sequence at line 1 column 16");
  CHECK(error_of(R"({"speakers":[],"reason":5})") ==
        "invalid type: integer `5`, expected a string at line 1 column 25");
  CHECK(error_of("-0") ==
        "invalid type: floating point `-0.0`, expected struct DirectorVerdict at line 1 column 2");
}
