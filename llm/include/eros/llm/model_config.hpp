// SPDX-License-Identifier: MIT
#pragma once

// TOML-driven model orchestration config: the schema types, the loaders
// (`ModelConfig::from_toml_str`, `from_toml_file`, `from_toml_dir`, `load`), the model presets and
// the resolvers. Every type reads itself from the `Json` of a TOML document (`from_json`) as serde
// reads it from `toml`: the field and variant names of the Rust source, `deny_unknown_fields` where
// it says so, untagged enums tried in order.

#include "eros/core/json.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/output_regex.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::detail {

// `DisplayOverride::Bool`. The struct sits at namespace scope because clang with libstdc++ takes a
// nested struct that has default member initialisers for not default constructible while its
// enclosing class is open, and so `DisplayOverride`'s variant of it too. It is not in
// `model_config::detail`: `using namespace model_config` would make `detail::` ambiguous.
struct DisplayOverrideBool {
  bool _0 = false;
  bool operator==(const DisplayOverrideBool&) const = default;
};

} // namespace eros::llm::detail

namespace eros::llm::model_config {

// Per-task fallback shape: accepts either a single model id (legacy) or an ordered array.
// Normalised to a list by `into_vec`; empty entries are filtered out.
struct FallbackSpec {
  struct Single {
    std::string _0;
    bool operator==(const Single&) const = default;
  };
  struct Multiple {
    std::vector<std::string> _0;
    bool operator==(const Multiple&) const = default;
  };

  std::variant<Single, Multiple> value;

  [[nodiscard]] std::vector<std::string> into_vec() &&;

  bool operator==(const FallbackSpec&) const = default;
};

void from_json(const core::Json& j, FallbackSpec& value);

// A task or tier's primary `model`. Accepts three TOML shapes: `"id"` (fixed), `["a","b"]`
// (round-robin) or `{ "a" = 0.8, "b" = 0.2 }` (weighted random, any positive weights, normalised
// by sum). A copy shares a round-robin cursor, as a clone does.
struct ModelSpec {
  struct Fixed {
    std::string _0;
  };
  struct RoundRobin {
    std::vector<std::string> models;
    std::shared_ptr<std::atomic<std::size_t>> cursor;
  };
  struct Weighted {
    std::vector<std::pair<std::string, double>> _0;
  };

  std::variant<Fixed, RoundRobin, Weighted> value;

  // Picks one concrete model id. None means the spec is empty (an empty array, an empty or
  // all-non-positive table, an empty fixed string): the caller falls through to the next level of
  // precedence. A weighted table draws uniformly in `[0, sum)` from a generator seeded from the
  // system's random device.
  [[nodiscard]] std::optional<std::string> select() const;
};

void from_json(const core::Json& j, ModelSpec& value);

// A task's `filter_prompt`. Accepts three TOML shapes: `"xxx"` (plain), `["aaa","bbb"]`
// (index-keyed variants) or `{ a = "aaa", b = "bbb" }` (string-keyed variants). Only
// `[tasks.chat_image_prompt_compose]` and `[tasks.chat_image_edit_compose]` read variants; every
// other task, and every tier block, must use the plain shape.
struct PromptSpec {
  struct Plain {
    std::string _0;
    bool operator==(const Plain&) const = default;
  };
  struct Indexed {
    std::vector<std::string> _0;
    bool operator==(const Indexed&) const = default;
  };
  struct Keyed {
    std::map<std::string, std::string> _0;
    bool operator==(const Keyed&) const = default;
  };

  std::variant<Plain, Indexed, Keyed> value;

  // The prompt as a plain string; none for the variant shapes. The view is into the spec, so a
  // temporary spec is refused.
  [[nodiscard]] std::optional<std::string_view> as_plain() const&;
  [[nodiscard]] std::optional<std::string_view> as_plain() const&& = delete;

  // The prompt `variant` names: `Plain` ignores it, `Indexed` reads it as an index, `Keyed` as an
  // exact, case-sensitive key. Every miss in a variant shape is none. The view is into the spec.
  [[nodiscard]] std::optional<std::string_view>
  select(std::optional<std::string_view> variant) const&;
  [[nodiscard]] std::optional<std::string_view>
  select(std::optional<std::string_view> variant) const&& = delete;

