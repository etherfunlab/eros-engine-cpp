// SPDX-License-Identifier: MIT
// Upstream's tests of the `emotional`, `erotic`, `drowsy`, `focused` and `mean` prompts
// (`prompt.rs`), and the whole text of each template over the bare persona.
#include "prompt/tone.hpp"
#include "support/prompt_fixtures.hpp"

#include "eros/core/relationship.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using namespace eros::server::testing;
namespace core = eros::core;
namespace prompt = eros::server::prompt;
using core::AffinityScope;
using core::RelationshipStatus;
using core::ReplyMode;

constexpr std::string_view CLAUSE = "我现在很想跟他多聊几句。";
constexpr std::string_view WORK_TEXT = "你手上有工作，心思在工作上：回得简短利落，先顾手上的事";
constexpr std::string_view LOWEST_TIER = "[reply_length]\n最多 1 句，不超过 40 字";
constexpr std::string_view TOP_TIER = "[reply_length]\n最多 3 句，不超过 120 字";
constexpr std::string_view RULES = "\n\n---\n[iron_rules";
constexpr std::array<std::string_view, 3> MEAN_LINES = {
    "你还在生对方的气：话里带刺，回得冷淡简短，不主动缓和",
    "你们在冷战，你不想好好说话：挑对方话里的毛病，冷言冷语，一句带过",
    "你心里憋着火：说话刻薄，不留情面，也不解释自己为什么生气",
};
constexpr std::array<std::string_view, 3> DROWSY_LINES = {
    "你们一起睡了一觉，你刚醒，脑子还没转起来：说得含糊简短，想到什么说什么",
    "你刚在对方身边睡醒，人还迷糊：话少、慢半拍，带着没睡够的黏糊",
    "你刚醒，还赖在对方身边不想动：声音懒懒的，回得短，带一点撒娇",
};
constexpr std::array<std::string_view, 3> EROTIC_LINES = {
    "你此刻对对方有欲望：话里带着撩拨和暗示，慢一点，贴近一点",
    "你现在很想要对方：语气放软、放慢，带着勾人的意味",
    "你的心思和身体都在对方身上：说话带着诱惑，不必遮掩",
};
constexpr std::array<std::optional<ReplyMode>, 5> MODES = {
    std::nullopt, ReplyMode::Follow, ReplyMode::Listen, ReplyMode::Ask, ReplyMode::Judge,
};

// The `[this_turn]` block holding `line` alone.
std::string this_turn(std::string_view line) {
  return cat({"\n\n[this_turn]（这一轮自然融入，别刻意）\n- ", line});
}

std::string insert_before(std::string s, std::string_view at, std::string_view text) {
  return s.insert(pos(s, at), text);
}

// Upstream's fixture of the `emotional`, `erotic` and `drowsy` prompts, handed to `build`.
template <class Build>
std::string least_hint(std::optional<ReplyMode> mode, std::optional<std::string_view> shared,
                       Build build) {
  const auto persona = fixture_persona();
  const std::vector<core::PromptTrait> traits = {{.tag = "t", .text = "TRAIT-TEXT"}};
  const prompt::WorldContext world{.digest = "WORLD-DIGEST", .fragments = {}};
  const prompt::StoriesContext stories{.digest = "STORY-DIGEST", .episodes = {}};
  return build(prompt::PromptInputs{
      .persona = persona,
      .reply_mode = mode,
      .clothing = "白衬衫",
      .prompt_traits = traits,
      .world = &world,
      .stories = &stories,
      .now = DEFAULT_NOW,
      .body_state = "微醺",
      .needs = "想找人说说话",
      .shared_memories = shared,
  });
}

std::string emotional(std::optional<ReplyMode> mode, std::optional<std::string_view> shared) {
  return least_hint(mode, shared, prompt::build_emotional_prompt);
}

std::string erotic(const Affinity& a, std::optional<ReplyMode> mode) {
  return least_hint(mode, std::nullopt, [&a](const prompt::PromptInputs& in) {
    return prompt::build_erotic_prompt(in, a, AffinityScope::full());
  });
}

std::string drowsy(const Affinity& a, std::optional<ReplyMode> mode) {
  return least_hint(mode, std::nullopt, [&a](const prompt::PromptInputs& in) {
    return prompt::build_drowsy_prompt(in, a, AffinityScope::full());
  });
}

