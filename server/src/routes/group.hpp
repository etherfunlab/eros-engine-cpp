// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/group.rs`, its management half: a user's groups and their members.

#include "app_state.hpp"
#include "error.hpp"
#include "http/router.hpp"

#include "eros/core/json_struct_write.hpp"
#include "eros/store/repo/group.hpp"

#include <string>
#include <string_view>

namespace eros::server::routes {

// `GroupDto`: every field is there, `title`, `last_message` and its `speaker_session_id` as `null`
// when there is none.
void write(core::json::StructWriter& w, const store::repo::group::Group& group);

// `pre`: a refusal of the group routes, which all have the stream routes' body.
AppError group_pre_error(unsigned status, std::string_view code, std::string message,
                         std::string user_message);

// `group_not_found`: 404 for a group that is unknown, dissolved or not the caller's.
AppError group_not_found();

// `group::router()` without its send route, on the authenticated tree: `POST /v2/comp/group`,
// `GET /v2/comp/groups`, `GET`, `PATCH` and `DELETE /v2/comp/group/{group_id}`,
// `POST /v2/comp/group/{group_id}/members` and
// `DELETE /v2/comp/group/{group_id}/members/{member_session_id}`.
void group(http::Router& router, const AppState& state);

} // namespace eros::server::routes
