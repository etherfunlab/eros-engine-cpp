// SPDX-License-Identifier: MIT
#pragma once

// Upstream's transcripts (`pipeline/stream.rs`): the recent rows of a session as the judge, the
// input filter, the scene director and a picture's composer read them.

#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace eros::server::pipeline {

// How many rows before the turn's own a transcript covers.
inline constexpr std::int64_t INPUT_FILTER_CONTEXT_TURNS = 8;

// `JudgeTranscript`: the rows in words, and what the engine counts in them for the judge.
struct JudgeTranscript {
  // One line per row, a picture with its caption and aspect ratio.
  std::string transcript;
  // The same rows as a picture reads them: a picture is said to have been sent, and no more.
  std::string scene;
  // Assistant rows that carry a picture.
  std::size_t images_in_window = 0;
  // The newest assistant row carries one.
  bool last_assistant_is_image = false;

  bool operator==(const JudgeTranscript&) const = default;
};

// `fold_transcript`: `rows`, oldest first, without the row `skip` and those of a channel. A user
// row reads as its effective text; its stored `fkk` is worded for a pair that is
// `romance_compatible` or not.
JudgeTranscript fold_transcript(std::span<const store::repo::chat::ChatMessage> rows,
                                std::optional<core::Uuid> skip, bool romance_compatible);

// `build_input_filter_transcript`: the rows before the message `user_message_id`, whatever came
// after it. Empty when they cannot be read.
boost::asio::awaitable<JudgeTranscript> build_input_filter_transcript(store::Pool pool,
                                                                      core::Uuid session_id,
                                                                      core::Uuid user_message_id,
                                                                      bool romance_compatible);

// `transcript_before`: the `transcript` of those rows, which post-processing reads.
boost::asio::awaitable<std::string> transcript_before(store::Pool pool, core::Uuid session_id,
                                                      core::Uuid user_message_id,
                                                      bool romance_compatible);

// `recent_scene`: the `scene` of the session's newest rows, for a picture no message asked for.
// Empty when they cannot be read.
boost::asio::awaitable<std::string> recent_scene(store::Pool pool, core::Uuid session_id,
                                                 bool romance_compatible);

} // namespace eros::server::pipeline
