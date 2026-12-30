// SPDX-License-Identifier: MIT
#include "pipeline/transcript.hpp"

#include "pipeline/handlers.hpp"
#include "prompt/action.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/awaitable.hpp>

#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::pipeline {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;

// An assistant picture row with nothing said of the picture.
constexpr std::string_view PICTURE_SENT = "（发送了一张图片）";

// The string under `key`; empty when there is none.
std::string_view text_at(const core::Value& object, std::string_view key) {
  const core::Value* const field = core::detail::find_field(object, key);
  return field != nullptr && field->is_string()
             ? std::string_view{field->get_ref<const std::string&>()}
             : std::string_view{};
}

// `assistant_transcript_line` of a picture row: its composer's caption, never its prompt.
std::string picture_line(const core::Value& image) {
  const std::string_view caption = core::trim(text_at(image, "caption"));
  const std::string_view aspect_ratio = text_at(image, "aspect_ratio");
  if (caption.empty()) {
    return std::string(PICTURE_SENT);
  }
  if (aspect_ratio.empty()) {
    return std::format("（发送了一张图片：{}）", caption);
  }
  return std::format("（发送了一张图片：{}，画幅 {}）", caption, aspect_ratio);
}

void add_line(std::string& text, std::string_view label, std::string_view line) {
  if (!text.empty()) {
    text += '\n';
  }
  text += label;
  text += ": ";
  text += line;
}

} // namespace

JudgeTranscript fold_transcript(std::span<const chat::ChatMessage> rows,
                                std::optional<core::Uuid> skip, bool romance_compatible) {
  JudgeTranscript out;
  for (const chat::ChatMessage& row : rows) {
    if (row.id == skip || row.channel) {
      continue;
    }
    const core::Value* const metadata = row.metadata ? &*row.metadata : nullptr;
    if (row.role == "user") {
      const std::string line = prompt::transcript_user_text(
          metadata, handlers::effective_user_text(row), romance_compatible);
      add_line(out.transcript, "用户", line);
      add_line(out.scene, "用户", line);
    } else if (row.role == "assistant") {
      const core::Value* const image =
          metadata != nullptr ? core::detail::find_field(*metadata, "image") : nullptr;
      out.last_assistant_is_image = image != nullptr;
      if (image != nullptr) {
        ++out.images_in_window;
        add_line(out.transcript, "AI", picture_line(*image));
        add_line(out.scene, "AI", PICTURE_SENT);
      } else {
        add_line(out.transcript, "AI", row.content);
        add_line(out.scene, "AI", row.content);
      }
    }
  }
  return out;
}

asio::awaitable<JudgeTranscript> build_input_filter_transcript(store::Pool pool,
                                                               core::Uuid session_id,
                                                               core::Uuid user_message_id,
                                                               bool romance_compatible) {
  // One more than the window: the turn's own row is the newest of them, and is left out.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto rows = co_await chat::history_up_to(std::move(pool), session_id, user_message_id,
                                                 INPUT_FILTER_CONTEXT_TURNS + 1);
  if (!rows) {
    co_return JudgeTranscript{};
  }
  co_return fold_transcript(*rows, user_message_id, romance_compatible);
}

asio::awaitable<std::string> transcript_before(store::Pool pool, core::Uuid session_id,
                                               core::Uuid user_message_id,
                                               bool romance_compatible) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  JudgeTranscript read = co_await build_input_filter_transcript(
      std::move(pool), session_id, user_message_id, romance_compatible);
  co_return std::move(read.transcript);
}

asio::awaitable<std::string> recent_scene(store::Pool pool, core::Uuid session_id,
                                          bool romance_compatible) {
  auto newest = chat::history(std::move(pool), session_id, INPUT_FILTER_CONTEXT_TURNS, 0);
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto rows = co_await std::move(newest);
  if (!rows) {
    co_return std::string{};
  }
  co_return fold_transcript(*rows, std::nullopt, romance_compatible).scene;
}

} // namespace eros::server::pipeline
