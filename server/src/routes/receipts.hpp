// SPDX-License-Identifier: MIT
#pragma once

// What the history routes show on a message beside its text: upstream's `UserActionView`
// (`companion_stream.rs`), `ReactionView` and `GroupReactionView` (`reaction.rs`),
// `LifeChoiceReceiptDto` and the two `receipts_for` (`life_choices.rs`, `pipeline/activity.rs`),
// and the fields the two routes' entries have in common.

#include "error.hpp"
#include "routes/companion_stream.hpp"
#include "routes/views.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace eros::server::routes {

// `UserActionView`: a user row's action, and her response once the turn has taken effect.
struct UserActionView {
  UserActionDto action;
  std::optional<core::ActionResponse> response;

  // `from_metadata_action`: a stored `metadata.action`; none when it does not parse. The act and
  // the custom clothing of a `sex_together` are stored as text and shown as base64; a stored
  // `ask_for_dance` is shown as `dance_together`.
  static std::optional<UserActionView> from_metadata_action(core::Value raw);

  bool operator==(const UserActionView&) const = default;
};

void write(core::json::StructWriter& w, const UserActionView& view);

// `ReactionView`: the user's reaction on an assistant row, hers on a user row.
struct ReactionView {
  std::string emoji;
  core::Timestamp reacted_at;

  bool operator==(const ReactionView&) const = default;
};

// `reaction_view`: none unless both columns are set.
std::optional<ReactionView> reaction_view(std::optional<std::string> emoji,
                                          std::optional<core::Timestamp> at);

void write(core::json::StructWriter& w, const ReactionView& view);

// `GroupReactionView`: one group member's reaction on a user row. `member_session_id` is omitted
// once that session is gone.
struct GroupReactionView {
  std::optional<core::Uuid> member_session_id;
  std::string emoji;
  core::Timestamp reacted_at;

  bool operator==(const GroupReactionView&) const = default;
};

void write(core::json::StructWriter& w, const GroupReactionView& view);

// `group_reactions_for`: the reactions on these group messages, each message's oldest first. A
// message without one is not in the map.
boost::asio::awaitable<
    std::expected<std::map<core::Uuid, std::vector<GroupReactionView>>, store::Error>>
group_reactions_for(store::Pool pool, std::vector<core::Uuid> ids);

// `LifeChoiceReceiptDto`: the choice an ask row put to the user, and how it stands.
struct LifeChoiceReceiptDto {
  core::Uuid id;
  std::string kind;
  // `expired` for a `pending` choice past its 24 hours.
  std::string status;
  std::optional<core::Timestamp> resolved_at;

  static LifeChoiceReceiptDto at(const store::repo::life_choices::LifeChoiceRecord& choice,
                                 core::Timestamp now);

  bool operator==(const LifeChoiceReceiptDto&) const = default;
};

void write(core::json::StructWriter& w, const LifeChoiceReceiptDto& receipt);

// `life_choices::receipts_for`: the choice each of these messages asked, by message.
boost::asio::awaitable<std::expected<std::map<core::Uuid, LifeChoiceReceiptDto>, store::Error>>
life_choice_receipts_for(store::Pool pool, std::vector<core::Uuid> message_ids,
                         core::Timestamp now);

// `activity::receipts_for`: the date each of these invitations opened, by invitation, with what
// its settlement committed.
boost::asio::awaitable<std::expected<std::map<core::Uuid, ActivityView>, store::Error>>
activity_receipts_for(store::Pool pool, std::vector<core::Uuid> message_ids, core::Timestamp now);

// What other tables hold about the rows of one history page.
struct PageReceipts {
  std::map<core::Uuid, LifeChoiceReceiptDto> life_choices;
  std::map<core::Uuid, ActivityView> dates;
  std::map<core::Uuid, std::vector<GroupReactionView>> reactions;
};

// The receipts of the rows `ids` as of now; the group reactions only for a `group` session.
boost::asio::awaitable<std::expected<PageReceipts, AppError>>
page_receipts(store::Pool pool, std::vector<core::Uuid> ids, bool group);

// The fields `ChatHistoryEntry` and `BffHistoryEntry` both end with. Each is omitted when absent.
struct HistoryMarks {
  bool image = false;
  std::optional<core::Uuid> reply_to_message_id;
  std::optional<core::Uuid> user_message_id;
  std::optional<UserActionView> action;
  std::optional<ReactionView> reaction;
  std::optional<std::vector<GroupReactionView>> reactions;
  std::optional<GreetingOccasion> occasion;
  std::optional<LifeChoiceReceiptDto> life_choice;
  std::optional<ActivityView> activity;
  std::optional<core::Uuid> speaker_session_id;

  // Moves what `receipts` holds for the message `id` in.
  void take(PageReceipts& receipts, const core::Uuid& id);

  bool operator==(const HistoryMarks&) const = default;
};

// Writes the fields into the open object of an entry.
void write_fields(core::json::StructWriter& w, const HistoryMarks& marks);

} // namespace eros::server::routes
