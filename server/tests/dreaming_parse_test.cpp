// SPDX-License-Identifier: MIT
// What a scan reads and what its answers say: the transcript, the parsing of near-right answers,
// the validation of journal moments, the guard of an arc, and the cut of a capped read.
#include "pipeline/dreaming/parse.hpp"
#include "pipeline/dreaming/render.hpp"
#include "pipeline/dreaming/scan.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/journal.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using eros::core::Timestamp;
using eros::core::Uuid;
using eros::core::Value;
using eros::core::tz::Zone;
using eros::server::pipeline::dreaming::arc_guard;
using eros::server::pipeline::dreaming::ARC_MAX_CHARS;
using eros::server::pipeline::dreaming::ArcReject;
using eros::server::pipeline::dreaming::ArcReply;
using eros::server::pipeline::dreaming::date_range;
using eros::server::pipeline::dreaming::drop_trailing_tie;
using eros::server::pipeline::dreaming::JournalCandidate;
using eros::server::pipeline::dreaming::normalise_category;
using eros::server::pipeline::dreaming::OPENING_MAX_CHARS;
using eros::server::pipeline::dreaming::parse_arc_reply;
using eros::server::pipeline::dreaming::parse_date;
using eros::server::pipeline::dreaming::parse_scan_output;
using eros::server::pipeline::dreaming::render_transcript;
using eros::server::pipeline::dreaming::ScanOutput;
using eros::server::pipeline::dreaming::strip_audio_tags;
using eros::server::pipeline::dreaming::validate_journal;
using eros::store::repo::episode::ScanRow;
using eros::store::repo::journal::JOURNAL_SUMMARY_MAX_CHARS;
using eros::store::repo::journal::JournalInsert;
using eros::store::testing::at;
using eros::store::testing::id;
using eros::store::testing::must;

Zone zone(std::string_view name) { return Zone::from_name(name).value(); }

std::string repeated(std::string_view text, std::size_t times) {
  std::string out;
  for (std::size_t i = 0; i < times; ++i) {
    out += text;
  }
  return out;
}

ScanRow row(std::string_view role, std::string_view content, std::string_view sent_at,
            std::optional<std::string> channel = std::nullopt, Value metadata = Value::object()) {
  return {
      .message_id = Uuid{},
      .session_id = Uuid{},
      .role = std::string(role),
      .content = std::string(content),
      .channel = std::move(channel),
      .sent_at = at(sent_at),
      .metadata = std::move(metadata),
  };
}

// #1 is 10-01 in UTC and 10-02 in Taipei; #2 is 10-02; #3 is 10-05.
std::vector<ScanRow> rows() {
  std::vector<ScanRow> out{
      row("user", "嗨", "2026-10-01T16:30:00Z"),
      row("user", "嗨", "2026-10-02T03:00:00Z"),
      row("user", "嗨", "2026-10-05T02:00:00Z"),
  };
  out[0].message_id = id("00000000-0000-0000-0000-0000000000e1");
  out[1].message_id = id("00000000-0000-0000-0000-0000000000e2");
  out[2].message_id = id("00000000-0000-0000-0000-0000000000e3");
  return out;
}

JournalCandidate moment(std::string_view kind, std::string_view occurred_at) {
  return {
      .kind = std::string(kind),
      .realm = "real",
      .occurred_at = std::string(occurred_at),
      .summary = "他说了心里话",
      .source = std::nullopt,
      .due = std::nullopt,
  };
}

std::vector<JournalInsert> validate(const std::vector<JournalCandidate>& candidates) {
  return validate_journal(candidates, rows(), zone("Asia/Taipei"), Uuid{});
}

ScanOutput scanned(std::string_view raw) {
  auto out = parse_scan_output(raw);
  if (!out) {
    throw std::runtime_error("no JSON object");
  }
  return std::move(*out);
}

} // namespace

TEST_CASE("dreaming_parse::a_scan_answer_between_fences") {
  const ScanOutput out = scanned(
      "好的：\n```json\n{\"memories\":[{\"content\":\"养了一只猫\",\"category\":\"fact\"}],"
      "\"episode\":\"  两人聊起了猫。 \",\"journal\":[{\"kind\":\"promise\",\"realm\":\"real\","
      "\"occurred_at\":\"2026-10-02\",\"summary\":\"答应带他去看海\",\"source\":\"#2\","
      "\"due\":\"2026-12-24\"}]}\n```");
  REQUIRE(out.memories.size() == 1);
  CHECK(out.memories[0].content == "养了一只猫");
  CHECK_FALSE(out.memories[0].metadata.has_value());
  CHECK(out.episode == "两人聊起了猫。");
  REQUIRE(out.journal.size() == 1);
  CHECK(out.journal[0] == JournalCandidate{
                              .kind = "promise",
                              .realm = "real",
                              .occurred_at = "2026-10-02",
                              .summary = "答应带他去看海",
                              .source = "#2",
                              .due = "2026-12-24",
                          });
}

