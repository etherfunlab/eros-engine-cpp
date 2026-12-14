// SPDX-License-Identifier: MIT
#pragma once

// The private items of `model_config.rs` that more than one source file, or a test, calls.

#include "eros/llm/model_config.hpp"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::detail {

inline constexpr std::string_view FALLBACK_MODEL = "x-ai/grok-4.20";
inline constexpr double FALLBACK_TEMPERATURE = 0.5;
inline constexpr std::uint32_t FALLBACK_MAX_TOKENS = 200;
inline constexpr std::string_view DEFAULT_EMBED_MODEL = "voyage-4-lite";

// The `model` of a task block that writes none: an empty fixed id, which falls through.
model_config::ModelSpec default_model_spec();

// Every literal candidate id, non-empty only. Boot validation must see all of them: a weighted
// table picks at random per call, so checking only what `select` returns would let a bad entry lie
// dormant until an unlucky draw. The views are into the argument.
std::vector<std::string_view> candidate_ids(const model_config::FallbackSpec& spec);
std::vector<std::string_view> candidate_ids(const model_config::ModelSpec& spec);
std::vector<std::string_view> candidate_ids(const model_config::FallbackSpec&& spec) = delete;
std::vector<std::string_view> candidate_ids(const model_config::ModelSpec&& spec) = delete;

// A copy that counts on its own: a plain copy shares a round-robin cursor, which would make every
// block naming one preset advance the others.
model_config::ModelSpec with_own_cursor(const model_config::ModelSpec& spec);

// The cumulative-weight walk: given `position` in `[0, sum)`, the id whose cumulative band holds
// it; the last entry takes the rounding remainder. `entries` is not empty. The view is into
// `entries`.
std::string_view pick_weighted(std::span<const std::pair<std::string, double>> entries,
                               double position);
std::string_view pick_weighted(std::vector<std::pair<std::string, double>>&& entries,
                               double position) = delete;

// A task or tier `filter_prompt` as a plain string, or `""`: a variant shape reads as unset.
std::string plain_or_empty(const model_config::PromptSpec* spec);

// Structural rules for a variant-shaped `filter_prompt`. `Plain` always passes; a variant
// container with an empty or blank entry is refused, naming `task`.
std::expected<void, std::string> check_variant_shape(std::string_view task,
                                                     const model_config::PromptSpec& spec);

// Boot gate for the `headers` table of `[providers].<entry>`: engine-owned names are refused and
// every pair must be valid HTTP header material.
std::expected<void, std::string> validate_headers(const model_config::ProviderEntry& provider,
                                                  std::string_view entry);

// While one lives, on its thread, the config types read as `toml`'s own `Value` deserializer reads
// them, which a merged `toml::Table` goes through (`from_toml_dir`), and not as the document
// deserializer does (`from_toml_str`): the elements an array has left after the last field of a
// struct are an error. Date-times are strings there; the loader turns them into strings itself.
class TableReading {
public:
  TableReading();
  ~TableReading();
  TableReading(const TableReading&) = delete;
  TableReading& operator=(const TableReading&) = delete;
  TableReading(TableReading&&) = delete;
  TableReading& operator=(TableReading&&) = delete;

  // Whether a `TableReading` lives on this thread.
  static bool active();

private:
  bool previous_;
};

} // namespace eros::llm::detail
