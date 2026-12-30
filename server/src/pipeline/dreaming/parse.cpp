// SPDX-License-Identifier: MIT
#include "pipeline/dreaming/parse.hpp"

#include "pipeline/signals.hpp"
#include "rust_parse.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/episode.hpp"
#include "eros/store/repo/journal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::dreaming {

namespace {

using core::Value;
using core::json::JsonReader;
using store::repo::episode::ScanRow;
using store::repo::journal::JournalInsert;

constexpr std::array<std::string_view, 5> CATEGORIES = {"fact", "preference", "event", "emotion",
                                                        "relation"};

// `from_value::<MemoryCandidate>`: an object with both texts.
std::optional<MemoryCandidate> memory_from(const Value& item) {
  const Value* const content = core::detail::find_field(item, "content");
  const Value* const category = core::detail::find_field(item, "category");
  if (content == nullptr || !content->is_string() || category == nullptr ||
      !category->is_string()) {
    return std::nullopt;
  }
  MemoryCandidate out{
      .content = content->get<std::string>(),
      .category = category->get<std::string>(),
      .metadata = std::nullopt,
  };
  Value rest = item;
  rest.erase("content");
  rest.erase("category");
  if (!rest.empty()) {
    out.metadata = std::move(rest);
  }
  return out;
}

// `from_value::<JournalCandidate>`: serde reads a struct from an object, or from an array of its
// fields in their order.
std::optional<JournalCandidate> journal_from(const Value& item) {
  constexpr std::array<std::string_view, 6> FIELDS = {"kind",    "realm",  "occurred_at",
                                                      "summary", "source", "due"};
  if (!item.is_object() && (!item.is_array() || item.size() > FIELDS.size())) {
    return std::nullopt;
  }
  const auto field = [&item, &FIELDS](std::size_t index) -> const Value* {
    if (item.is_array()) {
      return index < item.size() ? &item[index] : nullptr;
    }
    return core::detail::find_field(item, FIELDS.at(index));
  };
  bool valid = true;
  const auto required = [&](std::size_t index) {
    const Value* const value = field(index);
    if (value == nullptr || !value->is_string()) {
      valid = false;
      return std::string();
    }
    return value->get<std::string>();
  };
  const auto optional = [&](std::size_t index) -> std::optional<std::string> {
    const Value* const value = field(index);
    if (value == nullptr || value->is_null()) {
      return std::nullopt;
    }
    return required(index);
  };
  JournalCandidate out{
      .kind = required(0),
      .realm = optional(1),
      .occurred_at = required(2),
      .summary = required(3),
      .source = optional(4),
      .due = optional(5),
  };
  return valid ? std::optional(std::move(out)) : std::nullopt;
}

// The items of the array `key` that `read` takes; none for a missing one or any other value.
template <class T>
std::vector<T> items_of(const Value& answer, std::string_view key,
                        std::optional<T> (*read)(const Value&)) {
  std::vector<T> out;
  const Value* const items = core::detail::find_field(answer, key);
  if (items == nullptr || !items->is_array()) {
    return out;
  }
  for (const Value& item : *items) {
    if (auto one = read(item)) {
      out.push_back(std::move(*one));
    }
  }
  return out;
}

// A text trimmed; none for a blank one.
std::optional<std::string> filled(std::string_view text) {
  const std::string_view trimmed = core::trim(text);
  return trimmed.empty() ? std::nullopt : std::optional<std::string>(trimmed);
}

// `episode_text`: a model that wraps the episode in an object with a `summary` is read the same.
std::optional<std::string> episode_text(const Value* episode) {
  if (episode != nullptr && !episode->is_string()) {
    episode = core::detail::find_field(*episode, "summary");
  }
  if (episode == nullptr || !episode->is_string()) {
    return std::nullopt;
  }
  return filled(episode->get_ref<const std::string&>());
}

// The first `n` characters.
std::string_view take_chars(std::string_view text, std::size_t n) {
  std::size_t pos = 0;
  for (std::size_t i = 0; i < n && pos < text.size(); ++i) {
    core::next_char(text, pos);
  }
  return text.substr(0, pos);
}

// The row `source` names as `#n`; none for any other text and a number no row has.
std::optional<core::Uuid> source_row(const std::optional<std::string>& source,
                                     std::span<const ScanRow> rows) {
  if (!source) {
    return std::nullopt;
  }
  std::string_view text = core::trim(*source);
  if (!text.starts_with('#')) {
    return std::nullopt;
  }
  text.remove_prefix(1);
  const auto n = llm::detail::parse_usize(text);
  if (!n || *n == 0 || *n > rows.size()) {
    return std::nullopt;
  }
  return rows[*n - 1].message_id;
}

std::optional<JournalInsert> validated(const JournalCandidate& candidate,
                                       std::span<const ScanRow> rows, const core::tz::Zone& tz,
                                       core::Uuid instance_id) {
  const std::string_view kind = core::trim(candidate.kind);
  if (std::ranges::find(LLM_KINDS, kind) == LLM_KINDS.end()) {
    return std::nullopt;
  }
  const auto occurred_on = parse_date(candidate.occurred_at);
  if (!occurred_on || std::ranges::none_of(rows, [&](const ScanRow& row) {
        return tz.local_date(row.sent_at) == *occurred_on;
      })) {
    return std::nullopt;
  }
  const std::string line = store::repo::episode::one_line(candidate.summary);
  if (line.empty()) {
    return std::nullopt;
  }
  const std::string_view realm =
      candidate.realm && core::trim(*candidate.realm) == "real" ? "real" : "roleplay";
  const auto message_id = source_row(candidate.source, rows);
  const auto due_on = (kind == "promise" || kind == "shared_plan") && candidate.due
                          ? parse_date(*candidate.due)
                          : std::nullopt;
  std::optional<std::string> dedup_key;
  if (kind == "first_intimacy") {
    dedup_key = "first_intimacy:" + std::string(realm);
  } else if (kind == "gift" && message_id) {
    dedup_key = "gift:" + message_id->to_string();
  }
  return JournalInsert{
      .instance_id = instance_id,
      .occurred_on = *occurred_on,
      .kind = std::string(kind),
      .realm = std::string(realm),
      .summary = std::string(take_chars(line, store::repo::journal::JOURNAL_SUMMARY_MAX_CHARS)),
      .source = "llm",
      .message_id = message_id,
      .affinity_event_id = std::nullopt,
      .dedup_key = std::move(dedup_key),
      .due_on = due_on,
      .recurrence = due_on ? "on_due" : "none",
      .embedding = std::nullopt,
  };
}

// The answer before its texts are trimmed.
struct WireArcReply {
  std::optional<std::string> opening;
  std::optional<std::string> arc;
};

WireArcReply read_arc_reply(JsonReader& in) {
  const auto text = [&in]() -> std::optional<std::string> {
    if (in.read_null()) {
      return std::nullopt;
    }
    return in.read_string();
  };
  WireArcReply out;
  if (!in.begin_struct("struct ArcReply")) {
    if (in.next_element()) {
      out.opening = text();
      if (in.next_element()) {
        out.arc = text();
        in.end_array();
      }
    }
    return out;
  }
  bool opening = false;
  bool arc = false;
  while (const auto key = in.next_key()) {
    if (*key == "opening") {
      if (opening) {
        in.duplicate_field("opening");
      }
      opening = true;
      out.opening = text();
    } else if (*key == "arc") {
      if (arc) {
        in.duplicate_field("arc");
      }
      arc = true;
      out.arc = text();
    } else {
      in.skip_value();
    }
  }
  return out;
}

} // namespace

