// SPDX-License-Identifier: MIT
#include "routes/views.hpp"

#include "dto.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/events.hpp"
#include "eros/core/relationship.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::routes {

namespace {

namespace activity = store::repo::activity;
namespace affinity = store::repo::affinity;
using core::json::JsonReader;
using core::json::StructWriter;

constexpr std::array<std::string_view, 9> OCCASION_NAMES{
    "holiday",  "birthday", "first_meet",  "returning", "just_opened",
    "check_in", "event",    "life_choice", "cold_war",
};

std::optional<std::string> instant(const std::optional<core::Timestamp>& at) {
  return at ? std::optional(core::format_rfc3339(*at)) : std::nullopt;
}

std::string_view name_of(core::EventCategory category) {
  switch (category) {
  case core::EventCategory::Short:
    return "short";
  case core::EventCategory::Mid:
    return "mid";
  case core::EventCategory::Body:
    return "body";
  case core::EventCategory::Trip:
    return "trip";
  }
  std::unreachable();
}

void write_transition(StructWriter& w, const core::LabelTransition& transition) {
  w.begin_object()
      .field("from")
      .value(transition.from)
      .field("to")
      .value(transition.to)
      .end_object();
}

} // namespace

std::string to_rfc3339(core::Timestamp at) {
  std::string text = core::format_rfc3339(at);
  text.replace(text.size() - 1, 1, "+00:00");
  return text;
}

void write(StructWriter& w, const core::AffinityDeltas& deltas) {
  w.begin_object()
      .field("warmth")
      .value(deltas.warmth)
      .field("trust")
      .value(deltas.trust)
      .field("intrigue")
      .value(deltas.intrigue)
      .field("intimacy")
      .value(deltas.intimacy)
      .field("patience")
      .value(deltas.patience)
      .field("tension")
      .value(deltas.tension)
      .end_object();
}

void write(StructWriter& w, const affinity::LineDeltas& deltas) {
  w.begin_object()
      .field("bond")
      .value(deltas.bond)
      .field("chemistry")
      .value(deltas.chemistry)
      .end_object();
}

void write(StructWriter& w, const core::TurnLabelChanges& changes) {
  w.begin_object();
  if (changes.bond) {
    write_transition(w.field("bond"), *changes.bond);
  }
  if (changes.chemistry) {
    write_transition(w.field("chemistry"), *changes.chemistry);
  }
  w.end_object();
}

void write_affinity_snapshot(StructWriter& w, const core::Affinity& a) {
  const auto relation =
      core::relation_name(a.relationship.status, a.bond_tier_signed(), a.chem_tier_signed());
  w.begin_object()
      .field("warmth")
      .value(a.warmth)
      .field("trust")
      .value(a.trust)
      .field("intrigue")
      .value(a.intrigue)
      .field("intimacy")
      .value(a.intimacy)
      .field("patience")
      .value(a.patience)
      .field("tension")
      .value(a.tension)
      .field("ghost_streak")
      .value(a.ghost_streak)
      .field("total_ghosts")
      .value(a.total_ghosts)
      .field("updated_at")
      .value(to_rfc3339(a.updated_at))
      .field("bond")
      .value(a.bond_score())
      .field("chemistry")
      .value(a.chemistry_score())
      .field("bond_tier")
      .value(a.bond_tier_signed())
      .field("chem_tier")
      .value(a.chem_tier_signed())
      .field("bond_label")
      .value(as_key(a.bond_label()))
      .field("chemistry_label")
      .value(as_key(a.chemistry_label()))
      .field("relationship_status")
      .value(as_str(a.relationship.status))
      .field("cold_war")
      .value(a.relationship.cold_war())
      .field("composed_relation");
  if (relation) {
    w.value(relation->key);
  } else {
    w.value(nullptr);
  }
  w.end_object();
}

ActivityView ActivityView::from_record(const activity::ActivityRecord& record, core::Timestamp now,
                                       const std::optional<affinity::EventDeltas>& deltas) {
  ActivityView view{
      .id = record.id,
      .sub_session_id = record.sub_session_id,
      .duration = record.duration,
      .place = record.place,
      .content = record.content,
      .status = record.status_at(now),
      .started_at = record.started_at,
      .ends_at = record.ends_at,
      .effective_deltas_computed = std::nullopt,
      .label_changes = std::nullopt,
  };
  if (deltas) {
    view.effective_deltas_computed = deltas->lines;
    view.label_changes = deltas->label_changes;
  }
  return view;
}

