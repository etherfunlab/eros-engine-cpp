// SPDX-License-Identifier: MIT
#pragma once

// Upstream's rules of a user action's turn (`pipeline/stream.rs`): which answers are settled
// whatever the judge says, which turns show her picture, and what an accept leaves behind.

#include "eros/core/affinity.hpp"
#include "eros/core/events_fwd.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>

namespace eros::server::pipeline {

// `is_picture_action`: whether an accepted `action` shows her picture: a photo, a strip, a dance or
// an outfit asked for, or anything done together.
bool is_picture_action(const core::UserAction& action);

// `picture_action`: the action type the plan of a picture action's turn, or of a date's, changes
// to; none when it stands. An accepted picture action with an image executor is words and a
// picture of her face; every other of these turns is words only.
std::optional<core::ActionType> picture_action(const core::Event& event,
                                               const core::ActionPlan& plan,
                                               bool image_executor_available);

// `apply_forced_refusal` and `apply_forced_accept`: an action a rule `refused` or `accepted` before
// the judge has that answer, whatever the plan settled on. A plan without an answer keeps none.
void apply_forced_refusal(core::ActionPlan& plan, bool refused);
void apply_forced_accept(core::ActionPlan& plan, bool accepted);

// `taken_on_accept`: what she takes on an accepted turn: the item of a `give` or of a habit action.
std::optional<core::GivenItem> taken_on_accept(const core::Event& event,
                                               std::optional<core::ActionResponse> response);

// `accepted_together`: the event an accepted together action puts her in.
std::optional<core::EventKind> accepted_together(const std::optional<core::UserAction>& action,
                                                 std::optional<core::ActionResponse> response);

// `action_text`: the action as the judge and the scene director read it, with what each answer to
// it means, and its outcome when a rule `decided` it before the judge; none on a turn without one.
std::optional<std::string> action_text(const core::DecisionInput& input,
                                       std::optional<core::ActionResponse> decided);

// What `store_action_response` reads of the turn.
struct ActionAnswer {
  core::Uuid user_message_id;
  core::Uuid session_id;
  core::Uuid instance_id;
  std::optional<core::UserAction> action;
  // The user's time zone, which dates what the journal keeps.
  std::optional<core::tz::Zone> timezone;
  core::ActionResponse response{};
  bool on_date = false;
  // The affinity session whose status an ask settles, the inviting one on a date; none moves no
  // status.
  std::optional<core::Uuid> relationship;
  core::AffinityTuning tuning;
  // Uniform in [0, 1): how long a together action's event lasts. Drawn whatever the action.
  double roll = 0.0;
};

// `store_action_response`: writes the answer on its user row, and in the same transaction the event
// of an accepted together action outside a date and the status a proposal or a break-up settles. A
// break-up that carried the felt chemistry tier down then ends her intimate events under way since
// before the message. A failed write is logged and loses all of it, never the reply already sent.
boost::asio::awaitable<void> store_action_response(store::Pool pool, ActionAnswer answer);

} // namespace eros::server::pipeline
