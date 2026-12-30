// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/dto.rs` and the small views other response bodies and frames share. Each is
// written by a `write` that adds one value to an open `StructWriter`, its fields in upstream's
// order. (`server/src/dto.hpp` is the request readers' and holds none of this.)

#include "eros/core/affinity_fwd.hpp"
#include "eros/core/events.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/events.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::routes {

// chrono's `to_rfc3339`: `format_rfc3339` with the UTC offset as `+00:00`.
std::string to_rfc3339(core::Timestamp at);

// `AffinityDeltasDto`.
void write(core::json::StructWriter& w, const core::AffinityDeltas& deltas);
// `BondChemistryDeltas`.
void write(core::json::StructWriter& w, const store::repo::affinity::LineDeltas& deltas);
// `TurnLabelChangesDto`: a line that did not move is omitted.
void write(core::json::StructWriter& w, const core::TurnLabelChanges& changes);

// `AffinitySnapshot::from(affinity)`: only for an affinity that has had `apply_time_decay` and
// `refresh_endpoints` applied, as the stored `warmth` and `patience` are a write-time cache.
void write_affinity_snapshot(core::json::StructWriter& w, const core::Affinity& affinity);

// `ActivityView`: a date, its sub-session and its span, `null` once its event row is gone.
struct ActivityView {
  core::Uuid id;
  core::Uuid sub_session_id;
  std::string duration;
  std::string place;
  std::string content;
  // As of the response.
  store::repo::activity::ActivityStatus status = store::repo::activity::ActivityStatus::Ongoing;
  std::optional<core::Timestamp> started_at;
  std::optional<core::Timestamp> ends_at;
  // What the date's settlement event committed. Each omitted when none.
  std::optional<store::repo::affinity::LineDeltas> effective_deltas_computed;
  std::optional<core::TurnLabelChanges> label_changes;

  // `from_record(record, now).with_deltas(deltas)`.
  static ActivityView
  from_record(const store::repo::activity::ActivityRecord& record, core::Timestamp now,
              const std::optional<store::repo::affinity::EventDeltas>& deltas = std::nullopt);

  bool operator==(const ActivityView&) const = default;
};

void write(core::json::StructWriter& w, const ActivityView& view);

// `GreetingOccasion`: why the persona spoke first.
enum class GreetingOccasion : std::uint8_t {
  Holiday,
  Birthday,
  FirstMeet,
  Returning,
  JustOpened,
  CheckIn,
  Event,
  LifeChoice,
  ColdWar,
};

// The wire name.
std::string_view as_str(GreetingOccasion self);

// `from_name`: the occasion a row's `metadata.proactive` names; none for an unknown name.
std::optional<GreetingOccasion> GreetingOccasion_from_name(std::string_view name);

// `GreetingDto`: a message she sent on her own, as the JSON answers that start one hold it.
struct GreetingDto {
  core::Uuid message_id;
  std::string content;
  core::Timestamp sent_at;
  GreetingOccasion occasion = GreetingOccasion::Holiday;

  // Of a stored row. A holiday when its metadata does not name a known occasion.
  static GreetingDto from_message(const store::repo::chat::ChatMessage& message);

  bool operator==(const GreetingDto&) const = default;
};

void write(core::json::StructWriter& w, const GreetingDto& greeting);

// `EventView`: an event of hers, and the message that told it, none for one that is not told. On a
// together kind an action of the user's placed, `message_id` is the user's message that asked, and
// `text` the words of a kind that has some.
struct EventView {
  core::EventKind kind{};
  // Whether it keeps her offline while it lasts.
  bool offline = false;
  core::Timestamp started_at;
  core::Timestamp ends_at;
  std::optional<core::Uuid> message_id;
  std::optional<std::string> text;

  // `new`: as the persona of `traits` lives it.
  static EventView of(const store::repo::events::EventRecord& event,
                      const core::PersonaTraits& traits);
  // `from_cycle`: her period or a late-period scare under way.
  static EventView from_cycle(const store::repo::events::CycleEvent& event);

  bool operator==(const EventView&) const = default;
};

// With the kind's category after `kind`.
void write(core::json::StructWriter& w, const EventView& view);

// `ImageCompanion`: the second person in a group picture.
struct ImageCompanion {
  core::Uuid member_session_id;
  core::Uuid instance_id;

  bool operator==(const ImageCompanion&) const = default;
};

ImageCompanion read_image_companion(core::json::JsonReader& reader);
void write(core::json::StructWriter& w, const ImageCompanion& companion);

} // namespace eros::server::routes
