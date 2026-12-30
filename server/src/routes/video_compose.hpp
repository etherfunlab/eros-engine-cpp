// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `routes/video_compose.rs`: one request starts the job that writes a video's prompt for
// a picture she sent, another reads what became of it.

#include "app_state.hpp"
#include "http/router.hpp"

#include "eros/core/time.hpp"
#include "eros/store/repo/video_events.hpp"

#include <chrono>
#include <string>

namespace eros::server::routes {

// `job_view`, as the body of an answer. A job stored `exhausted` reads `failed` with its tag. A
// `pending` one older than `budget`, the longest its chain can run, and a minute reads `failed`
// with `abandoned`: the engine stopped while it ran. The row stays as it is.
std::string job_view(const store::repo::video_events::VideoEvent& job,
                     std::chrono::nanoseconds budget, core::Timestamp now);

// `video_compose::router()`: `POST
// /v2/comp/session/{session_id}/message/{message_id}/video/compose` and `GET
// …/video/compose/{job_id}`, behind the authenticated tree's layers. The job runs apart from the
// request that started it and holds its slot until it ends.
void video_compose(http::Router& router, const AppState& state);

} // namespace eros::server::routes