  bool operator==(const PromptSpec&) const = default;
};

void from_json(const core::Json& j, PromptSpec& value);

// Client-facing model-name display override (chat `meta.model`). Four TOML shapes: `false` or
// `true`, `"name"`, `["a","b"]` (random per emit) or `{ "id" = "name", default = "name" }` (keyed
// by the real id; `default` is reserved). It changes only what the client sees.
struct DisplayOverride {
  using Bool = llm::detail::DisplayOverrideBool;
  struct Fixed {
    std::string _0;
    bool operator==(const Fixed&) const = default;
  };
  struct Random {
    std::vector<std::string> _0;
    bool operator==(const Random&) const = default;
  };
  struct Map {
    std::unordered_map<std::string, std::string> _0;
    bool operator==(const Map&) const = default;
  };

  std::variant<Bool, Fixed, Random, Map> value;

  // Maps the real model id to the value shown to the client; none means "omit the `model` field".
  // `false`, an empty string, an empty array and a map miss without `default` all give none.
  [[nodiscard]] std::optional<std::string> display(std::string_view actual_model) const;

  bool operator==(const DisplayOverride&) const = default;
};

void from_json(const core::Json& j, DisplayOverride& value);

// Whether a trait predicate wants one of its tags present or absent.
enum class TraitWhen : std::uint8_t { Present, Absent };

// As `toml` reads it: a string, or a table of one key whose value is an empty table or array.
void from_json(const core::Json& j, TraitWhen& value);
void to_json(core::Json& j, TraitWhen value);

// Trait-match predicate: passes when at least one tag in `any` is present among the turn's prompt
// traits (`when = present`) or absent (`when = absent`).
struct TraitPredicate {
  std::vector<std::string> any;
  TraitWhen when = TraitWhen::Present;

  bool operator==(const TraitPredicate&) const = default;
};

void from_json(const core::Json& j, TraitPredicate& value);
void to_json(core::Json& j, const TraitPredicate& value);

// Which predicates fired this turn, echoing the source config verbatim. Written as JSON for
// `chat_messages.filter_triggers`: an absent field is left out, so an empty value is `{}`.
struct FiredPredicates {
  // The configured probability, not the per-turn draw.
  std::optional<double> random;
  // The configured model allowlist, not just the matched id.
  std::optional<std::vector<std::string>> models;
  // The configured trait predicate, not the observed tags.
  std::optional<TraitPredicate> traits;

  // True when no predicate was configured (an empty, always-fire trigger).
  [[nodiscard]] bool is_empty() const;

  bool operator==(const FiredPredicates&) const = default;
};

void to_json(core::Json& j, const FiredPredicates& value);

// Per-turn filter trigger. Every field is optional; the AND of all specified predicates decides
// whether a turn is filtered, none specified filtering every turn. `random` is the probability
// that a turn passes the random gate.
struct OutputFilterTrigger {
  std::optional<double> random;
  std::optional<std::vector<std::string>> models;
  std::optional<TraitPredicate> traits;

  // The turn-constant predicates (random and traits): when either is specified and fails, no
  // attempt can be filtered this turn.
  [[nodiscard]] bool turn_level_pass(std::optional<double> random_draw,
                                     std::span<const std::string_view> trait_tags) const;

  // The per-attempt decision: the configured predicates when the trigger fires for this attempt,
  // none otherwise.
  [[nodiscard]] std::optional<FiredPredicates>
  should_filter(std::string_view model_id, std::span<const std::string_view> trait_tags,
                std::optional<double> random_draw) const;