TEST_CASE("dreaming_parse::a_scan_answer_with_odd_fields") {
  const ScanOutput bare = scanned(R"({"memories":[]})");
  CHECK((bare.memories.empty() && !bare.episode && bare.journal.empty()));
  const ScanOutput wrong = scanned(R"({"memories":{"content":"a"},"episode":7,"journal":"none"})");
  CHECK((wrong.memories.empty() && !wrong.episode && wrong.journal.empty()));

  CHECK_FALSE(scanned(R"({"episode":"   "})").episode.has_value());
  CHECK(scanned(R"({"episode":{"summary":" 聊了天气 "}})").episode == "聊了天气");
  CHECK_FALSE(scanned(R"({"episode":{"text":"聊了天气"}})").episode.has_value());
  CHECK_FALSE(scanned(R"({"episode":["聊了天气"]})").episode.has_value());

  // One bad item does not take the others with it; null for an optional field is none.
  const ScanOutput mixed = scanned(R"({"memories":[{"content":"a","category":"fact"},
      {"content":"b"},{"content":5,"category":"fact"},["c","fact"],"d",
      {"content":"e","category":"event","confidence":"high","n":[1]}],
      "journal":[{"kind":"gift"},{"kind":"conflict","realm":null,"occurred_at":"2026-10-02",
      "summary":"吵了一架","source":null,"due":null},
      {"kind":"gift","occurred_at":"2026-10-02","summary":"s","source":2},
      ["gift",null,"2026-10-02","花"]]})");
  REQUIRE(mixed.memories.size() == 2);
  CHECK(mixed.memories[0].content == "a");
  CHECK(mixed.memories[1].content == "e");
  CHECK(must(mixed.memories[1].metadata) == Value::parse(R"({"confidence":"high","n":[1]})"));
  REQUIRE(mixed.journal.size() == 2);
  CHECK(mixed.journal[0].kind == "conflict");
  CHECK_FALSE(mixed.journal[0].realm.has_value());
  // serde reads a struct from its fields in order too.
  CHECK((mixed.journal[1].kind == "gift" && mixed.journal[1].summary == "花"));
}

