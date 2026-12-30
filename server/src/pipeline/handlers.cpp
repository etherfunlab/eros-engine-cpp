// SPDX-License-Identifier: MIT
#include "pipeline/handlers.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "log.hpp"
#include "pipeline/turn.hpp"
#include "prompt/action.hpp"
#include "prompt/prompt.hpp"
#include "prompt/relationship_context.hpp"
#include "prompt/repetition.hpp"

#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/embedding.hpp"
#include "eros/llm/error.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/arc.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/human_insight.hpp"
#include "eros/store/repo/journal.hpp"
#include "eros/store/repo/memory.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::handlers {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
namespace human_insight = store::repo::human_insight;
namespace memory = store::repo::memory;
using core::IntimateField;
using log::kTarget;
using memory::MemoryRow;

// `value.get(key)`: none for a value that is no object.
const core::Value* get(const core::Value& value, std::string_view key) {
  const auto found = value.find(key);
  return found == value.end() ? nullptr : &*found;
}

// A row's `metadata.<key>`.
const core::Value* meta_get(const chat::ChatMessage& msg, std::string_view key) {
  return msg.metadata ? get(*msg.metadata, key) : nullptr;
}

// The trimmed text of a string field that is not blank.
std::optional<std::string_view> text_field(const core::Value& object, std::string_view key) {
  const core::Value* value = get(object, key);
  if (value == nullptr || !value->is_string()) {
    return std::nullopt;
  }
  const std::string_view text = core::trim(value->get_ref<const std::string&>());
  return text.empty() ? std::nullopt : std::optional{text};
}

// The 基础画像 label an intimate field renders under; the gate's filter reads the same one.
std::string_view intimate_label(IntimateField field) {
  switch (field) {
  case IntimateField::LoveValues:
    return "感情观";
  case IntimateField::RelationshipHistory:
    return "感情经历";
  case IntimateField::Kinks:
    return "性癖";
  case IntimateField::Interests:
    return "兴趣";
  case IntimateField::EmotionalNeeds:
    return "情感需求";
  case IntimateField::Family:
    return "家庭";
  case IntimateField::FinanceStatus:
    return "经济状况";
  case IntimateField::MentalHealth:
    return "心理健康";
  }
  return "";
}

// The section label of a memory's category tag.
std::string_view category_label(std::string_view category) {
  constexpr auto LABELS = std::to_array<std::pair<std::string_view, std::string_view>>({
      {"fact", "客观事实"},
      {"preference", "偏好"},
      {"event", "最近发生"},
      {"emotion", "情绪倾向"},
      {"relation", "人际关系"},
  });
  const auto* const found =
      std::ranges::find(LABELS, category, [](const auto& l) { return l.first; });
  return found == LABELS.end() ? "其他" : found->second;
}

// The 学历 label of a stored `education_level` code; an unknown code has none.
std::optional<std::string_view> education_level_label(std::string_view code) {
  constexpr auto LABELS = std::to_array<std::pair<std::string_view, std::string_view>>({
      {"secondary_or_below", "中学及以下"},
      {"associate", "专科"},
      {"bachelor", "本科"},
      {"master", "硕士"},
      {"doctorate", "博士"},
  });
  const auto* const found = std::ranges::find(LABELS, code, [](const auto& l) { return l.first; });
  return found == LABELS.end() ? std::nullopt : std::optional{found->second};
}

// A profile row's `metadata.domain`, when it is a string.
std::optional<std::string_view> memory_domain(const MemoryRow& row) {
  const core::Value* domain = row.metadata ? get(*row.metadata, "domain") : nullptr;
  if (domain == nullptr || !domain->is_string()) {
    return std::nullopt;
  }
  return domain->get_ref<const std::string&>();
}

// `result`, or `fallback` with upstream's warning when the read failed.
template <class T> T or_warn(std::expected<T, store::Error> result, std::string_view what) {
  if (result) {
    return std::move(*result);
  }
  log::warn(kTarget, std::format("{}: {}", what, to_string(result.error())));
  return T{};
}

// As `or_warn`, for the warnings that carry the error and the instance as fields.
template <class T>
T or_warn(std::expected<T, store::Error> result, std::string_view what,
          const core::Uuid& instance_id) {
  if (result) {
    return std::move(*result);
  }
  log::warn(kTarget, std::format("{} error={} instance_id={}", what, to_string(result.error()),
                                 instance_id.to_string()));
  return T{};
}