std::optional<ScanOutput> parse_scan_output(std::string_view raw) {
  auto answer = core::json::parse_value(raw);
  if (!answer || !answer->is_object()) {
    const auto block = find_json_block(raw);
    if (!block) {
      return std::nullopt;
    }
    answer = core::json::parse_value(*block);
    if (!answer) {
      return std::nullopt;
    }
  }
  return ScanOutput{
      .memories = items_of<MemoryCandidate>(*answer, "memories", memory_from),
      .episode = episode_text(core::detail::find_field(*answer, "episode")),
      .journal = items_of<JournalCandidate>(*answer, "journal", journal_from),
  };
}

std::string normalise_category(std::string_view raw) {
  std::string category(core::trim(raw));
  std::ranges::transform(category, category.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  });
  return std::ranges::find(CATEGORIES, category) != CATEGORIES.end() ? category : "fact";
}

std::optional<core::NaiveDate> parse_date(std::string_view text) {
  std::string_view rest = core::trim(text);
  // Up to `width` digits after any white space. A value beyond an `i32` is a date for none of the
  // three numbers.
  const auto number = [&rest](std::size_t width) -> std::optional<std::int32_t> {
    std::int64_t value = 0;
    std::size_t digits = 0;
    while (digits < width && digits < rest.size() && rest[digits] >= '0' && rest[digits] <= '9') {
      value = (value * 10) + (rest[digits] - '0');
      if (value > std::numeric_limits<std::int32_t>::max()) {
        return std::nullopt;
      }
      ++digits;
    }
    if (digits == 0) {
      return std::nullopt;
    }
    rest.remove_prefix(digits);
    return static_cast<std::int32_t>(value);
  };
  const auto after_dash = [&rest, &number]() -> std::optional<std::int32_t> {
    if (!rest.starts_with('-')) {
      return std::nullopt;
    }
    rest.remove_prefix(1);
    rest = core::trim_start(rest);
    return number(2);
  };
  const bool negative = rest.starts_with('-');
  const bool sign = negative || rest.starts_with('+');
  if (sign) {
    rest.remove_prefix(1);
  }
  const auto year = number(sign ? std::string_view::npos : 4);
  const auto month = year ? after_dash() : std::nullopt;
  const auto day = month ? after_dash() : std::nullopt;
  if (!day || !rest.empty()) {
    return std::nullopt;
  }
  return core::NaiveDate::from_ymd_opt(negative ? -*year : *year,
                                       static_cast<std::uint32_t>(*month),
                                       static_cast<std::uint32_t>(*day));
}

