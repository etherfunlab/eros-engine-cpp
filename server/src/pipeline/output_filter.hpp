// SPDX-License-Identifier: MIT
#pragma once

// Upstream's output filter (`run_output_filter`, `pipeline/stream.rs`): a model that rewrites a
// finished reply before the user sees it. Also what every LLM call around a turn's text shares: the
// refusal scan, the time one call may take, and the words that point at an audit column.

#include "app_state.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::pipeline {

// The time one model has for a filter's, a describe's or a composer's whole answer.
inline constexpr std::chrono::seconds FILTER_TIMEOUT{15};

// The failure of a model that outlived `FILTER_TIMEOUT`.
llm::failure::AttemptFailure filter_timeout_failure(std::string task, std::string model);

// `failure_pointer`: the column that holds a failure's detail, `upstream_error` or `gateway_error`.
std::string_view failure_pointer(const llm::failure::AttemptFailure& failure);

// `operation_hit_upstream`: whether a provider answered with a failure anywhere in the operation.
bool operation_hit_upstream(std::span<const llm::failure::AttemptFailure> failures);

// `operation_failure_pointer`: the column a whole operation points at. The provider's wins over the
// gateway's, whichever came last.
std::string_view operation_failure_pointer(std::span<const llm::failure::AttemptFailure> failures);

// Whether the first 120 characters of `text`, lowercased, hold a refusal phrase.
bool refusal_in_head(std::string_view text);

// Why a whole rewrite is not served: `content_filter`, `refusal_pattern` or `too_short` (fewer than
// 80 characters); none when it is.
std::optional<std::string_view>
filter_output_invalidity(std::string_view text, const std::optional<std::string>& finish_reason);

// One model of the filter's chain that gave no usable rewrite, as `metadata.filter_attempts` lists
// it.
struct FilterAttemptFailure {
  std::string model;
  // `empty`, a reason of `filter_output_invalidity`, or a `failure_pointer`.
  std::string_view reason;
  // Whether the user had seen some of its text. Not written when false.
  bool emitted = false;

  bool operator==(const FilterAttemptFailure&) const = default;
};

void to_json(core::Json& j, const FilterAttemptFailure& value);

// What a run sends while it goes on.
struct FilterEvents {
  // Text of the rewrite the user may see. What came since the last `superseded` is the prefix of
  // the text that will be served.
  std::function<void(std::string)> delta;
  // The model whose text was going out has failed: that text is void.
  std::function<void()> superseded;
};

// `RunFilterOutcome` and `FilterFailOpen`: how a run ended.
struct FilterRun {
  struct Served {
    std::string text;
    // How many models were given up on before this one.
    std::uint32_t retries = 0;
    // The model the provider named, else the one asked.
    std::string model;
    std::optional<std::string> generation_id;
  };

  // `f_` and a ULID, one for the whole chain.
  std::string f_client_msg_id;
  // None when no model gave a usable rewrite, and the reply goes out as it was.
  std::optional<Served> served;
  std::vector<FilterAttemptFailure> attempts;
  std::vector<llm::failure::AttemptFailure> failures;
};

// Rewrites `original` with each model of `filter`'s chain in turn, until one gives a usable text.
// Nothing goes out before 120 characters have passed the refusal scan; a shorter rewrite is judged
// whole. Each model has `limit`, from the request to the end of its answer. Runs on a strand.
boost::asio::awaitable<FilterRun>
run_output_filter(AppState state, core::Uuid session_id,
                  llm::model_config::ResolvedOutputFilter filter, std::string original,
                  FilterEvents events, std::chrono::steady_clock::duration limit = FILTER_TIMEOUT);

} // namespace eros::server::pipeline
