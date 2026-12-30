// SPDX-License-Identifier: MIT
#include "routes/receipts.hpp"

#include "dto.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/group.hpp"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
using core::json::JsonReader;
using core::json::StructWriter;

constexpr std::array<std::string_view, 2> ACTION_RESPONSE_NAMES{"accept", "refuse"};

std::optional<core::ActionResponse> read_response(JsonReader& reader) {
  return dto::optional(reader, [](JsonReader& r) {
    return static_cast<core::ActionResponse>(r.read_unit_variant(ACTION_RESPONSE_NAMES));
  });
}

// `v.as_str()`.
const std::string* text_of(const core::Value& value) {
  return value.is_string() ? &value.get_ref<const std::string&>() : nullptr;
}

std::string b64(std::string_view text) {
  return core::base64::encode(text, core::base64::STANDARD);
}

// What `receipts` holds for `id`, moved out.
template <class T> std::optional<T> taken(std::map<core::Uuid, T>& receipts, const core::Uuid& id) {
  auto node = receipts.extract(id);
  return node ? std::optional<T>(std::move(node.mapped())) : std::nullopt;
}

} // namespace

std::optional<UserActionView> UserActionView::from_metadata_action(core::Value raw) {
  if (!raw.is_object()) {
    return std::nullopt;
  }
  const auto type_is = [&raw](std::string_view name) {
    const auto type = raw.find("type");
    const std::string* text = type == raw.end() ? nullptr : text_of(*type);
    return text != nullptr && *text == name;
  };
  if (type_is("ask_for_dance")) {
    raw["type"] = "dance_together";
  }
  if (type_is("sex_together")) {
    if (const auto name = raw.find("name"); name != raw.end()) {
      const std::string* text = text_of(*name);
      std::string encoded = b64(text == nullptr ? std::string_view{} : std::string_view{*text});
      raw.erase("name");
      raw["name_base64"] = std::move(encoded);
    }
    const auto remain = raw.find("remain_clothing");
    if (remain != raw.end() && remain->is_object()) {
      for (const char* const side : {"active", "passive"}) {
        const auto slot = remain->find(side);
        if (slot == remain->end() || !slot->is_object()) {
          continue;
        }
        const auto custom = slot->find("custom");
        const std::string* text = custom == slot->end() ? nullptr : text_of(*custom);
        if (text != nullptr) {
          core::Value encoded = core::Value::object();
          encoded["custom_base64"] = b64(*text);
          *slot = std::move(encoded);
        }
      }
    }
  }
  auto action = core::json::read_content(core::json::value_text(raw), read_user_action);
  if (!action) {
    return std::nullopt;
  }
  UserActionView view{.action = std::move(*action), .response = std::nullopt};
  if (const auto response = raw.find("response"); response != raw.end()) {
    const auto read = core::json::read_content(core::json::value_text(*response), read_response);
    if (!read) {
      return std::nullopt;
    }
    view.response = *read;
  }
  return view;
}

void write(StructWriter& w, const UserActionView& view) {
  w.begin_object();
  for (const auto& [key, value] : wire_fields(view.action)) {
    w.field(key).value(value);
  }
  if (view.response) {
    w.field("response").value(core::as_str(*view.response));
  }
  w.end_object();
}

std::optional<ReactionView> reaction_view(std::optional<std::string> emoji,
                                          std::optional<core::Timestamp> at) {
  if (!emoji || !at) {
    return std::nullopt;
  }
  return ReactionView{.emoji = std::move(*emoji), .reacted_at = *at};
}

void write(StructWriter& w, const ReactionView& view) {
  w.begin_object()
      .field("emoji")
      .value(view.emoji)
      .field("reacted_at")
      .value(core::format_rfc3339(view.reacted_at))
      .end_object();
}

void write(StructWriter& w, const GroupReactionView& view) {
  w.begin_object();
  if (view.member_session_id) {
    w.field("member_session_id").value(view.member_session_id->to_string());
  }
  w.field("emoji")
      .value(view.emoji)
      .field("reacted_at")
      .value(core::format_rfc3339(view.reacted_at))
      .end_object();
}

asio::awaitable<std::expected<std::map<core::Uuid, std::vector<GroupReactionView>>, store::Error>>
group_reactions_for(store::Pool pool, std::vector<core::Uuid> ids) {
  auto rows = co_await store::repo::group::reactions_for(std::move(pool), std::move(ids));
  if (!rows) {
    co_return std::unexpected(std::move(rows.error()));
  }
  std::map<core::Uuid, std::vector<GroupReactionView>> by_message;
  for (auto& row : *rows) {
    by_message[row.message_id].push_back(GroupReactionView{
        .member_session_id = row.member_session_id,
        .emoji = std::move(row.emoji),
        .reacted_at = row.reacted_at,
    });
  }
  co_return by_message;
}

