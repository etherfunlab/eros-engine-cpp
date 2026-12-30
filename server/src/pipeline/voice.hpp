// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/voice.rs`: the reply to one turn of a voice call. Its prompt is short: the
// persona, the voice directive, what the call began with, how the two stand, and what this turn
// recalls. No trait, filter, judge or post-processing of a text turn applies.

#include "app_state.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/handlers.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/effects.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace eros::server::pipeline {

// An utterance with fewer letters and digits recalls nothing: `嗯` and `好啊` are not worth an
// embedding.
inline constexpr std::size_t VOICE_RECALL_MIN_QUERY_CHARS = 4;
// How long a turn waits for its recall, the embedding and the searches together. After that it goes
// on without.
inline constexpr std::chrono::milliseconds VOICE_RECALL_BUDGET{300};
// Fewer rows than a text turn recalls: every one delays the first word.
inline constexpr handlers::RecallTier VOICE_RECALL_TIER{
    .grouped_k = 1,
    .raw_k = 2,
    .relationship_k = 2,
};
// How many rows of the call the model reads, and how many of the call before it are quoted.
inline constexpr std::int64_t VOICE_HISTORY_WINDOW = 8;

// `VoiceBootstrap`: what a call begins with, read on its first turn and stored in the session's
// `metadata.voice_bootstrap`, never to be written again. Later turns read it from there, so the
// head of the prompt stays the same for the whole call and the provider's prefix cache holds.
struct VoiceBootstrap {
  // The user's 基础画像 bullets under the first turn's memory scope. Each turn's recall gate still
  // decides which of them it may use.
  std::vector<std::string> insights;
  // The end of the call before, as a transcript.
  std::optional<std::string> prev_call = std::nullopt;
  // The session of that call.
  std::optional<core::Uuid> prev_session_id = std::nullopt;
  // The effects that linger from the pair's text session.
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTNEXTLINE(readability-redundant-member-init)
  std::vector<core::ActiveEffect> effects = {};
  // Her needs, carried to the first turn. None without a judge.
  std::optional<core::Needs> needs = std::nullopt;
  // How the two began, and their story since.
  std::optional<std::string> story = std::nullopt;
  core::Timestamp created_at;

  bool operator==(const VoiceBootstrap&) const = default;
};

void to_json(core::Json& j, const VoiceBootstrap& value);
void from_json(const core::Json& j, VoiceBootstrap& value);

// `BootstrapPlan`: what a turn does about the snapshot, by the session's metadata alone.
struct BootstrapPlan {
  // It is there: used as it is.
  using Frozen = VoiceBootstrap;
  // It cannot be read: nothing is used, and it is not written again.
  struct Malformed {
    bool operator==(const Malformed&) const = default;
  };
  // There is none: this turn reads one.
  struct Assemble {
    bool operator==(const Assemble&) const = default;
  };
  std::variant<Frozen, Malformed, Assemble> value;

  bool operator==(const BootstrapPlan&) const = default;
};
BootstrapPlan plan_bootstrap(const core::Value& session_metadata);

// `recall_query_chars`: how many letters and digits `content` has, ideographs among them.
std::size_t recall_query_chars(std::string_view content);

// `render_recall_block`: `[user_profile]` and `[shared_memories]` without their duplicates; a
// section with nothing in it is left out, and none is returned when both are.
std::optional<std::string> render_recall_block(handlers::ProfileGroups profile_groups,
                                               std::vector<std::string> relationship_facts);

// `render_bootstrap`: `[关于他]`, `[你们的故事]`, `[上次通话]` and `[身体状态]`, without those that
// have nothing in them; none when all have nothing. `habits` word a craving, which the snapshot's
// time picks, the same one all through the call.
std::optional<std::string> render_bootstrap(const VoiceBootstrap& b, core::RecallGate gate,
                                            const core::Habits& habits);

// `render_prev_call`: a line for each row of the user's or of hers that has text; none without any.
std::optional<std::string>
render_prev_call(std::span<const store::repo::chat::ChatMessageSlim> rows);

// `story_from_arc`: the two on a line each, without the blank ones; none when both are blank.
std::optional<std::string> story_from_arc(std::string_view opening, std::string_view arc);

// `build_voice_prompt`: the system prompt. What changes from turn to turn comes last.
std::string build_voice_prompt(const core::PersonaGenome& genome, std::string_view directive,
                               const std::optional<std::string>& bootstrap,
                               const std::optional<core::Affinity>& affinity,
                               core::AffinityScope affinity_scope,
                               const std::optional<std::string>& recall);

// `VoiceTurn`. The user's utterance is stored already, as the row `user_message_id`.
struct VoiceTurn {
  core::Uuid session_id;
  core::Uuid instance_id;
  core::Uuid user_id;
  core::Uuid user_message_id;
  // The stored utterance, which the recall embeds.
  std::string content;
  core::AffinityScope affinity_scope;
  // On a call's first turn it also decides what the snapshot holds.
  core::MemoryScope memory_scope = core::MemoryScope_default();
  core::Value session_metadata;
  // For tests, on machines where a recall that works may take longer.
  std::chrono::milliseconds recall_budget = VOICE_RECALL_BUDGET;
};

// `run_voice_turn`: sends `body_state` when the call began with one, a `delta` for each piece of
// the reply, and `done`, before which the reply is stored; or `error` when no model said anything.
// A memory that cannot be read never costs the reply.
//
// It ends with its client. A turn cancelled before its reply is complete stores none of it: the
// user's row stands alone, and the same message sent again is answered anew.
//
// Runs on a strand.
boost::asio::awaitable<void> run_voice_turn(AppState state, VoiceTurn turn,
                                            llm::model_config::ResolvedVoice resolved,
                                            FrameSink sink);

} // namespace eros::server::pipeline