std::vector<std::string> contents_of(std::vector<MemoryRow> rows) {
  std::vector<std::string> out;
  out.reserve(rows.size());
  for (MemoryRow& row : rows) {
    out.push_back(std::move(row.content));
  }
  return out;
}

// `recall_memory_with_embedding`: the searches of the layers that are on, in the order upstream
// starts them.
asio::awaitable<Recalled> search_layers(store::Pool pool, core::Uuid user_id,
                                        core::Uuid instance_id, std::vector<float> embedding,
                                        bool x_on, bool y_on, RecallTier tier) {
  Recalled recalled{.tier = tier, .grouped = {}, .raw = {}, .relationship = {}};
  if (x_on) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto grouped =
        co_await memory::search_profile_grouped(pool, user_id, embedding, tier.grouped_k);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    recalled.grouped = or_warn(std::move(grouped), "profile-layer grouped search failed");
    auto raw = co_await memory::search(pool, user_id, std::nullopt, embedding, tier.raw_k);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    recalled.raw = or_warn(std::move(raw), "profile-layer raw search failed");
  }
  if (x_on || y_on) {
    auto relationship =
        co_await memory::search(pool, user_id, instance_id, embedding, tier.relationship_k);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    recalled.relationship =
        contents_of(or_warn(std::move(relationship), "relationship-layer memory search failed"));
  }
  log::debug(
      kTarget,
      std::format("recall_memory_with_embedding: completed user_id={} instance_id={} x_on={} "
                  "y_on={} grouped_rows={} raw_rows={} relationship_hits={}",
                  user_id.to_string(), instance_id.to_string(), x_on, y_on, recalled.grouped.size(),
                  recalled.raw.size(), recalled.relationship.size()));
  co_return recalled;
}

} // namespace

std::pair<std::vector<core::PromptTrait>, std::vector<std::string>>
filter_traits(std::span<const core::PromptTrait> traits,
              const std::optional<std::vector<std::string>>& allow) {
  std::vector<core::PromptTrait> kept;
  std::vector<std::string> dropped;
  for (const core::PromptTrait& trait : traits) {
    if (!allow || std::ranges::contains(*allow, trait.tag)) {
      kept.push_back(trait);
    } else {
      dropped.push_back(trait.tag);
    }
  }
  return {std::move(kept), std::move(dropped)};
}

std::string_view effective_user_text(const chat::ChatMessage& msg) {
  if (msg.pre_filter_content && !core::trim(*msg.pre_filter_content).empty()) {
    return *msg.pre_filter_content;
  }
  return msg.content;
}

std::string model_facing_assistant_text(const chat::ChatMessage& msg, bool strip) {
  std::string text =
      strip ? repetition::strip_action_blocks(repetition::strip_leading_sentence(msg.content))
            : msg.content;
  const core::Value* image = meta_get(msg, "image");
  if (image == nullptr) {
    return text;
  }
  const auto caption = text_field(*image, "caption");
  std::string marker = caption ? std::format("[你的照片：{}]", *caption) : "[你的照片]";
  if (core::trim(text).empty()) {
    return marker;
  }
  return text + "\n\n" + marker;
}

std::string reaction_quote_source(std::string_view content, bool strip) {
  if (!strip) {
    return std::string{content};
  }
  std::string stripped =
      repetition::strip_action_blocks(repetition::strip_leading_sentence(content));
  if (core::trim(stripped).empty() && !core::trim(content).empty()) {
    return std::string{content};
  }
  return stripped;
}

std::optional<std::string> build_image_preamble(const core::Value& vision) {
  const auto description = text_field(vision, "description");
  if (!description) {
    return std::nullopt;
  }
  std::string out = std::format("[用户发送了一张图片]\n画面：{}", *description);
  constexpr auto OPTIONAL = std::to_array<std::pair<std::string_view, std::string_view>>(
      {{"ocr_text", "文字"}, {"people", "人物"}, {"scene", "场景"}});
  for (const auto& [key, label] : OPTIONAL) {
    if (const auto value = text_field(vision, key)) {
      out += std::format("\n{}：{}", label, *value);
    }
  }
  return out;
}

