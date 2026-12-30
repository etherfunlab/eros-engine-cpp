// SPDX-License-Identifier: MIT
#include "pipeline/judge.hpp"

#include "app_state.hpp"
#include "dto.hpp"
#include "pipeline/action_rules.hpp"
#include "pipeline/reasoning_call.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/transcript.hpp"
#include "prompt/prompt.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/ghost.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/pde.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/text.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
using core::ActionType;
using core::json::JsonReader;

constexpr auto PDE_ACTION_WIRE = std::to_array<core::Wire<PdeAction>>({
    {PdeAction::ReplyText, "reply_text"},
    {PdeAction::Ghost, "ghost"},
    {PdeAction::ReplyImage, "reply_image"},
    {PdeAction::ReplyTextImage, "reply_text_image"},
    {PdeAction::ProductQa, "product_qa"},
});

VerdictNeeds read_verdict_needs(JsonReader& r) {
  static constexpr std::array<std::string_view, 4> kFields{"social", "emotional", "outing",
                                                           "indulgence"};
  static constexpr std::array kDefaults{false, false, true, true};
  std::optional<core::NeedLevel> social;
  std::optional<core::NeedLevel> emotional;
  std::optional<core::NeedLevel> outing;
  std::optional<core::NeedLevel> indulgence;
  dto::read_struct(r, "struct VerdictNeeds", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 0) {
      social = core::read_need_level(r);
    } else if (i == 1) {
      emotional = core::read_need_level(r);
    } else if (i == 2) {
      outing = dto::optional(r, core::read_need_level);
    } else {
      indulgence = dto::optional(r, core::read_need_level);
    }
  });
  if (!social) {
    r.missing_field("social");
  }
  if (!emotional) {
    r.missing_field("emotional");
  }
  return {.social = *social, .emotional = *emotional, .outing = outing, .indulgence = indulgence};
}

// `lenient_needs`: any value, which is needs or none.
std::optional<VerdictNeeds> read_lenient_needs(JsonReader& r) {
  const std::string text = core::json::value_text(r.read_value());
  const auto needs = core::json::from_str(text, read_verdict_needs);
  return needs ? std::optional(*needs) : std::nullopt;
}

PdeVerdict read_verdict(JsonReader& r) {
  static constexpr std::array<std::string_view, 9> kFields{
      "action",       "inner_state", "reply_mode",      "reason", "image_ref",
      "aspect_ratio", "clothing",    "action_response", "needs"};
  static constexpr std::array kDefaults{false, true, true, true, true, true, true, true, true};
  std::optional<PdeAction> action;
  PdeVerdict out;
  dto::read_struct(r, "struct PdeVerdict", kFields, kDefaults, false, [&](std::size_t i) {
    switch (i) {
    case 0:
      action = core::json::read_unit_enum(r, PDE_ACTION_WIRE);
      break;
    case 1:
      out.inner_state = r.read_string();
      break;
    case 2:
      out.reply_mode = dto::optional(r, core::read_reply_mode);
      break;
    case 3:
      out.reason = dto::read_optional_string(r);
      break;
    case 4:
      out.image_ref = core::read_image_ref(r);
      break;
    case 5:
      out.aspect_ratio = dto::read_optional_string(r);
      break;
    case 6:
      out.clothing = dto::read_optional_string(r);
      break;
    case 7:
      out.action_response = dto::optional(r, core::read_action_response);
      break;
    default:
      out.needs = read_lenient_needs(r);
      break;
    }
  });
  if (!action) {
    r.missing_field("action");
  }
  out.action = *action;
  return out;
}

