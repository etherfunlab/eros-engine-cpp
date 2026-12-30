// SPDX-License-Identifier: MIT
#pragma once

// Group chat, the pure half: what the director may return, how its answer becomes an ordered list
// of cues, and how a group transcript line reads to one speaker. See
// docs/superpowers/specs/2026-10-12-group-chat-design.md.

#include "eros/core/json.hpp"
#include "eros/core/types_fwd.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::core {

namespace json {
class JsonReader;
} // namespace json

// Personas per group, not counting the user.
inline constexpr std::size_t MAX_GROUP_MEMBERS = 7;
// Longest group title, in chars, after trimming.
inline constexpr std::size_t GROUP_TITLE_MAX_CHARS = 64;
// Name for a line whose speaker session no longer exists.
inline constexpr std::string_view UNKNOWN_SPEAKER = "某位群友";

enum class DirectorAction : std::uint8_t { ReplyText, ReplyImage, ReplyTextImage };

void to_json(Json& j, DirectorAction value);
void from_json(const Json& j, DirectorAction& value);

struct DirectorEntry {
  std::string member;
  DirectorAction action;
  std::optional<std::string> inner_state = std::nullopt;
  std::optional<ReplyMode> reply_mode = std::nullopt;
  std::optional<std::string> clothing = std::nullopt;
  // The handle of the member in the picture with this speaker (spec
  // 2026-10-26-group-two-person-image-design.md §2); nullopt when alone.
  std::optional<std::string> with = std::nullopt;

  bool operator==(const DirectorEntry&) const = default;
};

void to_json(Json& j, const DirectorEntry& value);
void from_json(const Json& j, DirectorEntry& value);

struct DirectorVerdict {
  std::vector<DirectorEntry> speakers;
  std::optional<std::string> reason = std::nullopt;

  bool operator==(const DirectorVerdict&) const = default;
};

void to_json(Json& j, const DirectorVerdict& value);
void from_json(const Json& j, DirectorVerdict& value);

// One speaker's turn: which seat, what it does, and the director's prose for it (unsanitised: the
// server sanitises before it reaches a prompt).
struct Cue {
  std::size_t seat;
  ActionType action;
  std::optional<std::string> inner_state;
  std::optional<ReplyMode> reply_mode;
  std::optional<std::string> clothing;
  // The seat in the picture with this one: another seated member, on an action that carries a
  // picture; nullopt otherwise.
  std::optional<std::size_t> with;

  bool operator==(const Cue&) const = default;
};

// Who said a transcript line, from the point of view of the speaker the prompt is for.
struct LineSpeaker {
  struct User {
    bool operator==(const User&) const = default;
  };
  struct Me {
    bool operator==(const Me&) const = default;
  };
  struct Other {
    std::string_view _0;

    bool operator==(const Other&) const = default;
  };

  std::variant<User, Me, Other> value;

  bool operator==(const LineSpeaker&) const = default;
};

// The director's name for a seat: `m1`...`m7`.
std::string handle(std::size_t seat);

// `DirectorVerdict` as serde's derived `Deserialize` reads it from JSON text.
DirectorVerdict read_director_verdict(json::JsonReader& reader);

// Parse the director's content. Tolerates a ```json fence; anything else that is not the JSON
// object is nullopt.
std::optional<DirectorVerdict> parse_verdict(std::string_view text);

// Turn a verdict into cues: unknown or unseated handles are dropped, a repeated handle keeps its
// first entry, and an image action on a turn without image availability degrades to text (an action
// only goes down). An empty result is the caller's cue to fall back.
std::vector<Cue> normalize(const DirectorVerdict& v, std::size_t seats, bool image_available);

// No director, or one that gave nothing usable: every seat answers with text, in join order.
std::vector<Cue> fallback_cues(std::size_t seats);

// One transcript line as the speaker's model sees it: its own lines stay `assistant`; everyone
// else's become `user` with a name prefix.
std::pair<std::string_view, std::string> render_line(LineSpeaker speaker, std::string_view text);

// A caller-supplied group title, trimmed (Unicode whitespace, so a title of full-width spaces is
// blank), or nullopt when blank, too long, or carrying a control character.
std::optional<std::string> normalize_title(std::string_view raw);

} // namespace eros::core