  bool operator==(const OutputFilterTrigger&) const = default;
};

void from_json(const core::Json& j, OutputFilterTrigger& value);

// Image-generation style preset key, selected per turn by the frontend; the engine owns the preset
// strings.
enum class StyleKey : std::uint8_t { Realistic, SemiRealistic, Anime };

// As serde_json reads it: `"realistic"`, `"semi_realistic"` or `"anime"`.
void from_json(const core::Json& j, StyleKey& value);
void to_json(core::Json& j, StyleKey value);

inline constexpr std::string_view STYLE_REALISTIC =
    "Photorealistic candid lifestyle photography, natural skin texture, believable anatomy, soft "
    "natural lighting, authentic smartphone photo aesthetic.";
inline constexpr std::string_view STYLE_SEMI_REALISTIC =
    "Semi-realistic digital character illustration, believable anatomy, softly painted skin, "
    "subtly stylized facial features, detailed cinematic lighting.";
inline constexpr std::string_view STYLE_ANIME =
    "High-quality Japanese anime illustration, clean expressive line art, detailed eyes, polished "
    "cel shading, coherent anatomy and detailed background.";

std::string_view style_preset(StyleKey key);

// When the output filter runs relative to the post-process extraction pipeline. `AfterExtract`
// (the default): extraction reads the original reply and only the client output is filtered.
// `BeforeExtract`: extraction reads the filtered text.
enum class FilterTiming : std::uint8_t { AfterExtract, BeforeExtract };

// As `toml` reads it: a string, or a table of one key whose value is an empty table or array.
void from_json(const core::Json& j, FilterTiming& value);

// One tier's overrides for a task. Every field is optional; an absent field inherits from the
// enclosing task's default block in `resolve`.
struct TierConfig {
  std::optional<ModelSpec> model;
  std::optional<FallbackSpec> fallback;
  // Allow-listed prompt-trait tags. Three-state: absent means no gating, `[]` an empty whitelist
  // (drop all), `["a","b"]` keeps only those tags.
  std::optional<std::vector<std::string>> allow_traits;
  std::optional<bool> output_filter;
  std::optional<PromptSpec> filter_prompt;
  std::optional<OutputFilterTrigger> trigger;
  std::optional<FilterTiming> timing;
  std::optional<std::uint32_t> retry_depth;
  // Name of a `[model_presets]` entry supplying this tier's `model` and `fallback`.
  std::optional<std::string> model_preset;
};

void from_json(const core::Json& j, TierConfig& value);

// One `[model_presets.<name>]` entry: a primary model and its fallback chain, named once so that
// several task and tier blocks can share the pair. It holds nothing else.
struct ModelPreset {
  ModelSpec model;
  std::optional<FallbackSpec> fallback;
};

void from_json(const core::Json& j, ModelPreset& value);

// The `[defaults]` section: cross-task fallbacks.
struct DefaultConfig {
  std::optional<std::string> fallback_model;
  std::optional<double> fallback_temperature;
  std::optional<std::uint32_t> fallback_max_tokens;
  // Removed keys, parsed only so that `validate_providers` can refuse to boot with a migration
  // message.
  std::vector<std::string> ignore_providers;
  std::optional<std::string> provider_sort;
};

void from_json(const core::Json& j, DefaultConfig& value);

// One `[[providers.<name>.body]]` rule: opaque params merged into the chat/completions wire body
// for the tasks it names. `tasks` omitted means every chat task the provider serves.
struct BodyRule {
  std::optional<std::vector<std::string>> tasks;
  std::map<std::string, core::Value> params;

  bool operator==(const BodyRule&) const = default;
};

void from_json(const core::Json& j, BodyRule& value);

// One `[providers]` entry. URLs are complete and posted verbatim. `headers` are sent verbatim on
// every request to the entry's endpoints; `Authorization` and `Content-Type` are engine-owned and
// refused at boot.
struct ProviderEntry {
  std::optional<std::string> chat;
  std::optional<std::string> embeddings;
  std::optional<std::map<std::string, std::string>> headers;
  std::optional<std::vector<BodyRule>> body;

  // True when nothing at all is declared.
  [[nodiscard]] bool is_empty() const;

  // The `headers` table as a header map. Invalid pairs are skipped.
  [[nodiscard]] http::HeaderMap header_map() const;

  bool operator==(const ProviderEntry&) const = default;
};

// A table of `chat`, `embeddings`, `headers` and `body`, and nothing else; any other value is
// refused with the message that teaches the table form.
void from_json(const core::Json& j, ProviderEntry& value);

// Header pairs sent verbatim to an endpoint: engine-owned names refused, every pair valid HTTP
// material. `scope` prefixes each message. Shared by the `[providers]` headers and BYOK providers.
std::expected<void, std::string>
check_header_pairs(std::string_view scope, const std::map<std::string, std::string>& headers);

// Per-turn probabilities of the chat tones (`tones` on `[tasks.chat_companion]`). An unknown tone
// name fails the parse.
struct Tones {
  // Base probability that a 1:1 text turn is written in the `emotional` tone; `[0.0, 1.0]`, `0.0`
  // is off.
  double emotional = 0.0;
  // Probability that a 1:1 text turn is written in the `focused` tone while she is at work.
  double focused = 0.0;
  // Probability that one of the three fixed moments is written in the `erotic` tone.
  double erotic = 0.0;
  // Probability that a 1:1 text turn without a user action is written in the `mean` tone while the
  // session's cold war is on.
  double mean = 0.0;
  // Probability that her first text reply after an `asleep_together` or `having_sex_together`
  // event ended is written in the `drowsy` tone.
  double drowsy = 0.0;