constexpr std::string_view RESPONSE_FORMAT = R"({
  "type": "json_schema",
  "json_schema": {
    "name": "pde_verdict",
    "strict": true,
    "schema": {
      "type": "object",
      "additionalProperties": false,
      "required": ["action", "inner_state", "reply_mode", "reason", "image_ref", "aspect_ratio",
                   "clothing", "action_response", "needs"],
      "properties": {
        "action": { "type": "string",
          "enum": ["reply_text", "ghost", "reply_image", "reply_text_image", "product_qa"] },
        "inner_state": { "type": "string" },
        "reply_mode": { "type": ["string", "null"],
          "enum": ["listen", "follow", "ask", "judge", null] },
        "reason": { "type": ["string", "null"] },
        "image_ref": { "type": "string", "enum": ["face", "previous"] },
        "aspect_ratio": { "type": ["string", "null"],
          "enum": ["1:1", "3:4", "4:3", "9:16", "16:9", null] },
        "clothing": { "type": ["string", "null"] },
        "action_response": { "type": ["string", "null"],
          "enum": ["accept", "refuse", null] },
        "needs": { "type": ["object", "null"],
          "additionalProperties": false,
          "required": ["social", "emotional", "outing", "indulgence"],
          "properties": {
            "social": { "type": "string", "enum": ["low", "mid", "high"] },
            "emotional": { "type": "string", "enum": ["low", "mid", "high"] },
            "outing": { "type": "string", "enum": ["low", "mid", "high"] },
            "indulgence": { "type": "string", "enum": ["low", "mid", "high"] }
          } }
      }
    }
  }
})";

// `text` trimmed; none when nothing is left of it.
std::optional<std::string_view> filled(std::optional<std::string_view> text) {
  if (!text) {
    return std::nullopt;
  }
  const std::string_view trimmed = core::trim(*text);
  return trimmed.empty() ? std::nullopt : std::optional(trimmed);
}

std::string joined(std::span<const std::string> parts, std::string_view separator) {
  std::string out;
  for (const std::string& part : parts) {
    if (!out.empty()) {
      out += separator;
    }
    out += part;
  }
  return out;
}

std::string_view yes_no(bool value) { return value ? "是" : "否"; }

std::string_view band_zh(core::PatienceBand band) {
  switch (band) {
  case core::PatienceBand::High:
    return "高";
  case core::PatienceBand::Mid:
    return "中";
  case core::PatienceBand::Low:
    break;
  }
  return "低";
}

std::string_view band_en(core::PatienceBand band) {
  switch (band) {
  case core::PatienceBand::High:
    return "high";
  case core::PatienceBand::Mid:
    return "mid";
  case core::PatienceBand::Low:
    break;
  }
  return "low";
}

std::string_view level_zh(core::NeedLevel level) {
  switch (level) {
  case core::NeedLevel::Low:
    return "低";
  case core::NeedLevel::Mid:
    return "中";
  case core::NeedLevel::High:
    break;
  }
  return "高";
}

// `[关系]`: the settled status and the cold war; without a status, a cold war alone.
std::string relationship_line(const core::Relationship& relationship) {
  const bool cold_war = relationship.cold_war();
  if (relationship.status == core::RelationshipStatus::None) {
    return cold_war ? "[关系] 冷战中=是\n" : "";
  }
  return std::format("[关系] 状态={}；冷战中={}\n", core::zh(relationship.status),
                     yes_no(cold_war));
}

// `[产品咨询]`: nothing where product answers are off.
std::string product_qa_section(const std::optional<std::string>& recent) {
  if (!recent) {
    return "";
  }
  std::string out = "[产品咨询] 本轮可答产品问题=是\n";
  if (!recent->empty()) {
    out += std::format("[最近产品咨询]\n{}\n", *recent);
  }
  return out;
}

// `[需求]`: always there, as a missing line would read as all low; `享受` shows only when high.
std::string needs_line(const std::optional<core::Needs>& needs) {
  if (!needs) {
    return "[需求] 尚未判定\n";
  }
  return std::format("[需求] 社交欲={} 情感需求={} 外出={}{}\n", level_zh(needs->social),
                     level_zh(needs->emotional), level_zh(needs->outing),
                     needs->indulgence == core::NeedLevel::High ? " 享受=高" : "");
}