// Upstream's fixture of the default, `focused` and `mean` prompts, handed to `build`.
std::string full_hint(std::string (*build)(const prompt::PromptInputs&), const Affinity& a,
                      std::optional<ReplyMode> mode,
                      std::span<const std::string> emotional_context = {},
                      core::TurnNudges nudges = {}) {
  const auto persona = fixture_persona();
  const std::vector<prompt::ProfileGroup> profile = {{"基础画像", {"住在上海"}}};
  const std::vector<std::string> facts = {"FACT-LINE"};
  const std::vector<std::string> hints = {"HINT-LINE"};
  return build({
      .persona = persona,
      .profile_groups = profile,
      .relationship_facts = facts,
      .affinity = &a,
      .hints = hints,
      .reply_mode = mode,
      .affinity_scope = AffinityScope::full(),
      .emotional_context = emotional_context,
      .nudges = nudges,
      .now = DEFAULT_NOW,
  });
}

// High on every axis, with a feeling clause: the top `[reply_length]` tier, a non-empty
// `[feelings]` and a `[mood]` made of unlocks.
Affinity warm_affinity() {
  Affinity a = make_affinity(0.8, 0.8, 0.8, 0.8, 0.8, 0.8);
  a.feeling_clause = std::string{CLAUSE};
  return a;
}

std::vector<std::string> reason() { return {"REASON-LINE"}; }
constexpr core::TurnNudges ALL_NUDGES{.affirm = true, .share_slice = true, .open_question = true};

} // namespace

TEST_CASE("prompt_tone::each_line_follows_its_tier") {
  for (const auto& [tier, band] : std::to_array<std::pair<std::uint8_t, std::size_t>>(
           {{0, 0}, {1, 0}, {2, 0}, {3, 1}, {4, 2}, {5, 2}})) {
    CHECK(prompt::mean_line(tier) == MEAN_LINES.at(band));
    CHECK(prompt::drowsy_line(tier) == DROWSY_LINES.at(band));
  }
  for (const auto& [tier, band] : std::to_array<std::pair<std::uint8_t, std::size_t>>(
           {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 1}, {5, 2}})) {
    CHECK(prompt::erotic_line(tier) == EROTIC_LINES.at(band));
  }
}

// Derived from `render_prompt`: the whole text of each tone over the bare persona, as edits of the
// bare default prompt, which prompt_test.cpp pins.
TEST_CASE("prompt_tone::each_template_renders_the_bare_persona") {
  const auto persona = fixture_persona();
  const prompt::PromptInputs bare{.persona = persona, .now = DEFAULT_NOW};
  const std::string emotional_text =
      replace_first(empty_prompt(), "[user_profile]\n（刚认识，还不了解他）\n\n");
  REQUIRE(prompt::build_prompt(bare) == empty_prompt());
  CHECK(prompt::build_emotional_prompt(bare) == emotional_text);
  CHECK(prompt::build_focused_prompt(bare) ==
        insert_before(empty_prompt(), RULES, this_turn(WORK_TEXT)));
  CHECK(prompt::build_mean_prompt(bare) ==
        insert_before(empty_prompt(), RULES, this_turn(MEAN_LINES[0])));

  Affinity a = lines(0.40, 0.20); // (3, 2)
  a.relationship.status = RelationshipStatus::Ex;
  const std::string with_ground =
      insert_before(emotional_text, "\n\n[now]",
                    "\n\n[relationship]\n你是用户的前任\n论感情，你们现在是余情未了的故人\n"
                    "你们在一起过，已经分手：那段日子你都记得，如今你把对方当旧人相处，"
                    "分寸由你此刻的心意定");
  CHECK(prompt::build_erotic_prompt(bare, a, AffinityScope::full()) ==
        insert_before(with_ground, RULES, this_turn(EROTIC_LINES[0])));
  CHECK(prompt::build_drowsy_prompt(bare, a, AffinityScope::full()) ==
        insert_before(with_ground, RULES, this_turn(DROWSY_LINES[0])));
}