  bool operator==(const Tones&) const = default;
};

void from_json(const core::Json& j, Tones& value);

// Per-turn trigger for the user-input rewrite filter (`input_filter` on `[tasks.chat_companion]`).
// Three TOML forms: `false` (probability 0.0), `true` (1.0) or a number in `[0.0, 1.0]`. A number
// outside that range, or not finite, is a hard config error.
struct InputFilterTrigger {
  double _0 = 0.0;

  bool operator==(const InputFilterTrigger&) const = default;
};

void from_json(const core::Json& j, InputFilterTrigger& value);

struct TaskConfig {
  ModelSpec model;
  // Embedding-only: recall-path model (pair-only with `model_write`, exclusive with `model`).
  std::optional<std::string> model_read;
  // Embedding-only: storage-path model.
  std::optional<std::string> model_write;
  std::optional<double> temperature;
  // Nucleus-sampling probability mass; legal range `(0.0, 1.0]`.
  std::optional<float> top_p;
  // OpenAI-style frequency penalty; legal range `[-2.0, 2.0]`.
  std::optional<float> frequency_penalty;
  // OpenAI-style presence penalty; legal range `[-2.0, 2.0]`.
  std::optional<float> presence_penalty;
  // Repetition penalty; legal range `(0.0, 2.0]`, `1.0` the identity.
  std::optional<float> repetition_penalty;
  std::optional<std::uint32_t> max_tokens;
  std::string description;
  // Secondary model(s) tried in order on primary failure; empty is an explicit opt-out.
  std::optional<FallbackSpec> fallback;
  // Name of a `[model_presets]` entry supplying this block's `model` and `fallback`. The loaders
  // expand it and leave it none.
  std::optional<std::string> model_preset;
  // Task-level prompt-trait allow-list, three-state as `TierConfig::allow_traits`.
  std::optional<std::vector<std::string>> allow_traits;
  // The former task-level `reasoning` object, parsed only so that `validate_removed_tasks` can
  // refuse to boot with a migration message. A table's keys are in document order.
  std::optional<core::Json> reasoning;
  // `chat_reaction` only: the chance in `[0.0, 1.0]` that a chat turn calls the task.
  std::optional<double> probability;
  // Client-facing display override for `meta.model` (chat task only).
  std::optional<DisplayOverride> model_name_display_override;
  std::optional<bool> output_filter;
  // Global trigger for the user-input rewrite filter (`chat_input_filter`).
  std::optional<InputFilterTrigger> input_filter;
  // Deterministic per-model regex strips for the assistant reply.
  std::vector<OutputRegexRule> output_regex;
  // System instruction sent to the filter LLM.
  std::optional<PromptSpec> filter_prompt;
  std::optional<OutputFilterTrigger> trigger;
  std::optional<FilterTiming> timing;
  // Number of fallback models the filter may try on failure.
  std::optional<std::uint32_t> retry_depth;
  // PDE-only: ghost kill-switch.
  std::optional<bool> ghosting;
  // PDE-only: the judge's per-attempt time limit in seconds.
  std::optional<std::uint64_t> timeout_secs;
  // PDE-only: send `response_format = json_schema` on the judge request.
  std::optional<bool> structured_output;
  // Per-tier overrides keyed by tier name.
  std::unordered_map<std::string, TierConfig> tiers;
  // chat_voice-only: opt into inline TTS audio tags.
  std::optional<bool> tts_audio_tags;
  // chat_voice-only: per-turn vector recall on the voice path; omitted means enabled.
  std::optional<bool> recall;
  // Hours between per-owner rounds (`world_director`, `world_stories_director`).
  std::optional<std::uint32_t> interval_hours;
  // Days of script retention, read on the same two director blocks.
  std::optional<std::uint32_t> retention_days;
  // world_comment-only: seconds between hourly comment rounds.
  std::optional<std::uint64_t> round_secs;
  // world_reply-only: user-comment settle window in seconds.
  std::optional<std::uint64_t> debounce_secs;
  // world_reply-only: minimum seconds between responder comments per post.
  std::optional<std::uint64_t> thread_cooldown_secs;
  // world_reply-only: responder comments per owner per UTC day.
  std::optional<std::uint32_t> daily_cap;
  // world_reply-only: reply-eligibility window in seconds after a user comment.
  std::optional<std::uint64_t> reply_window_secs;
  // world_stories_director-only: activity gate in hours.
  std::optional<std::uint32_t> active_window_hours;
  // world_stories_director-only: chat and affinity evidence window in days.
  std::optional<std::uint32_t> context_days;
  // Chat tones the engine draws per turn (`chat_companion` only).
  std::optional<Tones> tones;
};

void from_json(const core::Json& j, TaskConfig& value);

// Where one embedding call goes.
struct EmbedRoute {
  // The built-in native Voyage client.
  struct Voyage {
    bool operator==(const Voyage&) const = default;
  };
  // The built-in OpenRouter embeddings endpoint.
  struct OpenRouter {
    bool operator==(const OpenRouter&) const = default;
  };
  // A `[providers]` entry's `embeddings` URL.
  struct Custom {
    std::string _0;
    bool operator==(const Custom&) const = default;
  };

