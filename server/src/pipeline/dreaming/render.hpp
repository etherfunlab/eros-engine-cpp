// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/dreaming/render.rs`: the scan's transcript, one stamped line per chat row.

#include "eros/core/tz.hpp"
#include "eros/store/repo/episode.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline::dreaming {

// `render_transcript`: `[#i YYYY-MM-DD HH:MM] 用户：…` or `AI：…`, stamped in `tz`. `i` is the
// row's place in `rows` from 1; a row with nothing left to say has no line and keeps its number. A
// user row with an action reads as the chat prompt shows it, and closes with the outcome once the
// action has an answer.
std::vector<std::string> render_transcript(std::span<const store::repo::episode::ScanRow> rows,
                                           const core::tz::Zone& tz);

// `strip_audio_tags`: a voice reply without its stage directions, `[` lower-case ASCII letters and
// spaces `]`. Any other bracket stays. A text without a tag is returned as it is; one that had some
// has its runs of spaces closed up and its ends trimmed.
std::string strip_audio_tags(std::string_view text);

} // namespace eros::server::pipeline::dreaming
