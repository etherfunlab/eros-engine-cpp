// SPDX-License-Identifier: MIT
#include "pipeline/wardrobe.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "log.hpp"
#include "pipeline/inner_state.hpp"
#include "pipeline/output_filter.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/turn.hpp"
#include "prompt/prompt.hpp"
#include "timeout.hpp"

#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::wardrobe {

namespace {

namespace asio = boost::asio;
namespace image_events = store::repo::image_events;
using core::CompanionPersona;
using core::WearStyle;
using image_events::LastWorn;
using llm::model_config::WARDROBE_TASK;
using log::kTarget;

// The body the payload writes for a section that has nothing.
constexpr std::string_view NONE = "（无）";
// Her clothing on an accepted `leaf`.
constexpr std::string_view LEAF = "身上只用几片树叶遮着";
// The bare half of the `topless` line.
constexpr std::string_view TOPLESS = "上身什么都没穿";

// A trimmed, non-blank text, else none.
std::optional<std::string_view> present(std::optional<std::string_view> text) {
  if (!text) {
    return std::nullopt;
  }
  const std::string_view trimmed = core::trim(*text);
  return trimmed.empty() ? std::nullopt : std::optional{trimmed};
}

// The composer's rule for `[最近场景]` and `[对方最新消息]`: the text as given, `（无）` when
// blank.
std::string_view verbatim(std::string_view text) { return present(text) ? text : NONE; }

// `topless` over her last picture: its lower half kept, nothing above. A `topless` picture's line
// stays as it is; without a last picture, or over one whose clothing was empty, she is bare above
// the waist.
std::string topless_line(const LastWorn* last) {
  if (last == nullptr || last->clothing.empty()) {
    return std::string(TOPLESS);
  }
  if (last->wear == core::as_str(WearStyle::Topless)) {
    return last->clothing;
  }
  return std::format("{}，下半身还是原来的：{}", TOPLESS, last->clothing);
}

// The line the engine itself writes for an accepted `ask_wear` of `style`.
std::optional<std::string> engine_line(std::optional<WearStyle> style,
                                       const prompt::WaterWear& water) {
  std::optional<std::string_view> line;
  if (style == WearStyle::Swimsuit) {
    line = prompt::swimsuit(water, false);
  } else if (style == WearStyle::Towel) {
    line = prompt::towel_line(water.romance_compatible);
  } else if (style == WearStyle::Leaf) {
    line = LEAF;
  }
  return line ? std::optional{std::string(*line)} : std::nullopt;
}

// Whether the card's `key` is a JSON `true`.
bool leaning_flag(const CompanionPersona& persona, std::string_view key) {
  const core::Value& art = persona.genome.art_metadata;
  const auto found = art.find(key);
  return found != art.end() && found->is_boolean() && found->get<bool>();
}

// The card's `key` as `love` or `dislike`; any other value reads as absent.
std::optional<std::string_view> taste(const CompanionPersona& persona, std::string_view key) {
  const auto value = prompt::meta_str(persona, key);
  return value == "love" || value == "dislike" ? value : std::nullopt;
}

// `underwear` as `taste` reads it, absent with `no_underwear` among her worlds.
std::optional<std::string_view> underwear(const CompanionPersona& persona) {
  if (prompt::persona_traits(persona).setting.contains(core::Setting::NoUnderwear)) {
    return std::nullopt;
  }
  return taste(persona, "underwear");
}

// `lines`, `separator` between; none for no lines.
std::optional<std::string> joined(const std::vector<std::string_view>& lines,
                                  std::string_view separator) {
  if (lines.empty()) {
    return std::nullopt;
  }
  std::string out(lines.front());
  for (std::size_t i = 1; i < lines.size(); ++i) {
    out += separator;
    out += lines[i];
  }
  return out;
}

// `[世界规则]`: the clothing lines of her worlds, in the card's order.
std::optional<std::string> world_rules(const CompanionPersona& persona) {
  return joined(prompt::persona_traits(persona).setting.clothing_lines(), "；");
}

// `[穿衣倾向]`: one line per card key that says something.
std::optional<std::string> leanings(const CompanionPersona& persona) {
  std::vector<std::string_view> lines;
  if (leaning_flag(persona, "fear_cold")) {
    lines.emplace_back("怕冷");
  }
  if (leaning_flag(persona, "fear_heat")) {
    lines.emplace_back("怕热");
  }
  if (const auto decorum = taste(persona, "decorum")) {
    lines.emplace_back(decorum == "love" ? "爱体面" : "不在乎体面");
  }
  if (const auto wears = underwear(persona)) {
    lines.emplace_back(wears == "love" ? "爱穿好看的内衣" : "不爱穿内衣");
  }
  return joined(lines, "\n");
}

// `[穿搭设定]`: the card's `clothing`. The view is into `persona`.
std::optional<std::string_view> brief(const CompanionPersona& persona) {
  return present(prompt::meta_str(persona, "clothing"));
}

// `[衣柜]`: her clothing items.
std::optional<std::string> items(const CompanionPersona& persona) {
  return prompt::item_list(persona, core::ItemKind::Clothing);
}

// `[上次穿着]`: 「{clothing}（{n} 分钟前）」; none without a picture, or for one whose clothing was
// left to the composer.
std::optional<std::string> worn_line(const LastWorn* worn) {
  if (worn == nullptr || worn->clothing.empty()) {
    return std::nullopt;
  }
  return std::format("{}（{} 分钟前）", worn->clothing, worn->minutes);
}

// `[label]`, a newline, the body and a blank line; nothing without a body.
std::string section(std::string_view label, std::optional<std::string_view> body) {
  return body ? std::format("[{}]\n{}\n\n", label, *body) : std::string{};
}

llm::openrouter::ChatRequest request_for(const llm::model_config::ResolvedWardrobe& config,
                                         const std::string& model, const std::string& payload) {
  llm::openrouter::ChatRequest request;
  request.model = model;
  request.messages.push_back({.role = "system", .content = config.steward_prompt});
  request.messages.push_back({.role = "user", .content = payload});
  request.temperature = static_cast<float>(config.temperature);
  request.max_tokens = config.max_tokens;
  request.sampling = config.sampling;
  request.task = WARDROBE_TASK;
  return request;
}

} // namespace

