// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `prompt_log.rs`: the raw prompt of each chat reply on disk, for a deployment that sets
// `PROMPT_LOG_DIR`. The files hold chat content as it was sent.

#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <string>
#include <vector>

namespace eros::server::prompt_log {

// One reply's request, the models of its chain in order, and the turn it answers.
struct Snapshot {
  core::Timestamp ts;
  core::Uuid session_id;
  core::Uuid user_message_id;
  std::vector<std::string> chain;
  llm::openrouter::ChatRequest request;
};

// The file's text: a header of the turn, its models and parameters, then each message as sent.
std::string render(const Snapshot& snapshot);

// `<compact UTC time>__<session>__<user message>.prompt.txt`.
std::string file_name(const Snapshot& snapshot);

// Writes `snapshot` under `dir`, made when it is missing, on a thread of its own. A failure is one
// warning; the reply neither waits for it nor fails with it.
void spawn_write(std::string dir, Snapshot snapshot);

} // namespace eros::server::prompt_log