LifeChoiceReceiptDto
LifeChoiceReceiptDto::at(const store::repo::life_choices::LifeChoiceRecord& choice,
                         core::Timestamp now) {
  return LifeChoiceReceiptDto{
      .id = choice.id,
      .kind = choice.kind,
      .status = std::string{choice.status_at(now)},
      .resolved_at = choice.resolved_at,
  };
}

void write(StructWriter& w, const LifeChoiceReceiptDto& receipt) {
  w.begin_object()
      .field("id")
      .value(receipt.id.to_string())
      .field("kind")
      .value(receipt.kind)
      .field("status")
      .value(receipt.status)
      .field("resolved_at");
  if (receipt.resolved_at) {
    w.value(core::format_rfc3339(*receipt.resolved_at));
  } else {
    w.value(nullptr);
  }
  w.end_object();
}

asio::awaitable<std::expected<std::map<core::Uuid, LifeChoiceReceiptDto>, store::Error>>
life_choice_receipts_for(store::Pool pool, std::vector<core::Uuid> message_ids,
                         core::Timestamp now) {
  auto choices =
      co_await store::repo::life_choices::by_message_ids(std::move(pool), std::move(message_ids));
  if (!choices) {
    co_return std::unexpected(std::move(choices.error()));
  }
  std::map<core::Uuid, LifeChoiceReceiptDto> receipts;
  for (const auto& choice : *choices) {
    if (choice.message_id) {
      receipts.insert_or_assign(*choice.message_id, LifeChoiceReceiptDto::at(choice, now));
    }
  }
  co_return receipts;
}

asio::awaitable<std::expected<std::map<core::Uuid, ActivityView>, store::Error>>
activity_receipts_for(store::Pool pool, std::vector<core::Uuid> message_ids, core::Timestamp now) {
  auto dates =
      // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
      // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
      co_await store::repo::activity::by_message_ids(std::move(pool), std::move(message_ids));
  if (!dates) {
    co_return std::unexpected(std::move(dates.error()));
  }
  std::map<core::Uuid, ActivityView> receipts;
  for (const auto& [date, deltas] : *dates) {
    if (date.message_id) {
      receipts.insert_or_assign(*date.message_id, ActivityView::from_record(date, now, deltas));
    }
  }
  co_return receipts;
}

asio::awaitable<std::expected<PageReceipts, AppError>>
page_receipts(store::Pool pool, std::vector<core::Uuid> ids, bool group) {
  const core::Timestamp now = core::utc_now();
  auto life_choices = co_await life_choice_receipts_for(pool, ids, now);
  if (!life_choices) {
    co_return std::unexpected(AppError::sqlx(life_choices.error()));
  }
  auto dates = co_await activity_receipts_for(pool, ids, now);
  if (!dates) {
    co_return std::unexpected(AppError::sqlx(dates.error()));
  }
  PageReceipts receipts{
      .life_choices = std::move(*life_choices),
      .dates = std::move(*dates),
      .reactions = {},
  };
  if (group) {
    auto reactions = co_await group_reactions_for(std::move(pool), std::move(ids));
    if (!reactions) {
      co_return std::unexpected(AppError::sqlx(reactions.error()));
    }
    receipts.reactions = std::move(*reactions);
  }
  co_return receipts;
}

void HistoryMarks::take(PageReceipts& receipts, const core::Uuid& id) {
  life_choice = taken(receipts.life_choices, id);
  activity = taken(receipts.dates, id);
  reactions = taken(receipts.reactions, id);
}

void write_fields(StructWriter& w, const HistoryMarks& marks) {
  if (marks.image) {
    w.field("image").value(true);
  }
  if (marks.reply_to_message_id) {
    w.field("reply_to_message_id").value(marks.reply_to_message_id->to_string());
  }
  if (marks.user_message_id) {
    w.field("user_message_id").value(marks.user_message_id->to_string());
  }
  if (marks.action) {
    write(w.field("action"), *marks.action);
  }
  if (marks.reaction) {
    write(w.field("reaction"), *marks.reaction);
  }
  if (marks.reactions) {
    w.field("reactions").begin_array();
    for (const GroupReactionView& reaction : *marks.reactions) {
      write(w, reaction);
    }
    w.end_array();
  }
  if (marks.occasion) {
    w.field("occasion").value(as_str(*marks.occasion));
  }
  if (marks.life_choice) {
    write(w.field("life_choice"), *marks.life_choice);
  }
  if (marks.activity) {
    write(w.field("activity"), *marks.activity);
  }
  if (marks.speaker_session_id) {
    w.field("speaker_session_id").value(marks.speaker_session_id->to_string());
  }
}

} // namespace eros::server::routes