// Derived: upstream's builders have no parameter for what their tone withholds; here the builder
// leaves it out of the inputs it is handed.
TEST_CASE("prompt_tone::a_builder_reads_only_what_its_tone_keeps") {
  const auto persona = fixture_persona();
  const Affinity a = warm_affinity();
  const std::vector<prompt::ProfileGroup> profile = {{"基础画像", {"住在上海"}}};
  const std::vector<std::string> line = {"LINE"};
  const prompt::PromptInputs bare{.persona = persona, .now = DEFAULT_NOW};
  prompt::PromptInputs in = bare;
  in.emotional_context = line;
  in.nudges = ALL_NUDGES;
  CHECK(prompt::build_focused_prompt(in) == prompt::build_focused_prompt(bare));
  CHECK(prompt::build_mean_prompt(in) == prompt::build_mean_prompt(bare));
  in.profile_groups = profile;
  in.relationship_facts = line;
  in.affinity = &a;
  in.hints = line;
  in.affinity_scope = AffinityScope::full();
  in.anniversaries = line;
  CHECK(prompt::build_emotional_prompt(in) == prompt::build_emotional_prompt(bare));
}

TEST_CASE("prompt_tone::emotional_prompt_drops_the_conclusions_and_the_profile") {
  const std::string p = emotional(std::nullopt, std::nullopt);
  for (const std::string_view gone : {
           "[user_profile]",
           "刚认识",
           "[relationship]",
           "[mood]",
           "[feelings]",
           "[inner_state]",
           "[emotional_context]",
           "[this_turn]",
           "[reactions]",
       }) {
    CHECK(count(p, gone) == 0);
  }
}

TEST_CASE("prompt_tone::emotional_prompt_keeps_persona_state_world_and_traits") {
  const std::string p = emotional(std::nullopt, "- 2026-11-01：EPISODE-A");
  for (const std::string_view kept : {
           "[backstory]",
           "[speech_style]",
           "[additional_guidance]\n- TRAIT-TEXT",
           "[shared_memories]\n- 2026-11-01：EPISODE-A",
           "WORLD-DIGEST",
           "STORY-DIGEST",
           "- 此刻的穿着：白衬衫",
           "- 身上还带着：微醺",
           "- 此刻的需要：想找人说说话",
           "[now]",
           "[iron_rules",
           "[output]",
       }) {
    CHECK(contains(p, kept));
  }
  CHECK(contains(emotional(std::nullopt, std::nullopt),
                 "[shared_memories]\n（还没有专属记忆，慢慢来）"));
}

TEST_CASE("prompt_tone::emotional_prompt_length_is_the_lowest_tier_in_every_mode") {
  for (const auto mode : MODES) {
    const std::string p = emotional(mode, std::nullopt);
    CHECK(contains(p, LOWEST_TIER));
    CHECK(contains(p, prompt::rule_one(mode)));
    CHECK(count(p, "你手上有工作") == 0);
  }
}

TEST_CASE("prompt_tone::emotional_prompt_shares_the_default_prefix") {
  const auto persona = fixture_persona();
  const std::vector<core::PromptTrait> traits = {{.tag = "t", .text = "TRAIT-TEXT"}};
  const std::string d =
      prompt::build_prompt({.persona = persona, .prompt_traits = traits, .now = DEFAULT_NOW});
  const std::string e = emotional(std::nullopt, std::nullopt);
  const std::size_t cut = pos(d, "[user_profile]");
  CHECK(e.substr(0, cut) == d.substr(0, cut));
  CHECK(e.substr(cut).starts_with("[shared_memories]"));
}

TEST_CASE("prompt_tone::emotional_prompt_renders_the_quote") {
  const auto persona = fixture_persona();
  const core::QuotedMessage quote{
      .message_id = core::Uuid::nil(),
      .role = "assistant",
      .content = "QUOTED-LINE",
      .sent_at = core::utc_now() - core::Duration::minutes(5),
      .trigger = std::nullopt,
  };
  const std::string p =
      prompt::build_emotional_prompt({.persona = persona, .quote = &quote, .now = DEFAULT_NOW});
  CHECK((contains(p, "[quote]") && contains(p, "QUOTED-LINE")));
}

