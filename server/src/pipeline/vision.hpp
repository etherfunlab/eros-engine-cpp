// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `chat_vision` stage (`run_vision`, `pipeline/stream.rs`): a model that describes the
// picture a user sent, so that the turn's other models can read it as text.

#include "app_state.hpp"
#include "pipeline/turn.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline {

// `ImageVision`: what the describe model answers.
struct ImageVision {
  std::string description;
  std::optional<std::string> ocr_text;
  std::optional<std::string> people;
  std::optional<std::string> scene;

  bool operator==(const ImageVision&) const = default;
};

// The description in a model's answer; none when it holds none.
std::optional<ImageVision> parse_image_vision(std::string_view text);

// Why a description is not taken: `content_filter`, `blank_description` or `refusal_pattern`.
std::optional<std::string_view>
image_vision_invalidity(const ImageVision& vision, const std::optional<std::string>& finish_reason);

struct VisionOutcome {
  // The `ImageVision` as `metadata.vision` stores it, an absent field as `null`.
  core::Value vision;
  // The model the provider named, else the one asked.
  std::string vision_model;
  std::optional<std::string> v_generation_id;
};

struct VisionRun {
  // None when no model gave a usable description.
  std::optional<VisionOutcome> outcome;
  // How many models were asked.
  std::int16_t attempts = 0;
  // Why there is no outcome: `empty`, `unparseable`, a reason of `image_vision_invalidity`, or the
  // column `failures` points at. None with an outcome.
  std::optional<std::string_view> last_failure;
  // The generation of the last answer, when the last model did answer and was not usable.
  std::optional<std::string> last_generation_id;
  std::vector<llm::failure::AttemptFailure> failures;
};

// Asks each model of `config`'s chain in turn until one describes the picture; an unusable answer
// moves on as a failed call does. Runs on a strand.
boost::asio::awaitable<VisionRun> run_vision(AppState state, core::Uuid session_id,
                                             llm::model_config::ResolvedVision config,
                                             std::string image_url, std::string caption);

// A stored user message that carries a picture.
struct PictureMessage {
  core::Uuid user_id;
  core::Uuid session_id;
  core::Uuid user_message_id;
  std::string image_url;
  // The message's own text, before any rewrite.
  std::string caption;
};

// What the turn knows of the picture `message` carries: the description, once it is stored in the
// message's metadata, or that there is none. Each call writes one `chat_vision_events` row, also
// without `[tasks.chat_vision]`, when no model is asked. A write that fails is logged. Runs on a
// strand.
boost::asio::awaitable<turn::UserImage> describe_picture(AppState state, PictureMessage message);

} // namespace eros::server::pipeline