std::string model_facing_user_text(const chat::ChatMessage& msg, bool romance_compatible) {
  std::optional<turn::UserImage> image;
  const core::Value* vision = meta_get(msg, "vision");
  if (vision != nullptr && build_image_preamble(*vision)) {
    image = turn::UserImage{.described = std::optional<core::Value>{std::in_place, *vision}};
  } else if (meta_get(msg, "image_url") != nullptr) {
    image = turn::UserImage{.described = std::nullopt};
  }
  const core::Value* const meta = msg.metadata ? &*msg.metadata : nullptr;
  return turn::with_image(
      image ? &*image : nullptr,
      prompt::stored_user_text(meta, effective_user_text(msg), romance_compatible));
}

std::string recall_query_text(const chat::ChatMessage& msg) {
  const std::string_view caption = effective_user_text(msg);
  if (!core::trim(caption).empty()) {
    return std::string{caption};
  }
  const core::Value* vision = meta_get(msg, "vision");
  return std::string{vision == nullptr ? "" : text_field(*vision, "description").value_or("")};
}

std::vector<repetition::Injected>
model_facing_history(const std::vector<chat::ChatMessage>& history, bool strip,
                     bool romance_compatible) {
  std::vector<repetition::Injected> out;
  out.reserve(history.size());
  for (const chat::ChatMessage& msg : history) {
    if (msg.channel) {
      continue;
    }
    if (msg.role == "user") {
      out.push_back(
          {.id = msg.id, .role = "user", .text = model_facing_user_text(msg, romance_compatible)});
    } else if (msg.role == "assistant") {
      std::string text = model_facing_assistant_text(msg, strip);
      if (!strip || !core::trim(text).empty()) {
        out.push_back({.id = msg.id, .role = "assistant", .text = std::move(text)});
      }
    }
  }
  return out;
}

std::vector<repetition::Injected>
apply_echo_cancellation(std::vector<repetition::Injected> injected, const core::Uuid& current_id,
                        bool disabled, const core::Uuid& session_id) {
  if (disabled) {
    return injected;
  }
  auto [kept, stats] = repetition::cancel_echo(std::move(injected), current_id);
  if (stats.dropped > 0) {
    log::info(kTarget,
              std::format("echo cancellation: duplicate history messages dropped dropped={} "
                          "kept={} groups={} max_occ={} session_id={}",
                          stats.dropped, stats.kept, stats.groups, stats.max_occ,
                          session_id.to_string()));
  }
  return std::move(kept);
}

std::pair<ProfileGroups, std::vector<std::string>> Recalled::render(core::RecallGate gate) && {
  const std::int32_t grouped_k = gate.profile_k(tier.grouped_k);
  const std::int32_t raw_k = gate.profile_k(tier.raw_k);
  const std::int32_t relationship_k = gate.relationship_k(tier.relationship_k);
  std::size_t withheld_by_domain = 0;
  const auto allowed = [&](const MemoryRow& row) {
    const bool ok = gate.allows_memory_domain(memory_domain(row));
    withheld_by_domain += ok ? 0 : 1;
    return ok;
  };

  // The fallback is decided on what the search found, not on what the gate lets through: the raw
  // search returns categorised rows too.
  ProfileGroups groups;
  if (grouped.empty()) {
    std::vector<std::string> recent;
    for (MemoryRow& row : raw) {
      if (std::cmp_greater_equal(recent.size(), raw_k)) {
        break;
      }
      if (allowed(row)) {
        recent.push_back(std::move(row.content));
      }
    }
    if (!recent.empty()) {
      groups.emplace_back("近况", std::move(recent));
    }
  } else {
    std::optional<std::string> category;
    std::int32_t taken = 0;
    for (MemoryRow& row : grouped) {
      if (!allowed(row)) {
        continue;
      }
      if (row.category != category) {
        category = row.category;
        taken = 0;
      }
      if (taken >= grouped_k) {
        continue;
      }
      ++taken;
      const std::string_view label = category_label(row.category.value_or(""));
      if (groups.empty() || groups.back().first != label) {
        groups.emplace_back(label, std::vector<std::string>{});
      }
      groups.back().second.push_back(std::move(row.content));
    }
  }
  if (std::cmp_greater(relationship.size(), relationship_k)) {
    relationship.resize(static_cast<std::size_t>(std::max(relationship_k, 0)));
  }

  const auto chars = [](const std::vector<std::string>& items) {
    std::size_t sum = 0;
    for (const std::string& item : items) {
      sum += core::char_count(item);
    }
    return sum;
  };
  std::size_t profile_chars = 0;
  for (const auto& [label, items] : groups) {
    profile_chars += chars(items);
  }
  log::debug(kTarget,
             std::format("recall rendered through the recall gate bond_tier={} chem_tier={} "
                         "grouped_k={} raw_k={} relationship_k={} withheld_by_domain={} "
                         "profile_groups={} profile_total_chars={} relationship_hits={} "
                         "relationship_total_chars={}",
                         gate.bond_tier, gate.chem_tier, grouped_k, raw_k, relationship_k,
                         withheld_by_domain, groups.size(), profile_chars, relationship.size(),
                         chars(relationship)));
  return {std::move(groups), std::move(relationship)};
}