  std::variant<Voyage, OpenRouter, Custom> value;

  bool operator==(const EmbedRoute&) const = default;
};

// One resolved embedding target: bare model id and route.
struct EmbedTarget {
  std::string model;
  EmbedRoute route;

  bool operator==(const EmbedTarget&) const = default;
};

// The resolved `[tasks.embedding]`: the read (recall, `embed_query`) and write (storage,
// `embed_document`) targets, identical when a single `model` is configured.
struct ResolvedEmbedding {
  EmbedTarget read;
  EmbedTarget write;

  bool operator==(const ResolvedEmbedding&) const = default;
};

// The optional sampling knobs a task may set, grouped so that every resolver and call site carries
// them as one value. None on a field means the wire param is omitted.
struct Sampling {
  std::optional<float> top_p;
  std::optional<float> frequency_penalty;
  std::optional<float> presence_penalty;
  std::optional<float> repetition_penalty;

  bool operator==(const Sampling&) const = default;
};

// Resolved model parameters for an LLM call. `fallback_model` is a list although only one fallback
// is used per call: the chain is tried in order and the first success wins.
struct ResolvedModel {
  std::string model;
  std::vector<std::string> fallback_model;
  double temperature = 0.0;
  Sampling sampling;
  std::uint32_t max_tokens = 0;
  // The resolved trait allow-list: none means no gating.
  std::optional<std::vector<std::string>> allow_traits;
  // Number of fallback models the chat burst may try after the primary.
  std::uint32_t retry_depth = 0;
};

// Resolved output-filter parameters for a chat request; `fallback_model` is already cut to
// `retry_depth` entries.
struct ResolvedOutputFilter {
  std::string model;
  std::vector<std::string> fallback_model;
  double temperature = 0.0;
  std::uint32_t max_tokens = 0;
  std::string filter_prompt;
  OutputFilterTrigger trigger;
  FilterTiming timing = FilterTiming::AfterExtract;
  std::uint32_t retry_depth = 0;
  Sampling sampling;
};

// Resolved user-input rewrite filter (`chat_input_filter`).
struct ResolvedInputFilter {
  std::string model;
  std::vector<std::string> fallback_model;
  double temperature = 0.0;
  std::uint32_t max_tokens = 0;
  std::string filter_prompt;
  std::uint32_t retry_depth = 0;
  // Per-turn fire probability in `[0.0, 1.0]`.
  double probability = 0.0;
  Sampling sampling;
};

// Resolved image-describe task (`chat_vision`).
struct ResolvedVision {
  std::string model;
  std::vector<std::string> fallback_model;
  double temperature = 0.0;
  std::uint32_t max_tokens = 0;
  std::string describe_prompt;
  std::uint32_t retry_depth = 0;
  Sampling sampling;
};

// Where the model config comes from, resolved from the two environment variables.
struct ConfigSource {
  // A single TOML file (`MODEL_CONFIG_PATH`, or the built-in default `examples/model_config.toml`).
  struct File {
    std::string _0;
    bool operator==(const File&) const = default;
  };
  // A directory of `.toml` fragments (`MODEL_CONFIG_DIR`), merged at load.
  struct Dir {
    std::string _0;
    bool operator==(const Dir&) const = default;
  };

  std::variant<File, Dir> value;