// `[label] text` on its own line; nothing without a text.
std::string labelled(std::string_view label, const std::optional<std::string>& text) {
  return text ? std::format("[{}] {}\n", label, *text) : "";
}

// What she owns and what she dresses from, and a blank line after them.
std::string items_block(const core::CompanionPersona& persona) {
  std::string out = labelled("你的物品", prompt::item_list(persona, core::ItemKind::Item));
  out += labelled("你的衣柜", prompt::item_list(persona, core::ItemKind::Clothing));
  if (!out.empty()) {
    out += '\n';
  }
  return out;
}

template <class T>
void put_some(core::Value& object, std::string_view key, const std::optional<T>& value) {
  if (value) {
    object[std::string(key)] = *value;
  }
}

// `VerdictAudit`: what the judge said, but for the mode and the dice, which are the plan's.
core::Value verdict_audit(const PdeVerdict& verdict, std::optional<core::ReplyMode> mode,
                          std::optional<core::TurnNudges> nudges) {
  core::Value out = core::Value::object();
  out["action"] = as_str(verdict.action);
  out["inner_state"] = verdict.inner_state;
  if (mode) {
    out["reply_mode"] = core::as_str(*mode);
  }
  out["nudges"] = nudges ? core::Value(core::Json(*nudges)) : core::Value(nullptr);
  put_some(out, "reason", verdict.reason);
  out["image_ref"] = core::Value(core::Json(verdict.image_ref));
  put_some(out, "aspect_ratio", verdict.aspect_ratio);
  put_some(out, "clothing", verdict.clothing);
  if (verdict.action_response) {
    out["action_response"] = core::as_str(*verdict.action_response);
  }
  if (verdict.needs) {
    core::Json needs = core::Json::object();
    needs["social"] = verdict.needs->social;
    needs["emotional"] = verdict.needs->emotional;
    core::detail::put_optional(needs, "outing", verdict.needs->outing);
    core::detail::put_optional(needs, "indulgence", verdict.needs->indulgence);
    out["needs"] = core::Value(needs);
  }
  return out;
}

} // namespace

std::string_view as_str(PdeAction self) {
  return std::ranges::find(PDE_ACTION_WIRE, self, &core::Wire<PdeAction>::first)->second;
}

core::Needs VerdictNeeds::resolve(const std::optional<core::Needs>& shown) const {
  return {
      .social = social,
      .emotional = emotional,
      .outing = outing.value_or(shown ? shown->outing : core::NeedLevel::Mid),
      .indulgence = indulgence.value_or(shown ? shown->indulgence : core::NeedLevel::Mid),
  };
}

std::optional<PdeVerdict> parse_pde_verdict(std::string_view text) {
  return parse_llm_json(text, read_verdict);
}

core::Value pde_response_format() { return core::json::parse_value(RESPONSE_FORMAT).value(); }

