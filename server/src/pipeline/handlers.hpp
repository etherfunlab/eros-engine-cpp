// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/handlers.rs`, what the reply request is built from: history rows as the
// model reads them, memory recall through the recall gate, the user's profile bullets, and the
// relationship context (`relationship_context.rs`'s loader). `reply_request.hpp` holds the builder
// itself. A failed read degrades to nothing with a warning; it never fails the turn.

#include "app_state.hpp"
#include "prompt/relationship_context.hpp"
#include "prompt/repetition.hpp"

#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/human_insight.hpp"
#include "eros/store/repo/memory.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::handlers {

// The task key of every chat handler.
inline constexpr std::string_view CHAT_TASK = "chat_companion";
// How many recent rows are fetched per turn; the window ladder picks the injected ones from them.
inline constexpr std::int64_t HISTORY_WINDOW = 20;

// Recall sizes of one call site.
struct RecallTier {
  std::int32_t grouped_k;
  std::int32_t raw_k;
  std::int32_t relationship_k;
};
inline constexpr RecallTier TEXT_RECALL_TIER{.grouped_k = 2, .raw_k = 4, .relationship_k = 3};

// `label` and its bullets.
using ProfileGroups = std::vector<std::pair<std::string, std::vector<std::string>>>;

// The caller's traits a tier's allow-list keeps, and the tags it drops; no list keeps all.
std::pair<std::vector<core::PromptTrait>, std::vector<std::string>>
filter_traits(std::span<const core::PromptTrait> traits,
              const std::optional<std::vector<std::string>>& allow);

// A user row's text as the model reads it: the input filter's rewrite when it is not blank, else
// the content. The view is into `msg`.
std::string_view effective_user_text(const store::repo::chat::ChatMessage& msg);
std::string_view effective_user_text(const store::repo::chat::ChatMessage&&) = delete;

// An assistant row as the model reads it: its content, its leading sentence and action blocks
// stripped when `strip`, then the `[你的照片：{caption}]` marker of a row with a picture.
std::string model_facing_assistant_text(const store::repo::chat::ChatMessage& msg, bool strip);

// The text a `[reactions]` quote is cut from: her line as the injected history shows it, or the
// content itself when stripping leaves nothing of it.
std::string reaction_quote_source(std::string_view content, bool strip);

// The `[用户发送了一张图片]` preamble of a stored `metadata.vision`; none without a description.
std::optional<std::string> build_image_preamble(const core::Value& vision);

// A user row as the model reads it: the effective text behind its action's marker, worded with the
// stored `fkk` by `romance_compatible`, and its picture's preamble.
std::string model_facing_user_text(const store::repo::chat::ChatMessage& msg,
                                   bool romance_compatible);

// The recall query of a user row: the effective text, or a described picture's description when
// that is blank.
std::string recall_query_text(const store::repo::chat::ChatMessage& msg);

// History rows, oldest first, as they reach the model: rows of a channel and of an unknown role
// are left out, and with `strip` an assistant row that strips to nothing is too.
// `romance_compatible` is the turn's, for the user rows' stored `fkk`.
std::vector<repetition::Injected>
model_facing_history(const std::vector<store::repo::chat::ChatMessage>& history, bool strip,
                     bool romance_compatible);

// `injected` without its duplicated rows, one log line when any was dropped; unchanged when
// `disabled`.
std::vector<repetition::Injected>
apply_echo_cancellation(std::vector<repetition::Injected> injected, const core::Uuid& current_id,
                        bool disabled, const core::Uuid& session_id);

// What one turn's memory recall fetched, before the recall gate.
struct Recalled {
  RecallTier tier;
  std::vector<store::repo::memory::MemoryRow> grouped;
  std::vector<store::repo::memory::MemoryRow> raw;
  std::vector<std::string> relationship;

  // The profile groups (the categorised rows under their labels, else the raw ones as `近况`) and
  // the relationship rows the gate lets into the prompt.
  [[nodiscard]] std::pair<ProfileGroups, std::vector<std::string>> render(core::RecallGate gate) &&;
};

// Embed `query_text` once and search the layers that are on: `x_on` the profile layer (with the
// relationship one), `y_on` the relationship layer. Nothing is sent when both are off or the query
// is blank. The second value is the query's embedding, for the later searches of the turn.
boost::asio::awaitable<std::pair<Recalled, std::optional<std::vector<float>>>>
recall_memory(AppState state, core::Uuid user_id, core::Uuid instance_id, std::string query_text,
              bool x_on, bool y_on, RecallTier tier);

// The 基础画像 bullets of a row in label order; `Neutral` leaves the intimate fields out.
std::vector<std::string>
human_insights_to_bullets(const store::repo::human_insight::HumanInsightsRow& row,
                          core::InsightMode mode);

// Whether the recall gate lets a rendered 基础画像 bullet in; its label alone decides.
bool insight_bullet_allowed(std::string_view bullet, core::RecallGate gate);

// The user's 基础画像 bullets; nothing is read with `Off`.
boost::asio::awaitable<std::vector<std::string>>
load_human_insight_bullets(store::Pool pool, core::Uuid user_id, core::InsightMode mode);

// The lingering effects of accepted gives on the session's last turns before `before`, or on its
// newest turns without one.
boost::asio::awaitable<std::expected<std::vector<core::ActiveEffect>, store::Error>>
load_effects(store::Pool pool, core::Uuid session_id, std::optional<core::Uuid> before);

// The persona's needs carried to the reader's moment: the newest rating before `before`, carried to
// that row's own time, or without one the newest of all, carried to `now`; none without a rating.
// `habits` set how `indulgence` drifts.
boost::asio::awaitable<std::expected<std::optional<core::Needs>, store::Error>>
load_needs(store::Pool pool, core::Uuid instance_id, std::optional<core::Uuid> before,
           core::Timestamp now, core::Habits habits);

// `load_habits`: the habits on the persona's card, for a reader that has not loaded the persona;
// none for an instance without one.
boost::asio::awaitable<std::expected<core::Habits, store::Error>>
load_habits(store::Pool pool, core::Uuid instance_id);

// The relationship context of `instance_id`; none when the relationship layer is off. Each read
// degrades on its own. The journal search is skipped without a query embedding.
boost::asio::awaitable<std::optional<relationship_context::RelationshipContext>>
load_relationship_context(AppState state, core::Uuid instance_id,
                          std::optional<std::vector<float>> query_embedding,
                          bool relationship_layer_on);

// The latest episodes of `instance_id` and nothing else, as `load_relationship_context` reads them;
// none when the relationship layer is off.
boost::asio::awaitable<std::optional<relationship_context::RelationshipContext>>
load_recent_episodes(AppState state, core::Uuid instance_id, bool relationship_layer_on);

} // namespace eros::server::pipeline::handlers
