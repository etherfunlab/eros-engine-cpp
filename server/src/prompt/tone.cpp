// SPDX-License-Identifier: MIT
// Upstream's `prompt.rs`, the system prompts of the tones other than the default.
#include "prompt/tone.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::prompt {

namespace {

// The one `[this_turn]` line of a `focused` turn, the same at work and off work.
constexpr std::string_view FOCUSED_WORK_LINE =
    "你手上有工作，心思在工作上：回得简短利落，先顾手上的事";

// The least-hint template the `emotional`, `erotic` and `drowsy` prompts share: only the fields
// named here reach the prompt.
std::string emotional_template(const PromptInputs& in, std::optional<Erotic> erotic) {
  const PromptInputs kept{
      .persona = in.persona,
      .reply_mode = in.reply_mode,
      .clothing = in.clothing,
      .prompt_traits = in.prompt_traits,
      .world = in.world,
      .stories = in.stories,
      .quote = in.quote,
      .character_state = in.character_state,
      .now = in.now,
      .body_state = in.body_state,
      .needs = in.needs,
      .event = in.event,
      .shared_memories = in.shared_memories,
  };
  return render_prompt(kept, false, std::nullopt, erotic);
}

// The template the `focused` and `mean` prompts share: no `[emotional_context]`, no nudges, and
// `[this_turn]` holding `line` alone.
std::string focused_template(const PromptInputs& in, std::string_view line) {
  PromptInputs kept = in;
  kept.emotional_context = {};
  kept.nudges = {};
  return render_prompt(kept, true, line);
}

} // namespace

std::string_view erotic_line(std::uint8_t chem_tier) {
  if (chem_tier <= 3) {
    return "你此刻对对方有欲望：话里带着撩拨和暗示，慢一点，贴近一点";
  }
  return chem_tier == 4 ? "你现在很想要对方：语气放软、放慢，带着勾人的意味"
                        : "你的心思和身体都在对方身上：说话带着诱惑，不必遮掩";
}

std::string_view mean_line(std::uint8_t bond_tier) {
  if (bond_tier <= 2) {
    return "你还在生对方的气：话里带刺，回得冷淡简短，不主动缓和";
  }
  return bond_tier == 3 ? "你们在冷战，你不想好好说话：挑对方话里的毛病，冷言冷语，一句带过"
                        : "你心里憋着火：说话刻薄，不留情面，也不解释自己为什么生气";
}

std::string_view drowsy_line(std::uint8_t chem_tier) {
  if (chem_tier <= 2) {
    return "你们一起睡了一觉，你刚醒，脑子还没转起来：说得含糊简短，想到什么说什么";
  }
  return chem_tier == 3 ? "你刚在对方身边睡醒，人还迷糊：话少、慢半拍，带着没睡够的黏糊"
                        : "你刚醒，还赖在对方身边不想动：声音懒懒的，回得短，带一点撒娇";
}

std::string build_emotional_prompt(const PromptInputs& in) {
  return emotional_template(in, std::nullopt);
}

std::string build_erotic_prompt(const PromptInputs& in, const core::Affinity& affinity,
                                core::AffinityScope affinity_scope) {
  return emotional_template(in, Erotic{
                                    .affinity = &affinity,
                                    .scope = affinity_scope,
                                    .line = erotic_line(affinity.chem_tier()),
                                });
}

std::string build_drowsy_prompt(const PromptInputs& in, const core::Affinity& affinity,
                                core::AffinityScope affinity_scope) {
  return emotional_template(in, Erotic{
                                    .affinity = &affinity,
                                    .scope = affinity_scope,
                                    .line = drowsy_line(affinity.chem_tier()),
                                });
}

std::string build_focused_prompt(const PromptInputs& in) {
  return focused_template(in, FOCUSED_WORK_LINE);
}

std::string build_mean_prompt(const PromptInputs& in) {
  return focused_template(in, mean_line(in.affinity == nullptr ? 1 : in.affinity->bond_tier()));
}

} // namespace eros::server::prompt