asio::awaitable<PdeDecisionRun> run_pde_decision(AppState state, core::Uuid session_id,
                                                 llm::model_config::ResolvedPde pde,
                                                 std::string ctx, ReasoningSink on_reasoning) {
  std::vector<std::string> chain{std::move(pde.model)};
  chain.insert(chain.end(), pde.fallback_model.begin(), pde.fallback_model.end());
  JudgeCall call{
      .task = "pde_decision",
      .session_id = session_id,
      .chain = std::move(chain),
      .system = std::move(pde.decision_prompt),
      .user = std::move(ctx),
      .temperature = static_cast<float>(pde.temperature),
      .max_tokens = pde.max_tokens,
      .sampling = std::move(pde.sampling),
      .response_format = std::nullopt,
      .open_cap = pde.timeout,
      .attempt_budget = pde.timeout,
  };
  if (pde.structured_output) {
    call.response_format = pde_response_format();
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await reasoning_call<PdeVerdict>(std::move(state), std::move(call),
                                                parse_pde_verdict, std::move(on_reasoning));
}

bool image_capability_available(bool executor_available,
                                const llm::model_config::ModelConfig& model_config) {
  return executor_available && model_config.has_task("chat_image_prompt_compose");
}

ActionType guard_action(PdeAction proposed, const core::Affinity& affinity,
                        const core::ConversationSignals& signals, bool image_executor_available,
                        bool product_qa_available, bool action_turn) {
  switch (proposed) {
  case PdeAction::Ghost: {
    const core::GhostSignals ghost{
        .message_count = signals.message_count,
        .hours_since_last_ghost = signals.hours_since_last_ghost,
    };
    return !action_turn && core::ghost_permitted(affinity, ghost) ? ActionType::Ghost
                                                                  : ActionType::ReplyText;
  }
  case PdeAction::ReplyImage:
    return image_executor_available ? ActionType::ReplyImage : ActionType::ReplyText;
  case PdeAction::ReplyTextImage:
    return image_executor_available ? ActionType::ReplyTextImage : ActionType::ReplyText;
  case PdeAction::ProductQa:
    return !action_turn && product_qa_available ? ActionType::ProductQa : ActionType::ReplyText;
  case PdeAction::ReplyText:
    break;
  }
  return ActionType::ReplyText;
}

core::ActionPlan apply_ghosting_killswitch(core::ActionPlan plan, bool ghosting_enabled,
                                           const core::DecisionInput& input,
                                           std::vector<std::string> hints) {
  if (ghosting_enabled || plan.action_type != ActionType::Ghost) {
    return plan;
  }
  return core::plan_for(input, ActionType::ReplyText, std::move(hints), std::nullopt, std::nullopt,
                        core::ImageRef::Face, std::nullopt, std::nullopt);
}

std::string build_persona_brief(const core::CompanionPersona& persona) {
  std::vector<std::string> head;
  if (const std::string_view name = core::trim(persona.genome.name); !name.empty()) {
    head.emplace_back(name);
  }
  if (const auto gender = filled(prompt::meta_str(persona, "gender"))) {
    head.emplace_back(*gender);
  }
  if (const auto age = prompt::meta_i32(persona, "age")) {
    head.push_back(std::format("{}岁", *age));
  }
  if (const auto mbti = filled(prompt::meta_str(persona, "mbti"))) {
    head.emplace_back(*mbti);
  }

  std::vector<std::string> lines;
  if (!head.empty()) {
    lines.push_back("[角色人格] " + joined(head, "，"));
  }
  if (const auto style = filled(prompt::meta_str(persona, "speech_style"))) {
    lines.push_back(std::format("说话风格：{}", *style));
  }
  const auto quirks = prompt::meta_string_array_joined(persona, "quirks");
  if (const auto text = filled(quirks)) {
    lines.push_back(std::format("口癖：{}", *text));
  }
  if (const auto tips = filled(persona.genome.tip_personality)) {
    lines.push_back(std::format("打赏人格：{}", *tips));
  }
  return joined(lines, "\n");
}

std::string render_product_qa_pairs(std::span<const std::pair<std::string, std::string>> pairs) {
  std::vector<std::string> lines;
  lines.reserve(pairs.size());
  for (const auto& [question, answer] : pairs) {
    lines.push_back(std::format("用户: {}\n回答: {}", question, answer));
  }
  return joined(lines, "\n");
}

std::string build_pde_ctx(const JudgeTranscript& transcript, const core::DecisionInput& input,
                          const PdeCtxExtras& extras) {
  const core::Affinity& affinity = input.affinity;
  const core::ConversationSignals& signals = input.signals;
  const auto* const message = std::get_if<core::Event::UserMessage>(&input.event.value);

  std::string brief = build_persona_brief(input.persona);
  if (!brief.empty()) {
    brief += "\n\n";
  }
  const std::string outfit = message != nullptr && message->outfit
                                 ? labelled("指定穿着", std::format("「{}」", *message->outfit))
                                 : "";
  // The relationship reaches the judge as buckets only, with no numbers: it ranks stated facts
  // well and folds axes badly. Every line whose negative is itself a signal is always there.
  return std::format("{}{}[最近对话]\n{}\n\n"
                     "[亲密度] 当前档位=第 {} 档\n"
                     "[耐心] 当前档位={}\n"
                     "{}"
                     "[信号] message_count={} hours_since_last_message={:.1f} ghost_streak={} "
                     "hours_since_last_ghost={}\n"
                     "[图片能力] 本轮可发图={}\n"
                     "[近期图片] 最近{}条消息内已发图={} 张；上一条 AI 消息是图片={}"
                     "（以本行计数为准，对话记录里的图片标记仅供参考）\n"
                     "{}{}{}{}{}{}\n"
                     "[用户最新消息]\n{}",
                     brief, items_block(input.persona),
                     core::trim(transcript.transcript).empty() ? "（无）" : transcript.transcript,
                     affinity.intimacy_rung(), band_zh(affinity.patience_band()),
                     relationship_line(affinity.relationship), signals.message_count,
                     signals.hours_since_last_message, signals.ghost_streak,
                     signals.hours_since_last_ghost
                         ? std::format("{:.1f}", *signals.hours_since_last_ghost)
                         : "none",
                     yes_no(extras.image_available), INPUT_FILTER_CONTEXT_TURNS,
                     transcript.images_in_window, yes_no(transcript.last_assistant_is_image),
                     product_qa_section(extras.product_qa_recent), needs_line(extras.needs),
                     labelled("近期事件", extras.event), labelled("身体状态", extras.body_state),
                     labelled("用户动作", action_text(input, extras.decided)), outfit,
                     message != nullptr ? std::string_view(message->content) : std::string_view());
}

core::Value pde_inputs_snapshot(const core::Affinity& affinity,
                                const std::optional<core::Needs>& needs) {
  core::Value axes = core::Value::object();
  axes["warmth"] = affinity.warmth;
  axes["trust"] = affinity.trust;
  axes["intrigue"] = affinity.intrigue;
  axes["intimacy"] = affinity.intimacy;
  axes["patience"] = affinity.patience;
  axes["tension"] = affinity.tension;
  core::Value out = core::Value::object();
  out["v"] = 1;
  out["intimacy_rung"] = affinity.intimacy_rung();
  out["patience_band"] = band_en(affinity.patience_band());
  out["relationship_status"] = core::as_str(affinity.relationship.status);
  out["cold_war"] = affinity.relationship.cold_war();
  out["bond"] = affinity.bond_score();
  out["chemistry"] = affinity.chemistry_score();
  out["axes"] = std::move(axes);
  out["needs"] = needs ? core::Value(core::Json(*needs)) : core::Value(nullptr);
  return out;
}

std::optional<core::Value> pde_audit_payload(const PdeDecisionRun& run,
                                             std::optional<core::ReplyMode> mode,
                                             std::optional<core::TurnNudges> nudges) {
  if (run.verdict) {
    core::Value out = verdict_audit(*run.verdict, mode, nudges);
    out["reasoning"] = run.reasoning.empty() ? core::Value(nullptr) : core::Value(run.reasoning);
    return out;
  }
  if (run.reasoning.empty()) {
    return run.raw ? std::optional(core::Value(*run.raw)) : std::nullopt;
  }
  core::Value out = core::Value::object();
  put_some(out, "raw", run.raw);
  out["reasoning"] = run.reasoning;
  return out;
}

std::string_view action_type_audit_str(ActionType action) {
  switch (action) {
  case ActionType::ReplyText:
    return "reply_text";
  case ActionType::Ghost:
    return "ghost";
  case ActionType::ReplyImage:
    return "reply_image";
  case ActionType::ReplyTextImage:
    return "reply_text_image";
  case ActionType::Proactive:
    return "proactive";
  case ActionType::ProductQa:
    break;
  }
  return "product_qa";
}

} // namespace eros::server::pipeline
