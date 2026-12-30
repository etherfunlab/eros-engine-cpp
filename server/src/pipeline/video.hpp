// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/video.rs`: the job that writes the prompt of a video for a picture she sent,
// one short motion instruction from what the picture cannot show. The route gathers the inputs and
// stores the job's row; the job asks the models and ends the row. Nothing of it enters the chat.

#include "app_state.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/awaitable.hpp>

#include <optional>
#include <string>

namespace eros::server::pipeline::video {

// `VideoInputs`: what the job tells the model, a member for each section of its message. A blank
// one has nothing to say, and its section is left out.
struct VideoInputs {
  // `[此刻状态]`: the events under way when the picture was composed.
  std::string current_state;
  // `[亲密]`: which side leads, as the picture's composer read it.
  std::string intimacy;
  // `[她随图说的话]`: the text of the picture's own row.
  std::string said;
  // `[配文]`: the picture's caption.
  std::string caption;
  // `[对方想看到的]`: what the user asks to see happen.
  std::string wanted;
  // `[画面]`: what the picture shows, told only when no image is attached.
  std::string picture;

  // The user message's text: `（无）` with every section left out.
  [[nodiscard]] std::string payload(bool image_attached) const;

  // The row's `inputs`: the sections, and whether an image was attached. Its URL is not kept.
  [[nodiscard]] core::Value to_json(bool image_attached) const;

  bool operator==(const VideoInputs&) const = default;
};

// `gather`: the inputs for a picture whose row says `said` and holds `marker` as `metadata.image`.
// The state and the intimacy are those of the audit row the marker names; without one, or when it
// cannot be read, there is neither. A cancelled call throws `operation_aborted`.
boost::asio::awaitable<VideoInputs> gather(store::Pool pool, core::Uuid session_id,
                                           std::string said, core::Value marker,
                                           std::optional<std::string> wanted);

// `run`'s arguments, under upstream's names.
struct VideoJob {
  AppState state;
  llm::model_config::ResolvedVideoPromptCompose c;
  core::Uuid session_id;
  core::Uuid job_id;
  std::string payload;
  std::optional<std::string> image_url;
};

// `run`: asks each model of the chain in turn, for `c.timeout` at the most, until one writes a
// prompt, and ends the job's row. The picture goes with the text when there is a URL. Runs on a
// strand.
boost::asio::awaitable<void> run(VideoJob job);

} // namespace eros::server::pipeline::video
