// SPDX-License-Identifier: MIT
#include "prompt_log.hpp"

#include "log.hpp"

#include "eros/core/time.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace eros::server::prompt_log {

namespace {

std::chrono::sys_time<std::chrono::milliseconds> millis(core::Timestamp ts) {
  return std::chrono::floor<std::chrono::milliseconds>(
      std::chrono::sys_time<std::chrono::microseconds>(
          std::chrono::microseconds(ts.timestamp_micros())));
}

std::string knob(const std::optional<float>& value) {
  return value ? std::format("{:.2f}", *value) : "none";
}

// `std::io::Error`'s Display.
std::string io_error(const std::error_code& error) {
  return std::format("{} (os error {})", error.message(), error.value());
}

std::error_code write_file(const std::filesystem::path& dir, const Snapshot& snapshot) {
  std::error_code error;
  std::filesystem::create_directories(dir, error);
  if (error) {
    return error;
  }
  errno = 0;
  std::ofstream file(dir / file_name(snapshot), std::ios::binary | std::ios::trunc);
  file << render(snapshot);
  file.close();
  if (!file) {
    return {errno, std::generic_category()};
  }
  return {};
}

} // namespace

std::string render(const Snapshot& snapshot) {
  const llm::openrouter::ChatRequest& request = snapshot.request;
  std::string model;
  std::string fallbacks;
  for (std::size_t i = 0; i < snapshot.chain.size(); ++i) {
    if (i == 0) {
      model = snapshot.chain[i];
      continue;
    }
    fallbacks += i == 1 ? "   fallbacks: " : ", ";
    fallbacks += snapshot.chain[i];
  }
  std::string out = std::format(
      "# eros-engine prompt log\n"
      "# ts:       {:%Y-%m-%dT%H:%M:%S}Z\n"
      "# session:  {}\n"
      "# user_msg: {}\n"
      "# task:     reply\n"
      "# model:    {}{}\n"
      "# params:   temperature={:.2f} top_p={} frequency_penalty={} presence_penalty={} "
      "repetition_penalty={} max_tokens={}\n"
      "# messages: {}\n\n",
      millis(snapshot.ts), snapshot.session_id.to_string(), snapshot.user_message_id.to_string(),
      model, fallbacks, request.temperature, knob(request.sampling.top_p),
      knob(request.sampling.frequency_penalty), knob(request.sampling.presence_penalty),
      knob(request.sampling.repetition_penalty), request.max_tokens, request.messages.size());
  for (std::size_t i = 0; i < request.messages.size(); ++i) {
    out += std::format("================= [{:02}] {} =================\n{}\n\n", i,
                       request.messages[i].role, request.messages[i].content);
  }
  return out;
}

std::string file_name(const Snapshot& snapshot) {
  const auto at = millis(snapshot.ts);
  const auto seconds = std::chrono::floor<std::chrono::seconds>(at);
  return std::format("{:%Y%m%dT%H%M%S}{:03}Z__{}__{}.prompt.txt", seconds, (at - seconds).count(),
                     snapshot.session_id.to_string(), snapshot.user_message_id.to_string());
}

void spawn_write(std::string dir, Snapshot snapshot) {
  std::thread([dir = std::move(dir), snapshot = std::move(snapshot)] {
    std::string failed;
    try {
      const std::error_code error = write_file(dir, snapshot);
      if (!error) {
        return;
      }
      failed = io_error(error);
    } catch (const std::exception& e) {
      failed = e.what();
    }
    log::warn(log::kTarget, std::format("prompt_log: write failed error={} dir={}", failed, dir));
  }).detach();
}

} // namespace eros::server::prompt_log