AskedWear asked_wear(std::optional<WearStyle> style, std::optional<std::string_view> name,
                     const prompt::WaterWear& water, const LastWorn* last) {
  AskedWear out{
      .wear = style ? core::as_str(*style) : "none",
      .engine = engine_line(style, water),
      .asked = {},
      .fallback = std::nullopt,
  };
  std::optional<std::string> words;
  if (style == WearStyle::Topless) {
    out.asked = "上空：上身什么都不穿，下半身保持 [上次穿着] 的样子";
    words = topless_line(last);
  } else if (style == WearStyle::Favorite) {
    // Its own words address her; the steward reads this section.
    out.asked = "她最喜欢的那身衣服";
  } else {
    words = style ? core::wear_words(*style, name) : std::nullopt;
    out.asked = words.value_or("她自己挑的一身");
  }
  out.fallback = out.engine ? out.engine : std::move(words);
  return out;
}

asio::awaitable<std::optional<LastWorn>> last_worn(store::Pool pool, core::Uuid instance_id,
                                                   std::optional<core::Uuid> driving_message,
                                                   std::optional<core::Timestamp> now) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto worn = co_await image_events::last_worn(pool, instance_id, driving_message, now,
                                               turn::WINDOW_MINUTES);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!worn) {
    log::warn(kTarget, std::format("wardrobe: last-worn read failed instance={} error={}",
                                   instance_id.to_string(), store::to_string(worn.error())));
    co_return std::nullopt;
  }
  co_return std::move(*worn);
}

bool keeps_into_the_water(core::EventKind kind) {
  return (core::is_wet(kind) || kind == core::EventKind::SunbathingTogether) &&
         core::together_group(kind) != core::ActionGroup::Nude;
}

asio::awaitable<std::optional<LastWorn>> inherited(store::Pool pool, core::Uuid instance_id,
                                                   core::EventKind kind, core::Uuid placing) {
  if (!keeps_into_the_water(kind)) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto worn = co_await last_worn(pool, instance_id, placing, std::nullopt);
  if (!worn || worn->clothing.empty() || !worn->wear) {
    co_return std::nullopt;
  }
  const auto style = core::WearStyle_parse(*worn->wear);
  if (!style || !core::kept_in(*style, kind)) {
    co_return std::nullopt;
  }
  co_return worn;
}

