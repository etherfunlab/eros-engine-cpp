// SPDX-License-Identifier: MIT
#include "eros/core/group.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"

#include <array>
#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::core {

namespace {

using detail::Fields;
using detail::read_struct;

constexpr auto DIRECTOR_ACTION_WIRE = std::to_array<Wire<DirectorAction>>({
    {DirectorAction::ReplyText, "reply_text"},
    {DirectorAction::ReplyImage, "reply_image"},
    {DirectorAction::ReplyTextImage, "reply_text_image"},
});

// `usize::from_str`: an optional `+`, then ASCII digits only; a value past `usize::MAX` is an
// error.
std::optional<std::size_t> parse_usize(std::string_view text) {
  if (text.starts_with('+')) {
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  std::size_t n = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    const auto digit = static_cast<std::size_t>(c - '0');
    if (n > (std::numeric_limits<std::size_t>::max() - digit) / 10) {
      return std::nullopt;
    }
    n = (n * 10) + digit;
  }
  return n;
}

// `member.trim().strip_prefix('m')?.parse().ok()?` then the range check: the handle `m1`..`mN` of
// a seat, as a zero-based seat.
std::optional<std::size_t> seat_of(std::string_view member, std::size_t seats) {
  std::string_view rest = trim(member);
  if (!rest.starts_with('m')) {
    return std::nullopt;
  }
  rest.remove_prefix(1);
  const auto n = parse_usize(rest);
  if (n && *n >= 1 && *n <= seats) {
    return *n - 1;
  }
  return std::nullopt;
}

// `char::is_control`: the C0 and C1 control characters and DEL.
bool is_control(char32_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

// `text.chars().any(char::is_control)`.
bool has_control(std::string_view text) {
  for (std::size_t at = 0; at < text.size();) {
    if (is_control(next_char(text, at))) {
      return true;
    }
  }
  return false;
}

// serde's derive refuses a field read twice, right after its second key.
void once(json::JsonReader& reader, bool& seen, std::string_view field) {
  if (seen) {
    reader.duplicate_field(field);
  }
  seen = true;
}

// `Option<String>`.
std::optional<std::string> read_optional_string(json::JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return reader.read_string();
}

// `Option<ReplyMode>`.
std::optional<ReplyMode> read_optional_reply_mode(json::JsonReader& reader) {
  if (reader.read_null()) {
    return std::nullopt;
  }
  return read_reply_mode(reader);
}

DirectorAction read_director_action(json::JsonReader& reader) {
  return json::read_unit_enum(reader, DIRECTOR_ACTION_WIRE);
}

// `DirectorEntry`: `{"member", "action", ...}`, or the sequence of its six fields, of which the
// last four are defaulted.
DirectorEntry read_director_entry(json::JsonReader& reader) {
  DirectorEntry entry{.member = {}, .action = DirectorAction::ReplyText};
  if (reader.begin_struct("struct DirectorEntry")) {
    bool member = false;
    bool action = false;
    bool inner_state = false;
    bool reply_mode = false;
    bool clothing = false;
    bool with = false;
    while (const auto key = reader.next_key()) {
      if (*key == "member") {
        once(reader, member, "member");
        entry.member = reader.read_string();
      } else if (*key == "action") {
        once(reader, action, "action");
        entry.action = read_director_action(reader);
      } else if (*key == "inner_state") {
        once(reader, inner_state, "inner_state");
        entry.inner_state = read_optional_string(reader);
      } else if (*key == "reply_mode") {
        once(reader, reply_mode, "reply_mode");
        entry.reply_mode = read_optional_reply_mode(reader);
      } else if (*key == "clothing") {
        once(reader, clothing, "clothing");
        entry.clothing = read_optional_string(reader);
      } else if (*key == "with") {
        once(reader, with, "with");
        entry.with = read_optional_string(reader);
      } else {
        reader.skip_value();
      }
    }
    if (!member) {
      reader.missing_field("member");
    }
    if (!action) {
      reader.missing_field("action");
    }
    return entry;
  }
  constexpr std::string_view EXPECTED = "struct DirectorEntry with 6 elements";
  if (!reader.next_element()) {
    reader.invalid_length(0, EXPECTED);
  }
  entry.member = reader.read_string();
  if (!reader.next_element()) {
    reader.invalid_length(1, EXPECTED);
  }
  entry.action = read_director_action(reader);
  // The defaulted fields: a sequence that ends early leaves the rest at their defaults.
  if (!reader.next_element()) {
    return entry;
  }
  entry.inner_state = read_optional_string(reader);
  if (!reader.next_element()) {
    return entry;
  }
  entry.reply_mode = read_optional_reply_mode(reader);
  if (!reader.next_element()) {
    return entry;
  }
  entry.clothing = read_optional_string(reader);
  if (!reader.next_element()) {
    return entry;
  }
  entry.with = read_optional_string(reader);
  reader.end_array();
  return entry;
}

// `Vec<DirectorEntry>`.
std::vector<DirectorEntry> read_speakers(json::JsonReader& reader) {
  std::vector<DirectorEntry> speakers;
  reader.begin_array("a sequence");
  while (reader.next_element()) {
    speakers.push_back(read_director_entry(reader));
  }
  return speakers;
}

} // namespace

void to_json(Json& j, DirectorAction value) { enum_to_json(j, value, DIRECTOR_ACTION_WIRE); }
void from_json(const Json& j, DirectorAction& value) {
  enum_from_json(j, value, DIRECTOR_ACTION_WIRE);
}

void to_json(Json& j, const DirectorEntry& value) {
  j = Json::object();
  j["member"] = value.member;
  j["action"] = value.action;
  j["inner_state"] = value.inner_state;
  j["reply_mode"] = value.reply_mode;
  j["clothing"] = value.clothing;
  j["with"] = value.with;
}

void from_json(const Json& j, DirectorEntry& value) {
  value = read_struct(j, [](Fields& fields) {
    return DirectorEntry{
        .member = fields.required<std::string>("member"),
        .action = fields.required<DirectorAction>("action"),
        .inner_state = fields.defaulted_option<std::string>("inner_state"),
        .reply_mode = fields.defaulted_option<ReplyMode>("reply_mode"),
        .clothing = fields.defaulted_option<std::string>("clothing"),
        .with = fields.defaulted_option<std::string>("with"),
    };
  });
}

void to_json(Json& j, const DirectorVerdict& value) {
  j = Json::object();
  j["speakers"] = value.speakers;
  j["reason"] = value.reason;
}

void from_json(const Json& j, DirectorVerdict& value) {
  value = read_struct(j, [](Fields& fields) {
    return DirectorVerdict{
        .speakers = fields.required<std::vector<DirectorEntry>>("speakers"),
        .reason = fields.defaulted_option<std::string>("reason"),
    };
  });
}

std::string handle(std::size_t seat) { return "m" + std::to_string(seat + 1); }

DirectorVerdict read_director_verdict(json::JsonReader& reader) {
  DirectorVerdict verdict;
  if (reader.begin_struct("struct DirectorVerdict")) {
    bool speakers = false;
    bool reason = false;
    while (const auto key = reader.next_key()) {
      if (*key == "speakers") {
        once(reader, speakers, "speakers");
        verdict.speakers = read_speakers(reader);
      } else if (*key == "reason") {
        once(reader, reason, "reason");
        verdict.reason = read_optional_string(reader);
      } else {
        reader.skip_value();
      }
    }
    if (!speakers) {
      reader.missing_field("speakers");
    }
    return verdict;
  }
  if (!reader.next_element()) {
    reader.invalid_length(0, "struct DirectorVerdict with 2 elements");
  }
  verdict.speakers = read_speakers(reader);
  if (reader.next_element()) {
    verdict.reason = read_optional_string(reader);
    reader.end_array();
  }
  return verdict;
}

std::optional<DirectorVerdict> parse_verdict(std::string_view text) {
  std::string_view t = trim(text);
  if (t.starts_with("```json")) {
    t.remove_prefix(7);
  } else if (t.starts_with("```")) {
    t.remove_prefix(3);
  }
  if (t.ends_with("```")) {
    t.remove_suffix(3);
  }
  t = trim(t);
  auto verdict = json::from_str(t, read_director_verdict);
  if (!verdict) {
    return std::nullopt;
  }
  return std::move(*verdict);
}

std::vector<Cue> normalize(const DirectorVerdict& v, std::size_t seats, bool image_available) {
  std::vector<bool> seen(seats, false);
  std::vector<Cue> out;
  for (const DirectorEntry& e : v.speakers) {
    const auto seat = seat_of(e.member, seats);
    if (!seat) {
      continue;
    }
    const bool repeated = seen[*seat];
    seen[*seat] = true;
    if (repeated) {
      continue;
    }
    ActionType action = ActionType::ReplyText;
    if (image_available && e.action == DirectorAction::ReplyImage) {
      action = ActionType::ReplyImage;
    } else if (image_available && e.action == DirectorAction::ReplyTextImage) {
      action = ActionType::ReplyTextImage;
    }
    std::optional<std::size_t> with;
    if (e.with) {
      with = seat_of(*e.with, seats);
      if (with && (*with == *seat || action == ActionType::ReplyText)) {
        with = std::nullopt;
      }
    }
    out.push_back(Cue{
        .seat = *seat,
        .action = action,
        .inner_state = e.inner_state,
        .reply_mode = e.reply_mode,
        .clothing = e.clothing,
        .with = with,
    });
  }
  return out;
}

std::vector<Cue> fallback_cues(std::size_t seats) {
  std::vector<Cue> out;
  out.reserve(seats);
  for (std::size_t seat = 0; seat < seats; ++seat) {
    out.push_back(Cue{
        .seat = seat,
        .action = ActionType::ReplyText,
        .inner_state = std::nullopt,
        .reply_mode = std::nullopt,
        .clothing = std::nullopt,
        .with = std::nullopt,
    });
  }
  return out;
}

std::pair<std::string_view, std::string> render_line(LineSpeaker speaker, std::string_view text) {
  if (std::holds_alternative<LineSpeaker::User>(speaker.value)) {
    return {"user", "用户：" + std::string{text}};
  }
  if (std::holds_alternative<LineSpeaker::Me>(speaker.value)) {
    return {"assistant", std::string{text}};
  }
  const std::string_view name = std::get<LineSpeaker::Other>(speaker.value)._0;
  return {"user", std::string{name} + "：" + std::string{text}};
}

std::optional<std::string> normalize_title(std::string_view raw) {
  const std::string_view t = trim(raw);
  if (t.empty() || char_count(t) > GROUP_TITLE_MAX_CHARS || has_control(t)) {
    return std::nullopt;
  }
  return std::string{t};
}

} // namespace eros::core