TEST_CASE("prompt_tone::a_focused_prompt_keeps_the_relationship_and_drops_the_feelings") {
  const std::array<std::string_view, 5> withheld = {
      "[feelings]", "[emotional_context]", CLAUSE, "REASON-LINE", TOP_TIER,
  };
  const Affinity warm = warm_affinity();
  const std::string d = full_hint(prompt::build_prompt, warm, std::nullopt, reason(), ALL_NUDGES);
  std::string f = full_hint(prompt::build_focused_prompt, warm, std::nullopt, reason(), ALL_NUDGES);
  for (const std::string_view line : withheld) {
    CHECK(contains(d, line));
    CHECK(count(f, line) == 0);
  }
  for (const std::string_view kept : {
           "[user_profile]\n[基础画像]\n- 住在上海",
           "[shared_memories]\n- FACT-LINE",
           "[relationship]",
           "[mood]",
           "[inner_state]\n- HINT-LINE",
           "[now]",
           "[iron_rules",
           "[output]",
       }) {
    CHECK(contains(f, kept));
  }
  CHECK(contains(f, LOWEST_TIER));

  // The cold-side `[mood]` directives render as on the default path.
  Affinity cold = make_affinity(0.1, 0.5, 0.5, 0.5, 0.2, 0.5);
  cold.feeling_clause = std::string{CLAUSE};
  f = full_hint(prompt::build_focused_prompt, cold, std::nullopt);
  CHECK(contains(f, "[mood]"));
  CHECK(contains(f, "语气冷淡，不主动延伸话题"));
  CHECK(contains(f, "你有点不耐烦了，回复可以更敷衍"));
  CHECK(count(f, "[feelings]") + count(f, CLAUSE) == 0);
}

TEST_CASE("prompt_tone::a_focused_prompt_holds_the_work_line_in_every_reply_mode") {
  const Affinity a = warm_affinity();
  for (const auto mode : MODES) {
    const std::string p = full_hint(prompt::build_focused_prompt, a, mode);
    CHECK(count(p, "[this_turn]") == 1);
    CHECK(contains(p, this_turn(WORK_TEXT) + std::string{RULES}));
    CHECK(contains(p, cat({"① ", prompt::rule_one(mode)})));
    CHECK(contains(p, LOWEST_TIER));
  }
}

// Three edits turn the default prompt into the focused one.
TEST_CASE("prompt_tone::a_focused_prompt_differs_from_the_default_in_three_places") {
  const Affinity a = warm_affinity();
  std::string expected = full_hint(prompt::build_prompt, a, std::nullopt);
  const std::string feelings =
      cat({"\n[feelings]（你此刻对他的真实感觉，这是内心状态，绝对不要复述）\n", CLAUSE});
  REQUIRE((contains(expected, feelings) && contains(expected, TOP_TIER)));
  expected = replace_first(expected, feelings);
  expected.replace(pos(expected, TOP_TIER), TOP_TIER.size(), LOWEST_TIER);
  expected = insert_before(expected, RULES, this_turn(WORK_TEXT));
  CHECK(full_hint(prompt::build_focused_prompt, a, std::nullopt) == expected);
}

TEST_CASE("prompt_tone::the_default_prompt_does_not_move") {
  const Affinity a = warm_affinity();
  for (const auto mode : MODES) {
    const std::string d = full_hint(prompt::build_prompt, a, mode, reason());
    CHECK(count(d, "你手上有工作") + count(d, "[this_turn]") == 0);
    CHECK((contains(d, "[feelings]") && contains(d, "[emotional_context]")));
    // The top tier holds unless `listen` drops it one tier.
    CHECK(contains(d, mode == ReplyMode::Listen
                          ? std::string_view{"[reply_length]\n最多 2 句，不超过 80 字"}
                          : TOP_TIER));
  }
}

// Bond tiers 2, 3 and 5: one of each band.
TEST_CASE("prompt_tone::a_mean_prompt_is_the_focused_prompt_with_its_own_line") {
  for (const auto& [bond, line] : std::to_array<std::pair<double, std::string_view>>(
           {{0.20, MEAN_LINES[0]}, {0.50, MEAN_LINES[1]}, {0.95, MEAN_LINES[2]}})) {
    Affinity a = lines(bond, 0.50);
    a.relationship.cold_war_since = core::utc_now();
    a.feeling_clause = std::string{CLAUSE};
    for (const auto mode : MODES) {
      const std::string m = full_hint(prompt::build_mean_prompt, a, mode);
      const std::string f = full_hint(prompt::build_focused_prompt, a, mode);
      CHECK(contains(f, WORK_TEXT));
      CHECK(m == replace_all(f, WORK_TEXT, line));
      CHECK(contains(m, "你们正在冷战"));
      CHECK(count(m, "[this_turn]") == 1);
    }
  }
}

