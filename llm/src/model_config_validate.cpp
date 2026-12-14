// SPDX-License-Identifier: MIT
// The boot gates of `model_config.rs` that read the prompt, tier, sampling and tone settings of the
// task blocks: `validate_extraction_prompts`, `validate_prompt_variants`,
// `validate_affinity_prompt_unset`, `validate_structuring_prompt_unset`, `validate_tier_blocks`,
// `validate_sampling` and `validate_tones`.

#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"
#include "rust_format.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::model_config {

namespace {

using namespace std::string_view_literals;
using Verdict = std::expected<void, std::string>;

// `format!("{:.1}", x)` of a bound that has one decimal exactly.
std::string one_decimal(float x) {
  std::array<char, 16> buffer{};
  const auto written =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), x, std::chars_format::fixed, 1);
  return std::string{buffer.data(), written.ptr};
}

} // namespace

Verdict ModelConfig::validate_extraction_prompts() const {
  const std::array<std::string_view, 4> names = {
      "insight_extraction",
      DREAMING_SCAN_TASK,
      "character_insight_extraction",
      "user_insight_extraction",
  };
  for (const std::string_view name : names) {
    if (has_task(name) && !detail::resolve_extract(*this, name)) {
      return std::unexpected{detail::cat(
          "[tasks.", name, "] is present but its filter_prompt is unset — eros-engine refuses to ",
          "boot. Set a filter_prompt, or remove the [tasks.", name, "] section to disable ", name,
          ".")};
    }
  }
  return {};
}

Verdict ModelConfig::validate_prompt_variants() const {
  constexpr std::string_view COMPOSE_TASK = "chat_image_prompt_compose";
  constexpr std::string_view EDIT_TASK = "chat_image_edit_compose";
  for (const std::string* name : detail::sorted_names(tasks)) {
    const TaskConfig& task = tasks.at(*name);
    if (task.filter_prompt) {
      const PromptSpec& spec = *task.filter_prompt;
      if (!std::holds_alternative<PromptSpec::Plain>(spec.value) && *name != COMPOSE_TASK &&
          *name != EDIT_TASK) {
        return std::unexpected{
            detail::cat("[tasks.", *name,
                        "].filter_prompt uses a variant shape (array/table), but only [tasks.",
                        COMPOSE_TASK, "] and [tasks.", EDIT_TASK,
                        "] read variants — eros-engine refuses to boot. Use a plain string here.")};
      }
      if (const auto shape = detail::check_variant_shape(*name, spec); !shape) {
        return shape;
      }
    }
    for (const std::string* tier_name : detail::sorted_names(task.tiers)) {
      const TierConfig& tier = task.tiers.at(*tier_name);
      if (tier.filter_prompt &&
          !std::holds_alternative<PromptSpec::Plain>(tier.filter_prompt->value)) {
        return std::unexpected{detail::cat(
            "[tasks.", *name, ".tiers.", *tier_name,
            "].filter_prompt uses a variant shape (array/table), but tier blocks never carry "
            "variants — the composer resolves with no tier, so it could never be selected. "
            "eros-engine refuses to boot. Use a plain string here.")};
      }
    }
  }
  return {};
}

Verdict ModelConfig::validate_affinity_prompt_unset() const {
  // Both affinity tasks' prompts are engine-owned: the evaluator and the feeling-clause summariser,
  // whose first-person voice and reason hygiene are load-bearing, as is the arc rewrite's reply
  // (the arc guard parses it) and the activity judge's (the evaluator over a date).
  const std::array<std::pair<std::string_view, std::string_view>, 4> engine_owned = {
      std::pair{"affinity_evaluation"sv, "https://github.com/etherfunlab/eros-engine/issues/210"sv},
      std::pair{"affinity_summary"sv,
                "docs/superpowers/specs/2026-09-03-affinity-feeling-clause-design.md"sv},
      std::pair{ARC_REWRITE_TASK,
                "docs/superpowers/specs/2026-10-28-memory-2-dreaming-plus-design.md"sv},
      std::pair{ACTIVITY_JUDGE_TASK,
                "docs/superpowers/specs/2026-11-12-activity-sub-session-design.md"sv},
  };
  for (const auto& [task, rationale] : engine_owned) {
    const TaskConfig* block = detail::find_task(*this, task);
    if (block != nullptr && block->filter_prompt) {
      return std::unexpected{detail::cat(
          "[tasks.", task,
          "].filter_prompt is set, but this task's prompt is engine-owned and deliberately not "
          "configurable — it was never read, and eros-engine refuses to boot rather than let it "
          "silently no-op. Remove the key; model/fallback/temperature/max_tokens remain "
          "configurable. Rationale: ",
          rationale)};
    }
  }
  return {};
}