std::vector<JournalInsert> validate_journal(std::span<const JournalCandidate> candidates,
                                            std::span<const ScanRow> rows, const core::tz::Zone& tz,
                                            core::Uuid instance_id) {
  std::vector<JournalInsert> out;
  for (const JournalCandidate& candidate : candidates) {
    if (auto row = validated(candidate, rows, tz, instance_id)) {
      out.push_back(std::move(*row));
    }
  }
  return out;
}

std::optional<ArcReply> parse_arc_reply(std::string_view raw) {
  const auto reply = parse_llm_json<WireArcReply>(core::trim(raw), read_arc_reply);
  if (!reply || !reply->arc) {
    return std::nullopt;
  }
  auto arc = filled(*reply->arc);
  if (!arc) {
    return std::nullopt;
  }
  return ArcReply{
      .opening = reply->opening ? filled(*reply->opening) : std::nullopt,
      .arc = std::move(*arc),
  };
}

std::string_view to_string(ArcReject reject) {
  switch (reject) {
  case ArcReject::TooLong:
    return "TooLong";
  case ArcReject::Shrunk:
    return "Shrunk";
  case ArcReject::OpeningMissing:
    return "OpeningMissing";
  case ArcReject::OpeningTooLong:
    return "OpeningTooLong";
  }
  std::unreachable();
}

std::optional<ArcReject> arc_guard(std::optional<std::string_view> previous,
                                   std::string_view new_arc,
                                   std::optional<std::string_view> opening, bool first_rewrite) {
  const std::size_t length = core::char_count(new_arc);
  if (length > ARC_MAX_CHARS) {
    return ArcReject::TooLong;
  }
  if (previous) {
    const std::size_t before = core::char_count(*previous);
    if (before > ARC_SHRINK_MIN_PREVIOUS &&
        static_cast<double>(length) < ARC_SHRINK_FLOOR * static_cast<double>(before)) {
      return ArcReject::Shrunk;
    }
  }
  if (first_rewrite) {
    if (!opening || core::trim(*opening).empty()) {
      return ArcReject::OpeningMissing;
    }
    if (core::char_count(*opening) > OPENING_MAX_CHARS) {
      return ArcReject::OpeningTooLong;
    }
  }
  return std::nullopt;
}

} // namespace eros::server::pipeline::dreaming