// Chemistry tiers 2, 3 and 5: one of each band.
TEST_CASE("prompt_tone::a_drowsy_prompt_is_the_erotic_prompt_with_its_own_line") {
  for (const auto& [chem, tier, line] :
       std::to_array<std::tuple<double, std::uint8_t, std::string_view>>(
           {{0.20, 2, DROWSY_LINES[0]}, {0.50, 3, DROWSY_LINES[1]}, {0.95, 5, DROWSY_LINES[2]}})) {
    Affinity a = lines(0.70, chem);
    a.relationship.status = RelationshipStatus::Dating;
    CHECK(a.chem_tier() == tier);
    const std::string d = drowsy(a, std::nullopt);
    const std::string e = erotic(a, std::nullopt);
    CHECK(contains(e, prompt::erotic_line(tier)));
    CHECK(d == replace_all(e, prompt::erotic_line(tier), line));
    CHECK(contains(d, "[relationship]"));
    CHECK(count(d, "[user_profile]") == 0);
    CHECK(count(d, "[this_turn]") == 1);
  }
}

TEST_CASE("prompt_tone::an_erotic_prompt_is_the_emotional_one_plus_the_relationship_and_the_line") {
  Affinity a = lines(0.70, 0.70); // (4, 4)
  a.relationship.status = RelationshipStatus::Dating;
  a.feeling_clause = std::string{CLAUSE};
  const std::string p = erotic(a, std::nullopt);
  const std::string ground =
      prompt::relationship_ground(&a, AffinityScope::full(), fixture_persona());
  CHECK(contains(ground, "[relationship]"));
  CHECK(contains(p, ground));
  CHECK(contains(p, this_turn(EROTIC_LINES[1])));
  CHECK(count(p, "[this_turn]") == 1);
  CHECK(contains(p, LOWEST_TIER));
  for (const std::string_view gone : {
           std::string_view{"[user_profile]"},
           std::string_view{"[mood]"},
           std::string_view{"[feelings]"},
           CLAUSE,
           std::string_view{"[inner_state]"},
           std::string_view{"[emotional_context]"},
           std::string_view{"[reactions]"},
       }) {
    CHECK(count(p, gone) == 0);
  }
  // Nothing else moved: without its two additions it is the emotional prompt of the same inputs.
  CHECK(replace_first(replace_first(p, ground), this_turn(EROTIC_LINES[1])) ==
        emotional(std::nullopt, std::nullopt));
}

TEST_CASE("prompt_tone::an_erotic_prompt_holds_its_line_in_every_reply_mode") {
  for (const auto& [score, line] : std::to_array<std::pair<double, std::string_view>>({
           {0.20, EROTIC_LINES[0]},
           {0.50, EROTIC_LINES[0]},
           {0.70, EROTIC_LINES[1]},
           {0.95, EROTIC_LINES[2]},
       })) {
    const Affinity a = lines(score, score);
    for (const auto mode : MODES) {
      const std::string p = erotic(a, mode);
      CHECK(contains(p, this_turn(line)));
      CHECK(count(p, "[this_turn]") == 1);
      CHECK(count(p, "你手上有工作") == 0);
    }
  }
}

TEST_CASE("prompt_tone::every_prompt_with_the_relationship_block_carries_the_ex_lines") {
  Affinity a = lines(0.40, 0.20); // (3, 2)
  a.relationship.status = RelationshipStatus::Ex;
  const std::string_view block =
      "\n\n[relationship]\n你是用户的前任\n论感情，你们现在是余情未了的故人\n"
      "你们在一起过，已经分手：那段日子你都记得，如今你把对方当旧人相处，分寸由你此刻的心意定";
  CHECK(prompt::relationship_ground(&a, AffinityScope::full(), fixture_persona()) == block);
  CHECK(contains(full_hint(prompt::build_prompt, a, std::nullopt), block));
  CHECK(contains(full_hint(prompt::build_focused_prompt, a, std::nullopt), block));
  CHECK(contains(erotic(a, std::nullopt), block));
}