std::string steward_payload(const CompanionPersona& persona, const StewardAsk& ask) {
  const auto written = [](std::string_view label, std::optional<std::string_view> body) {
    return section(label, body.value_or(NONE));
  };
  std::string out = written("人物外观", present(prompt::meta_str(persona, "appearance")));
  out += written("穿搭设定", brief(persona));
  out += section("幸运色", prompt::lucky_color(persona));
  out += section("穿衣倾向", leanings(persona));
  out += section("世界规则", world_rules(persona));
  out += written("衣柜", items(persona));
  out += written("上次穿着", worn_line(ask.worn));
  out += section("对方想让她换上", ask.asked);
  out += section("此刻状态", present(ask.current_state));
  out += section("此刻所在", present(ask.place));
  out += section("刚才所在", present(ask.last_place));
  out += section("此刻时间", prompt::persona_local_time(persona, ask.now));
  out += section("最近场景", verbatim(ask.recent_scene));
  out += std::format("[对方最新消息]\n{}", verbatim(ask.latest_user_msg));
  return out;
}

core::Value steward_audit(const CompanionPersona& persona, const StewardAsk& ask,
                          std::string_view status,
                          const std::optional<std::string>& generation_id) {
  core::Value out = core::Value::object();
  out["status"] = status;
  out["brief"] = brief(persona).value_or("");
  out["items"] = items(persona).value_or("");
  out["last_worn"] = worn_line(ask.worn).value_or("");
  out["now"] = prompt::persona_local_time(persona, ask.now);
  if (ask.asked) {
    out["asked"] = *ask.asked;
  }
  if (const auto color = prompt::lucky_color(persona)) {
    out["lucky_color"] = *color;
  }
  for (const char* const key : {"fear_cold", "fear_heat"}) {
    if (leaning_flag(persona, key)) {
      out[key] = true;
    }
  }
  if (const auto decorum = taste(persona, "decorum")) {
    out["decorum"] = *decorum;
  }
  if (const auto wears = underwear(persona)) {
    out["underwear"] = *wears;
  }
  if (auto rules = world_rules(persona)) {
    out["world_rules"] = std::move(*rules);
  }
  if (generation_id) {
    out["generation_id"] = *generation_id;
  }
  return out;
}

asio::awaitable<Dressed> dress(AppState state, llm::model_config::ResolvedWardrobe config,
                               CompanionPersona persona, core::Uuid session_id,
                               turn::TurnFacts facts, std::string recent_scene) {
  const std::optional<LastWorn> worn = facts.last_worn();
  const std::optional<std::string> current_state = facts.picture_state();
  const std::optional<std::string> last_place = facts.picture_last_scene();
  const std::string latest = facts.user_line();
  std::optional<std::string_view> asked;
  if (facts.asked) {
    asked = facts.asked->asked;
  }
  const StewardAsk ask{
      .worn = worn ? &*worn : nullptr,
      .asked = asked,
      .current_state = current_state,
      .place = facts.event_lines.scene,
      .last_place = last_place,
      .now = facts.now,
      .recent_scene = recent_scene,
      .latest_user_msg = latest,
  };
  const std::string payload = steward_payload(persona, ask);

  std::vector<std::string> models{config.model};
  models.insert(models.end(), config.fallback_model.begin(), config.fallback_model.end());
  Dressed out;
  // The generation of the last attempt that answered.
  std::optional<std::string> generation_id;
  for (const std::string& model : models) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto response = co_await timeout(
        FILTER_TIMEOUT, state.openrouter->execute(request_for(config, model, payload)));
    if (!response) {
      log::warn(kTarget, std::format("wardrobe: timeout; next model={}", model));
      out.failures.push_back(filter_timeout_failure(std::string(WARDROBE_TASK), model));
      continue;
    }
    if (!*response) {
      log::warn(kTarget, std::format("wardrobe: model error; next model={} error={}", model,
                                     to_string(response->error())));
      out.failures.push_back(
          llm::failure::AttemptFailure::from_llm_error(WARDROBE_TASK, model, response->error()));
      continue;
    }
    const llm::openrouter::ChatResponse& answer = **response;
    generation_id =
        co_await record_generation(state.pool, {
                                                   .task = std::string(WARDROBE_TASK),
                                                   .session_id = session_id,
                                                   .generation_id = answer.generation_id,
                                                   .model = answer.model,
                                                   .served_model = answer.model,
                                                   .usage = answer.usage,
                                               });
    std::string clothing = sanitize_inner_state(answer.reply);
    if (clothing.empty()) {
      log::warn(kTarget, std::format("wardrobe: empty answer; next model={}", model));
      continue;
    }
    out.clothing = std::move(clothing);
    break;
  }
  out.audit = steward_audit(persona, ask, out.clothing ? "ok" : "exhausted", generation_id);
  co_return out;
}

} // namespace eros::server::pipeline::wardrobe