void write(StructWriter& w, const ActivityView& view) {
  w.begin_object()
      .field("id")
      .value(view.id.to_string())
      .field("sub_session_id")
      .value(view.sub_session_id.to_string())
      .field("duration")
      .value(view.duration)
      .field("place")
      .value(view.place)
      .field("content")
      .value(view.content)
      .field("status")
      .value(activity::as_str(view.status))
      .field("started_at")
      .value(instant(view.started_at))
      .field("ends_at")
      .value(instant(view.ends_at));
  if (view.effective_deltas_computed) {
    write(w.field("effective_deltas_computed"), *view.effective_deltas_computed);
  }
  if (view.label_changes) {
    write(w.field("label_changes"), *view.label_changes);
  }
  w.end_object();
}

EventView EventView::of(const store::repo::events::EventRecord& event,
                        const core::PersonaTraits& traits) {
  return EventView{
      .kind = event.kind,
      .category = core::category(event.kind),
      .offline = core::is_offline(event.kind, traits),
      .started_at = event.started_at,
      .ends_at = event.ends_at,
      .message_id = event.message_id,
      .text = event.text,
  };
}

EventView EventView::from_cycle(const store::repo::events::CycleEvent& event) {
  return EventView{
      .kind = event.kind,
      .category = core::category(event.kind),
      .offline = false,
      .started_at = event.started_at,
      .ends_at = event.ends_at,
      .message_id = event.message_id,
      .text = std::nullopt,
  };
}

void write(StructWriter& w, const EventView& view) {
  w.begin_object()
      .field("kind")
      .value(core::as_str(view.kind))
      .field("category")
      .value(name_of(view.category))
      .field("offline")
      .value(view.offline)
      .field("started_at")
      .value(core::format_rfc3339(view.started_at))
      .field("ends_at")
      .value(core::format_rfc3339(view.ends_at))
      .field("message_id")
      .value(view.message_id ? std::optional(view.message_id->to_string()) : std::nullopt)
      .field("text")
      .value(view.text)
      .end_object();
}

std::string_view as_str(GreetingOccasion self) {
  return OCCASION_NAMES.at(static_cast<std::size_t>(self));
}

std::optional<GreetingOccasion> GreetingOccasion_from_name(std::string_view name) {
  const auto* const found = std::ranges::find(OCCASION_NAMES, name);
  if (found == OCCASION_NAMES.end()) {
    return std::nullopt;
  }
  return static_cast<GreetingOccasion>(found - OCCASION_NAMES.begin());
}

GreetingDto GreetingDto::from_message(const store::repo::chat::ChatMessage& message) {
  GreetingDto out{
      .message_id = message.id,
      .content = message.content,
      .sent_at = message.sent_at,
  };
  if (message.metadata && message.metadata->is_object()) {
    const auto name = message.metadata->find("proactive");
    if (name != message.metadata->end() && name->is_string()) {
      out.occasion = GreetingOccasion_from_name(name->get_ref<const std::string&>())
                         .value_or(GreetingOccasion::Holiday);
    }
  }
  return out;
}

void write(StructWriter& w, const GreetingDto& greeting) {
  w.begin_object()
      .field("message_id")
      .value(greeting.message_id.to_string())
      .field("content")
      .value(greeting.content)
      .field("sent_at")
      .value(core::format_rfc3339(greeting.sent_at))
      .field("occasion")
      .value(as_str(greeting.occasion))
      .end_object();
}

ImageCompanion read_image_companion(JsonReader& reader) {
  static constexpr std::array<std::string_view, 2> kFields{"member_session_id", "instance_id"};
  static constexpr std::array kDefaults{false, false};
  std::optional<core::Uuid> member_session_id;
  std::optional<core::Uuid> instance_id;
  dto::read_struct(reader, "struct ImageCompanion", kFields, kDefaults, false, [&](std::size_t i) {
    (i == 0 ? member_session_id : instance_id) = core::json::read_uuid(reader);
  });
  if (!member_session_id) {
    reader.missing_field("member_session_id");
  }
  if (!instance_id) {
    reader.missing_field("instance_id");
  }
  return ImageCompanion{.member_session_id = *member_session_id, .instance_id = *instance_id};
}

void write(StructWriter& w, const ImageCompanion& companion) {
  w.begin_object()
      .field("member_session_id")
      .value(companion.member_session_id.to_string())
      .field("instance_id")
      .value(companion.instance_id.to_string())
      .end_object();
}

} // namespace eros::server::routes