Verdict ModelConfig::validate_structuring_prompt_unset() const {
  // (stage-2 task, the table its prompt must stay in lockstep with, the stage-1 task whose
  // filter_prompt is configurable)
  const std::array<std::tuple<std::string_view, std::string_view, std::string_view>, 3>
      structuring = {
          std::tuple{"character_insight_structuring"sv, "character_insights"sv,
                     "character_insight_extraction"sv},
          std::tuple{"user_insight_structuring"sv, "user_insights"sv, "user_insight_extraction"sv},
          std::tuple{"profile_rebuild"sv, "human_insights"sv, "insight_extraction"sv},
  };
  for (const auto& [task, table, stage1] : structuring) {
    const TaskConfig* block = detail::find_task(*this, task);
    if (block != nullptr && block->filter_prompt) {
      return std::unexpected{detail::cat(
          "[tasks.", task,
          "].filter_prompt is set, but this task's prompt is engine-owned and deliberately not "
          "configurable — it was never read, and eros-engine refuses to boot rather than let it "
          "silently no-op. The prompt must stay in lockstep with the ",
          table,
          " columns it fills. Remove the key; "
          "model/fallback/temperature/max_tokens/sampling remain configurable. To change what "
          "stage 1 extracts, set [tasks.",
          stage1, "].filter_prompt instead.")};
    }
  }
  return {};
}

Verdict ModelConfig::validate_tier_blocks() const {
  for (const std::string* name : detail::sorted_names(tasks)) {
    if (std::ranges::find(TIER_CONSUMING_TASKS, *name) != TIER_CONSUMING_TASKS.end()) {
      continue;
    }
    const std::vector<const std::string*> tier_names = detail::sorted_names(tasks.at(*name).tiers);
    if (tier_names.empty()) {
      continue;
    }
    std::string allowed;
    for (const std::string_view consumer : TIER_CONSUMING_TASKS) {
      if (!allowed.empty()) {
        allowed += " and ";
      }
      allowed += detail::cat("[tasks.", consumer, "]");
    }
    return std::unexpected{detail::cat(
        "[tasks.", *name, ".tiers.", *tier_names.front(),
        "] is a tier block under a task that never resolves with a tier — only ", allowed,
        " read tier blocks, so nothing in it could ever be selected. eros-engine refuses to boot "
        "rather than let it silently no-op. Move the settings to [tasks.",
        *name,
        "], or delete the block. Rationale: "
        "https://github.com/etherfunlab/eros-engine/issues/215")};
  }
  return {};
}

Verdict ModelConfig::validate_sampling() const {
  // (field, low, high, low_inclusive); `high` is always inclusive.
  struct Range {
    std::string_view field;
    float low;
    float high;
    bool low_inclusive;
  };
  constexpr std::array<Range, 4> RANGES = {
      Range{.field = "top_p", .low = 0.0F, .high = 1.0F, .low_inclusive = false},
      Range{.field = "frequency_penalty", .low = -2.0F, .high = 2.0F, .low_inclusive = true},
      Range{.field = "presence_penalty", .low = -2.0F, .high = 2.0F, .low_inclusive = true},
      Range{.field = "repetition_penalty", .low = 0.0F, .high = 2.0F, .low_inclusive = false},
  };

  for (const std::string* name : detail::sorted_names(tasks)) {
    const TaskConfig& task = tasks.at(*name);
    const std::array<std::optional<float>, 4> values = {
        task.top_p,
        task.frequency_penalty,
        task.presence_penalty,
        task.repetition_penalty,
    };
    for (std::size_t i = 0; i < RANGES.size(); ++i) {
      const std::optional<float>& value = values.at(i);
      if (!value) {
        continue;
      }
      const float v = *value;
      const Range& range = RANGES.at(i);

      if (*name == detail::EMBEDDING_TASK) {
        return std::unexpected{detail::cat(
            "[tasks].", detail::EMBEDDING_TASK, ".", range.field,
            ": embedding takes no chat-shaped sampling parameters — the key could never do "
            "anything, so eros-engine refuses to boot rather than let it silently no-op. Delete "
            "it. Rationale: https://github.com/etherfunlab/eros-engine/issues/246")};
      }

      if (!std::isfinite(v)) {
        return std::unexpected{detail::cat("[tasks].", *name, ".", range.field,
                                           ": must be a finite number, got ",
                                           detail::f32_display(v))};
      }

      const bool low_ok = range.low_inclusive ? v >= range.low : v > range.low;
      if (!low_ok || v > range.high) {
        return std::unexpected{detail::cat("[tasks].", *name, ".", range.field, ": must be in ",
                                           range.low_inclusive ? "[" : "(", one_decimal(range.low),
                                           ", ", one_decimal(range.high), "], got ",
                                           detail::f32_display(v))};
      }
    }
  }
  return {};
}

Verdict ModelConfig::validate_tones() const {
  for (const std::string* name : detail::sorted_names(tasks)) {
    const TaskConfig& task = tasks.at(*name);
    if (!task.tones) {
      continue;
    }
    const Tones& tones = *task.tones;
    const std::array<std::pair<std::string_view, double>, 5> probabilities = {
        std::pair{"emotional"sv, tones.emotional}, std::pair{"focused"sv, tones.focused},
        std::pair{"erotic"sv, tones.erotic},       std::pair{"mean"sv, tones.mean},
        std::pair{"drowsy"sv, tones.drowsy},
    };
    for (const auto& [key, v] : probabilities) {
      if (!std::isfinite(v) || v < 0.0 || v > 1.0) {
        return std::unexpected{detail::cat("[tasks].", *name, ".tones.", key,
                                           ": must be in [0.0, 1.0], got ",
                                           detail::f64_display(v))};
      }
    }
  }
  return {};
}

} // namespace eros::llm::model_config