  bool operator==(const ConfigSource&) const = default;
};

// The pure resolution of the `MODEL_CONFIG_PATH` and `MODEL_CONFIG_DIR` values; the caller reads
// the environment. An empty string counts as unset. Both set is a `Config` error: there is no
// silent precedence between the two.
std::expected<ConfigSource, LlmError> resolve_config_source(std::optional<std::string> path,
                                                            std::optional<std::string> dir);

// The whole configuration: `[defaults]`, `[providers]`, `[model_presets]` and `[tasks.*]`.
struct ModelConfig {
  DefaultConfig defaults;
  // Custom endpoints keyed by name; "openrouter" overrides the built-in OpenRouter endpoints.
  std::unordered_map<std::string, ProviderEntry> providers;
  // Named `model` + `fallback` pairs.
  std::unordered_map<std::string, ModelPreset> model_presets;
  std::unordered_map<std::string, TaskConfig> tasks;

  // Reads the config from TOML text and expands its presets. A document `toml` refuses, or one of
  // the wrong shape, is `TomlDecode`; a preset that does not expand is `Config`.
  static std::expected<ModelConfig, LlmError> from_toml_str(std::string_view text);

  // Reads a single-file config. Every failure is `Config` and names `path`: the file cannot be
  // read or is not UTF-8, `from_toml_str` refuses its text.
  static std::expected<ModelConfig, LlmError> from_toml_file(const std::filesystem::path& path);

  // Directory mode: merges every top-level `*.toml` of `dir` into one config. Selection is the
  // regular files at the top level, dotfiles skipped, in file name byte order. Each `tasks.<name>`
  // and every other top-level key must come from exactly one file; a duplicate fails the load
  // naming both files. Every failure is `Config`.
  static std::expected<ModelConfig, LlmError> from_toml_dir(const std::filesystem::path& dir);

  // Resolves `MODEL_CONFIG_PATH` and `MODEL_CONFIG_DIR` (mutually exclusive; neither set is
  // `examples/model_config.toml`) and loads that.
  static std::expected<std::shared_ptr<const ModelConfig>, LlmError> load();

  // Copies each `[model_presets]` entry into the task and tier blocks that name it with
  // `model_preset`, then clears the reference: afterwards the config is what it would be had
  // `model` and `fallback` been written in each block, and expanding again changes nothing.
  std::expected<void, std::string> expand_presets();

  // Resolves a task's model. Priority for `model`, `fallback` and `allow_traits`: the matched tier
  // block, then the task's default block, then `[defaults]`, then the compiled-in values.
  // `temperature` and `max_tokens` are task-level only. An unknown task or tier falls through. A
  // `model` that selects nothing (an empty array or string) falls through to the next level.
  // Selecting advances the round-robin cursor of the spec it reads.
  [[nodiscard]] ResolvedModel resolve(std::string_view task,
                                      std::optional<std::string_view> tier) const;

  // The task-level display override, read without selecting a model, so that it advances no
  // cursor. Tier-independent. None when the task is unknown or sets none.
  [[nodiscard]] std::optional<DisplayOverride> display_override(std::string_view task) const;

  // `output_filter` of `task`: the tier's, else the task's, else false.
  [[nodiscard]] bool output_filter_enabled(std::string_view task,
                                           std::optional<std::string_view> tier) const;

  // The output filter of a chat request. None when `chat_companion` has `output_filter` off for
  // the tier, `[tasks.chat_output_filter]` is absent, or its resolved `filter_prompt` is blank (a
  // variant-shaped prompt is blank here).
  [[nodiscard]] std::optional<ResolvedOutputFilter>
  resolve_output_filter(std::optional<std::string_view> tier) const;

  // `chat_companion`'s `input_filter`: `false` or absent is 0.0, `true` is 1.0, a number is
  // itself. No tier override.
  [[nodiscard]] double input_filter_probability() const;

  // `chat_companion`'s `tones.<name>` probabilities; 0.0 when `tones` or the name is absent. No
  // tier override.
  [[nodiscard]] double tone_emotional_probability() const;
  [[nodiscard]] double tone_focused_probability() const;
  [[nodiscard]] double tone_erotic_probability() const;
  [[nodiscard]] double tone_mean_probability() const;
  [[nodiscard]] double tone_drowsy_probability() const;

  // Whether the input filter can ever fire (probability above 0.0).
  [[nodiscard]] bool input_filter_enabled() const;

  // The user-input rewrite filter. None when the probability is 0.0, `[tasks.chat_input_filter]`
  // is absent, or its resolved `filter_prompt` is blank.
  [[nodiscard]] std::optional<ResolvedInputFilter> resolve_input_filter() const;
};

void from_json(const core::Json& j, ModelConfig& value);

} // namespace eros::llm::model_config