// The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
// uninitialised to it. NOLINTBEGIN(clang-analyzer-core.CallAndMessage)
asio::awaitable<std::pair<Recalled, std::optional<std::vector<float>>>>
recall_memory(AppState state, core::Uuid user_id, core::Uuid instance_id, std::string query_text,
              bool x_on, bool y_on, RecallTier tier) {
  using Out = std::pair<Recalled, std::optional<std::vector<float>>>;
  Recalled empty{.tier = tier, .grouped = {}, .raw = {}, .relationship = {}};
  if ((!x_on && !y_on) || core::trim(query_text).empty()) {
    co_return Out{std::move(empty), std::nullopt};
  }
  auto embedding = co_await state.embed->embed_query(query_text);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!embedding) {
    log::warn(kTarget, std::format("embed_query failed: {}", to_string(embedding.error())));
    co_return Out{std::move(empty), std::nullopt};
  }
  log::debug(kTarget, std::format("recall_memory: embedded query, dispatching pgvector search "
                                  "user_id={} query_len={} embedding_dim={} x_on={} y_on={}",
                                  user_id.to_string(), core::char_count(query_text),
                                  embedding->size(), x_on, y_on));
  auto recalled =
      co_await search_layers(state.pool, user_id, instance_id, *embedding, x_on, y_on, tier);
  co_return Out{std::move(recalled), std::move(*embedding)};
}
// NOLINTEND(clang-analyzer-core.CallAndMessage)

std::vector<std::string> human_insights_to_bullets(const human_insight::HumanInsightsRow& row,
                                                   core::InsightMode mode) {
  std::vector<std::string> out;
  if (mode == core::InsightMode::Off) {
    return out;
  }
  const auto push = [&out](const std::optional<std::string>& value, std::string_view label) {
    if (value && !core::trim(*value).empty()) {
      out.push_back(std::format("{}：{}", label, core::trim(*value)));
    }
  };
  const auto push_all = [&out](const std::vector<std::string>& values, std::string_view label) {
    std::string joined;
    for (const std::string& value : values) {
      const std::string_view part = core::trim(value);
      if (part.empty()) {
        continue;
      }
      if (!joined.empty()) {
        joined += "、";
      }
      joined += part;
    }
    if (!joined.empty()) {
      out.push_back(std::format("{}：{}", label, joined));
    }
  };

  push(row.occupation, "职业");
  push(row.education, "教育");
  if (const auto level = education_level_label(row.education_level.value_or(""))) {
    std::string_view status;
    if (row.education_status == "enrolled") {
      status = "·在读";
    } else if (row.education_status == "graduated") {
      status = "·已毕业";
    }
    out.push_back(std::format("学历：{}{}", *level, status));
  }
  push(row.mbti_guess, "MBTI");
  push(row.ideology, "意识形态");
  if (mode == core::InsightMode::Full) {
    using enum IntimateField;
    push(row.love_values, intimate_label(LoveValues));
    push(row.relationship_history, intimate_label(RelationshipHistory));
    push_all(row.interests, intimate_label(Interests));
    push(row.emotional_needs, intimate_label(EmotionalNeeds));
    push(row.family, intimate_label(Family));
    push(row.finance_status, intimate_label(FinanceStatus));
    push_all(row.kinks, intimate_label(Kinks));
    push(row.mental_health, intimate_label(MentalHealth));
  }
  push(row.life_rhythm, "作息");
  push(row.social_pattern, "社交模式");
  push_all(row.personality_traits, "性格特质");
  push(row.future_plans, "未来计划");
  return out;
}

bool insight_bullet_allowed(std::string_view bullet, core::RecallGate gate) {
  const auto* const field = std::ranges::find_if(core::IntimateField_ALL, [&](IntimateField f) {
    const std::string_view label = intimate_label(f);
    return bullet.starts_with(label) && bullet.substr(label.size()).starts_with("：");
  });
  return field == core::IntimateField_ALL.end() || gate.allows(*field);
}

