// SPDX-License-Identifier: MIT
// Upstream's tests of the activity judge's prompt (`prompt.rs`).
#include "prompt/judge.hpp"
#include "support/prompt_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

namespace {

using namespace eros::server::testing;
namespace prompt = eros::server::prompt;

} // namespace

TEST_CASE("prompt_judge::activity_judge_system_prompt_states_the_three_part_contract") {
  const std::string_view s = prompt::activity_judge_system_prompt();
  CHECK(contains(s, "档位评的是整场约会"));
  CHECK(contains(s, "不要为它辩护或背书"));
  CHECK(contains(s, "不超过 400 字"));
  for (const std::string_view kind : {
           "confession",
           "first_intimacy",
           "conflict",
           "reconciliation",
           "promise",
           "shared_plan",
           "user_shared_milestone",
       }) {
    CHECK(contains(s, std::string{kind} + ": "));
  }
  CHECK(count(s, "gift") == 0);
  CHECK(contains(
      s,
      R"({"warmth": 2, "trust": {"grade": 0, "direction": "up"}, "intrigue": {"grade": 0, "direction": "up"}, "intimacy": {"grade": 0, "direction": "up"}, "tension": {"grade": 0, "direction": "up"}, "patience": 2, "reason": "...", "episode": "...", "moments": [{"kind": "promise", "summary": "...", "due_on": null}]})"));
}

TEST_CASE("prompt_judge::activity_judge_user_payload_renders_bands_invitation_and_transcript") {
  const auto a = fixture_affinity();
  const std::string_view invitation = "对方邀请你去约会：地点「海边」，安排「散步」，大约 1 小时";
  const std::string_view transcript = "对方：走吧\nMia：好";
  CHECK(prompt::activity_judge_user_payload("Mia", a, invitation, "好呀", transcript, 0) ==
        "角色名：Mia\n"
        "当前档位：trust=低 intrigue=中 intimacy=低 tension=低\n"
        "\n"
        "对方邀请你去约会：地点「海边」，安排「散步」，大约 1 小时\n"
        "你的答复：好呀\n"
        "\n"
        "约会时的对话：\n"
        "对方：走吧\n"
        "Mia：好");

  const std::string cut =
      prompt::activity_judge_user_payload("Mia", a, invitation, "好呀", transcript, 13);
  CHECK(cut.ends_with("约会时的对话：\n（更早的 13 行省略）\n对方：走吧\nMia：好"));
  CHECK(count(cut, "0.") == 0);
  // Derived: an empty transcript adds no line.
  CHECK(prompt::activity_judge_user_payload("Mia", a, invitation, "好呀", "", 0)
            .ends_with("约会时的对话："));
}
