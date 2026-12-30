// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/scene.rs`: the scene director (`[tasks.pde_scene]`), asked beside the judge
// where she is in this turn, and the scene secretary (`[tasks.scene_extraction]`), asked after the
// turn where she is now; and the scene state both keep, her place and her picture's outfit.

#include "app_state.hpp"
#include "prompt/prompt.hpp"

#include "eros/core/json.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/character_insight.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::scene {

// How long each attempt of the secretary gets.
inline constexpr std::chrono::seconds SECRETARY_TIMEOUT{30};

// `[角色]`: her name, gender and age, then the worlds of her card: 「Mia，女，24岁；世界：奇幻」. A
// part the card lacks is left out.
std::string role_line(const core::CompanionPersona& persona);

// The worlds a card's `art_metadata` names, in its order, joined by ` + `; none for a card that
// names no world the engine knows.
std::optional<std::string> world_line(const core::Value& art_metadata);

// `[上次所在]`: 「{place}（{age}前）」.
std::string note_line(const store::repo::scene_state::StoredPlace& place);

// What the director reads. An empty `last_scene`, `transcript` or `latest` is written as `（无）`;
// an empty `current_state`, `just_now` or `action` drops its section.
struct DirectorRequest {
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::string role = {};
  std::string last_scene = {};
  std::string current_state = {};
  std::string just_now = {};
  std::string time = {};
  std::string action = {};
  std::string transcript = {};
  std::string latest = {};
  // NOLINTEND(readability-redundant-member-init)

  // The director's user message: `[label]`, a newline and the body, a blank line between sections.
  [[nodiscard]] std::string payload() const;
  // The sections as sent, each under its member's name, empty for `（无）` or an absent one.
  [[nodiscard]] core::Value audit() const;
};

// What the secretary reads. An empty `last_scene`, `scene`, `user` or `reply` is written as
// `（无）`; an empty `current_state` drops its section.
struct SecretaryRequest {
  // GCC warns of a member left out of a designated initialiser unless it has one of its own.
  // NOLINTBEGIN(readability-redundant-member-init)
  std::string role = {};
  std::string last_scene = {};
  std::string scene = {};
  std::string current_state = {};
  std::string time = {};
  std::string user = {};
  std::string reply = {};
  // NOLINTEND(readability-redundant-member-init)

  [[nodiscard]] std::string payload() const;
  [[nodiscard]] core::Value audit() const;
};

// The director's answer: where she is as the turn begins, and where an accepted action takes her.
struct Direction {
  std::string now;
  std::optional<std::string> after;

  bool operator==(const Direction&) const = default;
};

// The director's answer read from `raw`, each field sanitized; none without a `now`.
std::optional<Direction> parse_direction(std::string_view raw);

// What the director's answer gives the turn.
struct TurnScene {
  enum class When : std::uint8_t {
    // `place` is where she is in this turn: `此刻所在`.
    Here,
    // `place` is where she was as the turn began, on a turn that starts a together event and got
    // no `after`: the reply's `刚才所在`.
    Before,
  };
  When when = When::Here;
  std::string place;

  bool operator==(const TurnScene&) const = default;
};

// The turn's scene and the word for which part of the answer it is: on an accept `after`, or
// nothing (`before`) without one on a turn that `starts` a together event; `now` otherwise.
std::pair<TurnScene, std::string_view>
chosen(const Direction& answer, std::optional<core::ActionResponse> response, bool starts);

// The secretary's answer as its row keeps it: her place, empty for `（无）`, and none for a reply
// that says nothing once cleaned.
std::optional<std::string> secretary_answer(std::string_view raw);

// The turn's inputs to the director that the persona does not give.
struct DirectorAsk {
  std::optional<std::string> current_state;
  std::optional<std::string> just_now;
  prompt::NowContext now;
  std::optional<std::string> action;
  std::string transcript;
  std::string latest;
  // The place the scene state held before the turn, however old.
  std::optional<store::repo::scene_state::StoredPlace> stored_place;
};

// What `direct` concluded: the request as sent, the answer when there was one, the generation of
// the attempt that answered last, and the failed attempts under the task `pde_scene`.
struct Directed {
  DirectorRequest request;
  std::optional<Direction> answer;
  std::optional<std::string> generation_id;
  std::vector<llm::failure::AttemptFailure> failures;
};

// Asks the director where she is in this turn, the whole chain of models within `budget`. Never
// fails. Cancelling the caller cancels the call. Runs on a strand.
boost::asio::awaitable<Directed> direct(AppState state, llm::model_config::ResolvedScene config,
                                        core::CompanionPersona persona, core::Uuid session_id,
                                        DirectorAsk ask,
                                        std::chrono::steady_clock::duration budget);

// Chooses the turn's scene from the director's answer by the judge's verdict, and records the
// director's row in a task of its own on the context of `executor`. What the answer gives the
// turn, none without one, and the failed attempts, for the turn's `final` frame.
std::pair<std::optional<TurnScene>, std::vector<llm::failure::AttemptFailure>>
settle(const boost::asio::any_io_executor& executor, const AppState& state, core::Uuid instance_id,
       core::Uuid session_id, core::Uuid message_id, Directed directed,
       std::optional<core::ActionResponse> response, bool starts);

// Asks the secretary where she is now that the turn is over, one attempt per model, each within
// `SECRETARY_TIMEOUT`, and writes its row. `stored_place` is her place before the turn,
// `turn_scene` the director's, `user` the user's message with its action marker, `reply` hers, a
// picture's caption on a turn that sent only a picture. An answer with a place writes it to the
// scene state in the row's transaction, stamped by `driving_message`. Nothing is written once the
// session is not live. Runs on a strand.
boost::asio::awaitable<void> note(AppState state, llm::model_config::ResolvedScene config,
                                  core::CompanionPersona persona, core::Uuid session_id,
                                  core::Uuid driving_message,
                                  std::optional<store::repo::scene_state::StoredPlace> stored_place,
                                  std::optional<std::string> turn_scene, std::string user,
                                  std::string reply, prompt::NowContext now,
                                  bool romance_compatible);

// What the scene state held before a turn, as of `driving_message`, or of `now` for a message she
// sends on her own. A failed read is warned and reads as nothing stored.
boost::asio::awaitable<store::repo::scene_state::SceneBefore>
before(AppState state, core::Uuid instance_id, std::optional<core::Uuid> driving_message,
       core::Timestamp now);

// Writes the turn's scene to the scene state, stamped by `driving_message`, while `session_id`, the
// instance's own 1:1 session, is live. A write that fails or takes two seconds is warned; one
// refused, the session not live or a later turn's place there, is logged at debug.
boost::asio::awaitable<void> keep_place(AppState state, core::Uuid session_id,
                                        core::Uuid instance_id, core::Uuid driving_message,
                                        std::string scene);

// Writes the outfit of her picture to the scene state, as `keep_place` does the scene; without a
// `driving_message` it is stamped by the clock.
boost::asio::awaitable<void> keep_outfit(AppState state, core::Uuid session_id,
                                         core::Uuid instance_id,
                                         store::repo::scene_state::OutfitWrite outfit,
                                         std::optional<core::Uuid> driving_message);

// `row` without `location` and `current_situation`: what a reply reads while the director is on, so
// that no prompt holds a place the director does not own.
store::repo::character_insight::CharacterInsightsRow
placeless(store::repo::character_insight::CharacterInsightsRow row);

} // namespace eros::server::pipeline::scene