asio::awaitable<std::vector<std::string>>
load_human_insight_bullets(store::Pool pool, core::Uuid user_id, core::InsightMode mode) {
  if (mode == core::InsightMode::Off) {
    co_return std::vector<std::string>{};
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto loaded = co_await human_insight::load(pool, user_id);
  const auto row = or_warn(std::move(loaded), "human_insights load failed");
  co_return row ? human_insights_to_bullets(*row, mode) : std::vector<std::string>{};
}

asio::awaitable<std::expected<std::vector<core::ActiveEffect>, store::Error>>
load_effects(store::Pool pool, core::Uuid session_id, std::optional<core::Uuid> before) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto rows = co_await chat::user_action_metadata(pool, session_id, before, core::MAX_STEPS);
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  co_return prompt::effects_from_metadata(*rows);
}

asio::awaitable<std::expected<std::optional<core::Needs>, store::Error>>
load_needs(store::Pool pool, core::Uuid instance_id, std::optional<core::Uuid> before,
           core::Timestamp now, core::Habits habits) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto read = co_await chat::latest_needs(pool, instance_id, before);
  if (!read) {
    co_return std::unexpected(read.error());
  }
  if (!*read) {
    co_return std::optional<core::Needs>{};
  }
  const chat::NeedsRating& rating = **read;
  const core::Duration since = rating.anchor_at.value_or(now) - rating.rated_at;
  const std::int64_t millis = since.num_microseconds().value_or(0) / 1000;
  co_return std::optional{
      core::carried(rating.needs, static_cast<double>(millis) / 3'600'000.0, habits)};
}

asio::awaitable<std::expected<core::Habits, store::Error>> load_habits(store::Pool pool,
                                                                       core::Uuid instance_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto persona = co_await store::repo::persona::load_companion(pool, instance_id);
  if (!persona) {
    co_return std::unexpected(persona.error());
  }
  co_return *persona ? prompt::persona_habits(**persona) : core::Habits{};
}

asio::awaitable<std::optional<relationship_context::RelationshipContext>>
load_recent_episodes(AppState state, core::Uuid instance_id, bool relationship_layer_on) {
  if (!relationship_layer_on) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto episodes = co_await store::repo::episode::recent(state.pool, instance_id,
                                                        relationship_context::RECENT_EPISODES);
  relationship_context::RelationshipContext ctx;
  ctx.episodes = or_warn(std::move(episodes), "relationship episodes load failed; episodes omitted",
                         instance_id);
  co_return ctx;
}

asio::awaitable<std::optional<relationship_context::RelationshipContext>>
load_relationship_context(AppState state, core::Uuid instance_id,
                          std::optional<std::vector<float>> query_embedding,
                          bool relationship_layer_on) {
  if (!relationship_layer_on) {
    co_return std::nullopt;
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto arc = co_await store::repo::arc::load(state.pool, instance_id);
  auto episodes = co_await store::repo::episode::recent(state.pool, instance_id,
                                                        relationship_context::RECENT_EPISODES);
  auto recurring = co_await store::repo::journal::recurring(state.pool, instance_id);
  relationship_context::RelationshipContext ctx{
      .arc = or_warn(std::move(arc), "relationship arc load failed; arc omitted", instance_id),
      .episodes = or_warn(std::move(episodes),
                          "relationship episodes load failed; episodes omitted", instance_id),
      .journal_hits = {},
      .recurring = or_warn(std::move(recurring),
                           "recurring journal load failed; anniversaries omitted", instance_id),
  };
  if (query_embedding) {
    auto hits =
        co_await store::repo::journal::search(state.pool, instance_id, std::move(*query_embedding),
                                              relationship_context::JOURNAL_RECALL_K);
    ctx.journal_hits =
        or_warn(std::move(hits), "journal search failed; journal recall omitted", instance_id);
  }
  log::debug(kTarget, std::format("relationship context loaded instance_id={} arc={} episodes={} "
                                  "journal_hits={} recurring={}",
                                  instance_id.to_string(), ctx.arc.has_value(), ctx.episodes.size(),
                                  ctx.journal_hits.size(), ctx.recurring.size()));
  co_return ctx;
}

} // namespace eros::server::pipeline::handlers