TEST_CASE("dreaming_parse::an_answer_without_an_object") {
  CHECK_FALSE(parse_scan_output("sorry, I can't").has_value());
  CHECK_FALSE(parse_scan_output("[1, 2]").has_value());
  CHECK_FALSE(parse_scan_output("").has_value());
  CHECK_FALSE(parse_scan_output(R"({"episode":"cut off)").has_value());
  // An array is read through the first object in it.
  CHECK(scanned(R"([{"episode":"聊了天气"}])").episode == "聊了天气");
}

TEST_CASE("dreaming_parse::categories") {
  CHECK(normalise_category("fact") == "fact");
  CHECK(normalise_category("PREFERENCE") == "preference");
  CHECK(normalise_category("  Event  ") == "event");
  CHECK(normalise_category("emotion") == "emotion");
  CHECK(normalise_category("relation") == "relation");
  for (const std::string_view other : {"opinion", "", "分类"}) {
    CHECK(normalise_category(other) == "fact");
  }
}

TEST_CASE("dreaming_parse::dates") {
  const auto shown = [](std::string_view text) {
    const auto date = parse_date(text);
    return date ? date->to_string() : "none";
  };
  CHECK(shown("2026-10-02") == "2026-10-02");
  CHECK(shown(" 2026-10-02\n") == "2026-10-02");
  CHECK(shown("2026-1-2") == "2026-01-02");
  CHECK(shown("2026- 1- 2") == "2026-01-02");
  CHECK(shown("+2026-10-02") == "2026-10-02");
  for (const std::string_view bad : {
           "",
           "昨天",
           "2026-10",
           "2026-10-02T00:00:00Z",
           "2026/10/02",
           "2026-13-01",
           "2026-02-30",
           "20261-10-02",
           "2026-010-02",
           "99999999999-01-01",
           "+99999999999-01-01",
           "2026 -10-02",
       }) {
    INFO(bad);
    CHECK(shown(bad) == "none");
  }
}

TEST_CASE("dreaming_parse::journal_kinds_and_realms") {
  JournalCandidate odd = moment("conflict", "2026-10-02");
  odd.realm = "dream";
  JournalCandidate none = moment("reconciliation", "2026-10-02");
  none.realm = std::nullopt;
  const auto out = validate({
      moment("first_meet", "2026-10-02"),
      moment("tier_reached", "2026-10-02"),
      moment("birthday", "2026-10-02"),
      moment("Confession", "2026-10-02"),
      moment(" confession ", "2026-10-02"),
      odd,
      none,
  });
  REQUIRE(out.size() == 3);
  CHECK(out[0] == JournalInsert{
                      .instance_id = Uuid{},
                      .occurred_on = out[0].occurred_on,
                      .kind = "confession",
                      .realm = "real",
                      .summary = "他说了心里话",
                      .source = "llm",
                      .message_id = std::nullopt,
                      .affinity_event_id = std::nullopt,
                      .dedup_key = std::nullopt,
                      .due_on = std::nullopt,
                      .recurrence = "none",
                      .embedding = std::nullopt,
                  });
  CHECK(out[0].occurred_on.to_string() == "2026-10-02");
  CHECK((out[1].kind == "conflict" && out[1].realm == "roleplay"));
  CHECK((out[2].kind == "reconciliation" && out[2].realm == "roleplay"));
}

TEST_CASE("dreaming_parse::a_journal_date_is_on_a_stamp") {
  const auto out = validate({
      // No row is of that day.
      moment("confession", "2026-10-03"),
      // The UTC date of #1, whose stamp reads 10-02 in Taipei.
      moment("confession", "2026-10-01"),
      moment("confession", "昨天"),
      moment("confession", ""),
      moment("confession", "2026-10-5"),
  });
  REQUIRE(out.size() == 1);
  CHECK(out[0].occurred_on.to_string() == "2026-10-05");
}

TEST_CASE("dreaming_parse::journal_summaries") {
  JournalCandidate blank = moment("confession", "2026-10-02");
  blank.summary = "  \n ";
  JournalCandidate over = moment("conflict", "2026-10-02");
  over.summary = "  " + repeated("吵", JOURNAL_SUMMARY_MAX_CHARS + 50) + "  ";
  JournalCandidate lines = moment("confession", "2026-10-02");
  lines.summary = "用户表白了，\r\n  AI 接受了。\n";
  const auto out = validate({blank, over, lines});
  REQUIRE(out.size() == 2);
  CHECK(out[0].summary == repeated("吵", JOURNAL_SUMMARY_MAX_CHARS));
  CHECK(out[1].summary == "用户表白了， AI 接受了。");
}

TEST_CASE("dreaming_parse::a_source_no_row_has_keeps_the_moment") {
  std::vector<JournalCandidate> candidates;
  for (const std::string_view source :
       {"#2", "#1", " #3 ", "#+1", "#9", "#0", "12", "#x", "", "#2 嗨"}) {
    candidates.push_back(moment("confession", "2026-10-02"));
    candidates.back().source = std::string(source);
  }
  candidates.push_back(moment("confession", "2026-10-02"));
  const auto out = validate(candidates);
  REQUIRE(out.size() == candidates.size());
  const auto all = rows();
  CHECK(out[0].message_id == all[1].message_id);
  CHECK(out[1].message_id == all[0].message_id);
  CHECK(out[2].message_id == all[2].message_id);
  CHECK(out[3].message_id == all[0].message_id);
  for (std::size_t i = 4; i < out.size(); ++i) {
    CHECK_FALSE(out[i].message_id.has_value());
  }
}

TEST_CASE("dreaming_parse::only_a_promise_and_a_plan_are_due") {
  const auto due = [](std::string_view kind, std::string_view on) {
    JournalCandidate out = moment(kind, "2026-10-02");
    out.due = std::string(on);
    return out;
  };
  const auto out = validate({
      due("promise", "2026-12-24"),
      due("shared_plan", "2027-01-01"),
      due("confession", "2026-12-24"),
      due("promise", "圣诞节"),
      due("promise", ""),
      moment("promise", "2026-10-02"),
  });
  std::string shown;
  for (const JournalInsert& one : out) {
    shown += (one.due_on ? one.due_on->to_string() : "-") + "|" + one.recurrence + "\n";
  }
  CHECK(shown == "2026-12-24|on_due\n2027-01-01|on_due\n-|none\n-|none\n-|none\n-|none\n");
}

TEST_CASE("dreaming_parse::journal_keys") {
  JournalCandidate sourced = moment("gift", "2026-10-02");
  sourced.source = "#2";
  JournalCandidate intimacy = moment("first_intimacy", "2026-10-02");
  intimacy.source = "#1";
  JournalCandidate roleplay = moment("first_intimacy", "2026-10-02");
  roleplay.realm = "roleplay";
  const auto out = validate({sourced, moment("gift", "2026-10-02"), intimacy, roleplay});
  REQUIRE(out.size() == 4);
  CHECK(out[0].dedup_key == "gift:00000000-0000-0000-0000-0000000000e2");
  CHECK_FALSE(out[1].dedup_key.has_value());
  CHECK(out[2].dedup_key == "first_intimacy:real");
  CHECK(out[3].dedup_key == "first_intimacy:roleplay");
}

TEST_CASE("dreaming_parse::an_arc_answer") {
  CHECK(parse_arc_reply("```json\n{\"opening\":\" 开场 \",\"arc\":\" 弧 \"}\n```") ==
        ArcReply{.opening = "开场", .arc = "弧"});
  const ArcReply bare{.opening = std::nullopt, .arc = "弧"};
  CHECK(parse_arc_reply(R"({"arc":"弧"})") == bare);
  CHECK(parse_arc_reply(R"({"opening":null,"arc":"弧","more":[1]})") == bare);
  CHECK(parse_arc_reply(R"({"opening":"  ","arc":"弧"})") == bare);
  CHECK(parse_arc_reply(R"(["开场","弧"])") == ArcReply{.opening = "开场", .arc = "弧"});
  for (const std::string_view bad : {
           "抱歉",
           "{}",
           R"({"arc":" "})",
           R"({"arc":null})",
           R"({"arc":5})",
           R"({"opening":7,"arc":"弧"})",
           R"({"arc":"弧","arc":"弧"})",
           R"(["开场"])",
       }) {
    INFO(bad);
    CHECK_FALSE(parse_arc_reply(bad).has_value());
  }
}

TEST_CASE("dreaming_parse::arc_guard_order") {
  const std::string previous = repeated("旧", 400);
  const std::string over = repeated("新", ARC_MAX_CHARS + 1);
  const std::string at_cap = repeated("新", ARC_MAX_CHARS);
  // Too long wins over what follows it.
  CHECK(arc_guard(previous, over, std::nullopt, true) == ArcReject::TooLong);
  CHECK_FALSE(arc_guard(std::nullopt, at_cap, "开场", true).has_value());
  // Under 70 % of a previous arc over 300 characters.
  const std::string shrunk = repeated("新", 279);
  const std::string kept = repeated("新", 280);
  CHECK(arc_guard(previous, shrunk, "开场", true) == ArcReject::Shrunk);
  CHECK(arc_guard(previous, shrunk, std::nullopt, true) == ArcReject::Shrunk);
  CHECK_FALSE(arc_guard(previous, kept, std::nullopt, false).has_value());
  const std::string short_arc = repeated("旧", 300);
  CHECK_FALSE(arc_guard(short_arc, "短", std::nullopt, false).has_value());
  // The first rewrite needs an opening of 1 to 150 characters; a later one ignores it.
  const std::string opening = repeated("初", OPENING_MAX_CHARS);
  const std::string opening_over = repeated("初", OPENING_MAX_CHARS + 1);
  CHECK(arc_guard(std::nullopt, "新", std::nullopt, true) == ArcReject::OpeningMissing);
  CHECK(arc_guard(std::nullopt, "新", "  \n", true) == ArcReject::OpeningMissing);
  CHECK_FALSE(arc_guard(std::nullopt, "新", opening, true).has_value());
  CHECK(arc_guard(std::nullopt, "新", opening_over, true) == ArcReject::OpeningTooLong);
  CHECK_FALSE(arc_guard(std::nullopt, "新", opening_over, false).has_value());
  CHECK_FALSE(arc_guard(std::nullopt, "新", std::nullopt, false).has_value());
}

TEST_CASE("dreaming_parse::a_transcript_keeps_its_numbers_when_a_row_drops") {
  const std::vector<ScanRow> read{
      row("user", "你好", "2026-10-01T16:30:00Z"),
      row("assistant", "[laughs]", "2026-10-01T16:31:00Z", "voice"),
      row("assistant", "嗨 [sighs] 你来啦", "2026-10-02T03:05:00Z", "voice"),
      row("assistant", "[laughs] 文字里的方括号不动", "2026-10-02T03:06:00Z"),
  };
  CHECK(render_transcript(read, zone("Asia/Taipei")) ==
        std::vector<std::string>{
            "[#1 2026-10-02 00:30] 用户：你好",
            "[#3 2026-10-02 11:05] AI：嗨 你来啦",
            "[#4 2026-10-02 11:06] AI：[laughs] 文字里的方括号不动",
        });
}

TEST_CASE("dreaming_parse::a_transcript_tells_an_actions_outcome") {
  const auto action = [](std::string_view content, std::string_view sent_at, const char* metadata) {
    return row("user", content, sent_at, std::nullopt, Value::parse(metadata));
  };
  const std::vector<ScanRow> read{
      action("来嘛", "2026-10-01T10:00:00Z", R"({"action":{"type":"kiss","response":"refuse"}})"),
      action("抱抱", "2026-10-01T10:01:00Z", R"({"action":{"type":"hug"}})"),
      action("", "2026-10-01T10:02:00Z", R"({"action":{"type":"hug","response":"accept"}})"),
      // How undressed the two were stays out.
      action("", "2026-10-01T10:03:00Z",
             R"({"action":{"type":"walk_together","fkk":true,"response":"accept"}})"),
      action("走", "2026-10-01T10:04:00Z",
             R"({"action":{"type":"jog_together","fkk":true,"response":"accept"}})"),
  };
  CHECK(render_transcript(read, zone("UTC")) ==
        std::vector<std::string>{
            "[#1 2026-10-01 10:00] 用户：（凑过来想亲你）来嘛 对方凑过来想亲你，你没有接受。",
            "[#2 2026-10-01 10:01] 用户：（想抱你）抱抱",
            "[#3 2026-10-01 10:02] 用户：（想抱你） 对方想抱你，你接受了。",
            "[#4 2026-10-01 10:03] 用户：（想和你一起散步） 对方想和你一起散步，你接受了。",
            "[#5 2026-10-01 10:04] 用户：（想和你一起慢跑）走 对方想和你一起慢跑，你接受了。",
        });
}

TEST_CASE("dreaming_parse::audio_tags") {
  for (const auto& [text, stripped] : std::vector<std::pair<std::string, std::string>>{
           {"[laughs] 你好啊", "你好啊"},
           {"你好啊 [laughs]", "你好啊"},
           {
               "今天全搞砸了 [sighs] 不想说了…… [giggles] 骗你的啦",
               "今天全搞砸了 不想说了…… 骗你的啦",
           },
           {"好啦 [laughs softly] 别闹", "好啦 别闹"},
           {"[laughs]", ""},
           {" [sighs] [giggles] ", ""},
           {"a [sighs] b", "a b"},
           {"a[sighs]b", "ab"},
           {"[[sighs] b", "[ b"},
       }) {
    INFO(text);
    CHECK(strip_audio_tags(text) == stripped);
  }
  // No tag: every byte stays, doubled spaces and all.
  for (const std::string_view text : {
           "[Laughs] 嗨",
           "[标签] 嗨",
           "第 [3] 章",
           "空 [] 括号",
           "[laughs 没关",
           "我  住在   上海\n真的",
       }) {
    CHECK(strip_audio_tags(text) == text);
  }
}

TEST_CASE("dreaming_parse::a_capped_read_drops_its_trailing_tie") {
  const auto cut = [](const std::vector<std::string_view>& minutes) {
    std::vector<ScanRow> read;
    read.reserve(minutes.size());
    for (const std::string_view minute : minutes) {
      read.push_back(row("user", minute, "2026-10-01T10:0" + std::string(minute) + ":00Z"));
    }
    drop_trailing_tie(read);
    std::string left;
    for (const ScanRow& one : read) {
      left += one.content;
    }
    return left;
  };
  CHECK(cut({"0", "1", "2", "2"}) == "01");
  // The cap may stand between two rows of one time stamp, so the last row waits on its own too.
  CHECK(cut({"0", "1", "2"}) == "01");
  CHECK(cut({"2", "2", "2"}) == "222");
  CHECK(cut({}).empty());
}

TEST_CASE("dreaming_parse::episode_dates_are_local") {
  const Timestamp first = at("2026-10-01T15:30:00Z");
  const Timestamp last = at("2026-10-01T16:30:00Z");
  const Zone taipei = zone("Asia/Taipei");
  CHECK(date_range(at("2026-10-01T02:00:00Z"), first, taipei) == "2026-10-01");
  CHECK(date_range(first, last, taipei) == "2026-10-01–2026-10-02");
  CHECK(date_range(first, last, zone("UTC")) == "2026-10-01");
}
