// SPDX-License-Identifier: MIT
#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"
#include "rust_parse.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/rust_format.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/http_types.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm {

namespace model_config {

namespace {

using core::Json;
using core::detail::bad_type;
using core::detail::bad_value;
using core::detail::Fields;

std::mt19937_64 seeded_rng() {
  std::random_device device;
  std::seed_seq seed{device(), device(), device(), device()};
  return std::mt19937_64{seed};
}

// A generator of this thread, seeded from the system's random device.
std::mt19937_64& thread_rng() {
  thread_local std::mt19937_64 rng = seeded_rng();
  return rng;
}

// A fieldless enum as `toml` reads it: a string, or a table of one key whose value is an empty
// table or array.
template <class E, std::size_t N>
void toml_enum_from_json(const Json& j, E& value, const std::array<core::Wire<E>, N>& table) {
  std::string_view name;
  if (j.is_string()) {
    name = j.get_ref<const std::string&>();
  } else if (j.is_object()) {
    if (j.size() != 1) {
      bad_value(j, "wanted exactly 1 element");
    }
    const Json& payload = j.begin().value();
    if (!(payload.is_object() || payload.is_array()) || !payload.empty()) {
      bad_value(j, "expected empty table");
    }
    name = j.begin().key();
  } else {
    bad_type(j, "string or table");
  }
  const auto entry = std::ranges::find(table, name, &core::Wire<E>::second);
  if (entry == table.end()) {
    bad_value(j, "unknown variant `" + std::string{name} + "`");
  }
  value = entry->first;
}

// The fields of a struct read from `toml`, by name from a table or by position from an array.
// Unlike serde_json, `toml` does not look at what an array has left after the last field.
// Under `TableReading` it does look and refuses what is left, as the `Value` deserializer behind a
// merged `toml::Table` does.
template <class Read> auto read_toml_struct(const Json& source, Read&& read) {
  Fields fields{source};
  auto value = std::forward<Read>(read)(fields);
  if (detail::TableReading::active()) {
    fields.end();
  }
  return value;
}

// `deny_unknown_fields`: a table with a key outside `allowed` is refused. An array has no keys.
void deny_unknown_fields(const Json& j, std::initializer_list<std::string_view> allowed) {
  if (!j.is_object()) {
    return;
  }
  for (const auto& [key, member] : j.items()) {
    if (std::ranges::find(allowed, std::string_view{key}) == allowed.end()) {
      bad_value(j, "unknown field `" + key + "`");
    }
  }
}

// An `f32` as serde reads it from `toml`: a float or an integer, rounded to the nearest float.
float read_f32(const Json& j) {
  if (j.is_number_float()) {
    return core::json::f64_to_f32(j.get<double>());
  }
  if (j.is_number_integer()) {
    return static_cast<float>(j.get<std::int64_t>());
  }
  bad_type(j, "number");
}

std::optional<float> f32_field(Fields& fields, std::string_view key) {
  const Json* field = fields.next(key);
  if (field == nullptr || field->is_null()) {
    return std::nullopt;
  }
  return read_f32(*field);
}

// A `serde_json::Value` read from `toml`: a float that is not finite becomes `null`.
core::Value to_serde_value(const Json& j) {
  if (j.is_object()) {
    core::Value object = core::Value::object();
    for (const auto& [key, member] : j.items()) {
      object[key] = to_serde_value(member);
    }
    return object;
  }
  if (j.is_array()) {
    core::Value array = core::Value::array();
    for (const Json& element : j) {
      array.push_back(to_serde_value(element));
    }
    return array;
  }
  if (j.is_number_float()) {
    const double x = j.get<double>();
    return std::isfinite(x) ? core::Value(x) : core::Value(nullptr);
  }
  core::Value copy = j;
  return copy;
}

constexpr auto TRAIT_WHEN_WIRE = std::to_array<core::Wire<TraitWhen>>({
    {TraitWhen::Present, "present"},
    {TraitWhen::Absent, "absent"},
});

constexpr auto STYLE_KEY_WIRE = std::to_array<core::Wire<StyleKey>>({
    {StyleKey::Realistic, "realistic"},
    {StyleKey::SemiRealistic, "semi_realistic"},
    {StyleKey::Anime, "anime"},
});

constexpr auto FILTER_TIMING_WIRE = std::to_array<core::Wire<FilterTiming>>({
    {FilterTiming::AfterExtract, "after_extract"},
    {FilterTiming::BeforeExtract, "before_extract"},
});

// The `output_regex` rules, each as `toml` reads a struct.
std::vector<OutputRegexRule> output_regex_rules(const Json* field) {
  std::vector<OutputRegexRule> rules;
  if (field == nullptr) {
    return rules;
  }
  if (!field->is_array()) {
    bad_type(*field, "array");
  }
  for (const Json& rule : *field) {
    rules.push_back(read_toml_struct(rule, [](Fields& fields) {
      return OutputRegexRule{
          .models = fields.required<std::vector<std::string>>("models"),
          .pattern = fields.required<std::string>("pattern"),
          .replacement = fields.defaulted_option<std::string>("replacement"),
      };
    }));
  }
  return rules;
}

std::vector<std::string> non_empty(std::vector<std::string> models) {
  std::erase_if(models, [](const std::string& model) { return model.empty(); });
  return models;
}

constexpr std::string_view PROVIDER_ENTRY_TABLE_FORM_ERROR =
    "[providers] values must be tables — write venice = { chat = \"https://…\" } (and/or "
    "embeddings = \"…\", headers = { … }); the 0.9.3 string form was removed";

} // namespace

// ---------------------------------------------------------------------------------------------
// FallbackSpec

std::vector<std::string> FallbackSpec::into_vec() && {
  if (auto* single = std::get_if<Single>(&value)) {
    std::vector<std::string> ids;
    if (!single->_0.empty()) {
      ids.push_back(std::move(single->_0));
    }
    return ids;
  }
  return non_empty(std::move(std::get<Multiple>(value)._0));
}

void from_json(const Json& j, FallbackSpec& value) {
  if (j.is_string()) {
    value = FallbackSpec{FallbackSpec::Single{j.get<std::string>()}};
  } else if (j.is_array()) {
    value = FallbackSpec{FallbackSpec::Multiple{j.get<std::vector<std::string>>()}};
  } else {
    bad_type(j, "string or array");
  }
}

// ---------------------------------------------------------------------------------------------
// ModelSpec

std::optional<std::string> ModelSpec::select() const {
  if (const auto* fixed = std::get_if<Fixed>(&value)) {
    return fixed->_0.empty() ? std::nullopt : std::optional<std::string>{fixed->_0};
  }
  if (const auto* round_robin = std::get_if<RoundRobin>(&value)) {
    if (round_robin->models.empty()) {
      return std::nullopt;
    }
    const std::size_t i =
        round_robin->cursor->fetch_add(1, std::memory_order_relaxed) % round_robin->models.size();
    return round_robin->models[i];
  }
  const auto& entries = std::get<Weighted>(value)._0;
  if (entries.empty()) {
    return std::nullopt;
  }
  double sum = 0.0;
  for (const auto& entry : entries) {
    sum += entry.second;
  }
  if (!std::isfinite(sum)) {
    throw std::logic_error("UniformSampler::sample_single: range overflow");
  }
  const double position = std::uniform_real_distribution<double>{0.0, sum}(thread_rng());
  return std::string{detail::pick_weighted(entries, position)};
}

void from_json(const Json& j, ModelSpec& value) {
  if (j.is_string()) {
    value = ModelSpec{ModelSpec::Fixed{j.get<std::string>()}};
  } else if (j.is_array()) {
    ModelSpec::RoundRobin round_robin{
        .models = non_empty(j.get<std::vector<std::string>>()),
        .cursor = std::make_shared<std::atomic<std::size_t>>(0),
    };
    value = ModelSpec{std::move(round_robin)};
  } else if (j.is_object()) {
    // Dropped at parse time: a weight that is not finite or not positive (an infinite sum would
    // break the draw). Sorted by id, so that the order of the bands does not depend on the order
    // the table was read in.
    std::vector<std::pair<std::string, double>> entries;
    for (const auto& [id, weight] : j.get<std::map<std::string, double>>()) {
      if (std::isfinite(weight) && weight > 0.0) {
        entries.emplace_back(id, weight);
      }
    }
    value = ModelSpec{ModelSpec::Weighted{std::move(entries)}};
  } else {
    bad_type(j, "string, array or table");
  }
}

// ---------------------------------------------------------------------------------------------
// PromptSpec

std::optional<std::string_view> PromptSpec::as_plain() const& {
  if (const auto* plain = std::get_if<Plain>(&value)) {
    return std::string_view{plain->_0};
  }
  return std::nullopt;
}

std::optional<std::string_view> PromptSpec::select(std::optional<std::string_view> variant) const& {
  if (const auto* plain = std::get_if<Plain>(&value)) {
    return std::string_view{plain->_0};
  }
  if (!variant) {
    return std::nullopt;
  }
  if (const auto* indexed = std::get_if<Indexed>(&value)) {
    const std::optional<std::uint64_t> index = detail::parse_usize(*variant);
    if (!index || *index >= indexed->_0.size()) {
      return std::nullopt;
    }
    return std::string_view{indexed->_0[*index]};
  }
  const auto& keyed = std::get<Keyed>(value)._0;
  const auto found = keyed.find(std::string{*variant});
  if (found == keyed.end()) {
    return std::nullopt;
  }
  return std::string_view{found->second};
}

void from_json(const Json& j, PromptSpec& value) {
  if (j.is_string()) {
    value = PromptSpec{PromptSpec::Plain{j.get<std::string>()}};
  } else if (j.is_array()) {
    value = PromptSpec{PromptSpec::Indexed{j.get<std::vector<std::string>>()}};
  } else if (j.is_object()) {
    value = PromptSpec{PromptSpec::Keyed{j.get<std::map<std::string, std::string>>()}};
  } else {
    bad_type(j, "string, array or table");
  }
}

// ---------------------------------------------------------------------------------------------
// DisplayOverride

std::optional<std::string> DisplayOverride::display(std::string_view actual_model) const {
  if (const auto* flag = std::get_if<Bool>(&value)) {
    return flag->_0 ? std::optional<std::string>{std::string{actual_model}} : std::nullopt;
  }
  if (const auto* fixed = std::get_if<Fixed>(&value)) {
    return fixed->_0.empty() ? std::nullopt : std::optional<std::string>{fixed->_0};
  }
  if (const auto* random = std::get_if<Random>(&value)) {
    if (random->_0.empty()) {
      return std::nullopt;
    }
    const std::size_t i =
        std::uniform_int_distribution<std::size_t>{0, random->_0.size() - 1}(thread_rng());
    return random->_0[i];
  }
  const auto& map = std::get<Map>(value)._0;
  if (const auto found = map.find(std::string{actual_model}); found != map.end()) {
    return found->second;
  }
  if (const auto fallback = map.find("default"); fallback != map.end()) {
    return fallback->second;
  }
  return std::nullopt;
}

void from_json(const Json& j, DisplayOverride& value) {
  if (j.is_boolean()) {
    value = DisplayOverride{DisplayOverride::Bool{j.get<bool>()}};
  } else if (j.is_string()) {
    value = DisplayOverride{DisplayOverride::Fixed{j.get<std::string>()}};
  } else if (j.is_array()) {
    value = DisplayOverride{DisplayOverride::Random{j.get<std::vector<std::string>>()}};
  } else if (j.is_object()) {
    DisplayOverride::Map map{j.get<std::unordered_map<std::string, std::string>>()};
    value = DisplayOverride{std::move(map)};
  } else {
    bad_type(j, "boolean, string, array or table");
  }
}

// ---------------------------------------------------------------------------------------------
// Triggers

void from_json(const Json& j, TraitWhen& value) { toml_enum_from_json(j, value, TRAIT_WHEN_WIRE); }

void to_json(Json& j, TraitWhen value) { core::enum_to_json(j, value, TRAIT_WHEN_WIRE); }

void from_json(const Json& j, TraitPredicate& value) {
  value = read_toml_struct(j, [](Fields& fields) {
    return TraitPredicate{
        .any = fields.defaulted<std::vector<std::string>>("any", {}),
        .when = fields.defaulted<TraitWhen>("when", TraitWhen::Present),
    };
  });
}

void to_json(Json& j, const TraitPredicate& value) {
  j = Json::object();
  j["any"] = value.any;
  Json when;
  to_json(when, value.when);
  j["when"] = std::move(when);
}

bool FiredPredicates::is_empty() const {
  return !random.has_value() && !models.has_value() && !traits.has_value();
}

void to_json(Json& j, const FiredPredicates& value) {
  j = Json::object();
  core::detail::put_optional(j, "random", value.random);
  core::detail::put_optional(j, "models", value.models);
  if (value.traits) {
    Json traits;
    to_json(traits, *value.traits);
    j["traits"] = std::move(traits);
  }
}

namespace {

// `traits_pass`: whether one of the predicate's tags is present (or, for `Absent`, none is).
bool traits_pass(const std::optional<TraitPredicate>& traits,
                 std::span<const std::string_view> tags) {
  if (!traits) {
    return true;
  }
  const bool any_present = std::ranges::any_of(traits->any, [tags](const std::string& wanted) {
    return std::ranges::find(tags, std::string_view{wanted}) != tags.end();
  });
  return traits->when == TraitWhen::Present ? any_present : !any_present;
}

} // namespace

bool OutputFilterTrigger::turn_level_pass(std::optional<double> random_draw,
                                          std::span<const std::string_view> trait_tags) const {
  bool random_ok = true;
  if (random) {
    // A random predicate with no draw is a fail.
    random_ok = random_draw && *random_draw < *random;
  }
  return random_ok && traits_pass(traits, trait_tags);
}

std::optional<FiredPredicates>
OutputFilterTrigger::should_filter(std::string_view model_id,
                                   std::span<const std::string_view> trait_tags,
                                   std::optional<double> random_draw) const {
  if (!turn_level_pass(random_draw, trait_tags)) {
    return std::nullopt;
  }
  if (models && std::ranges::find(*models, model_id) == models->end()) {
    return std::nullopt;
  }
  return FiredPredicates{.random = random, .models = models, .traits = traits};
}

void from_json(const Json& j, OutputFilterTrigger& value) {
  value = read_toml_struct(j, [](Fields& fields) {
    return OutputFilterTrigger{
        .random = fields.defaulted_option<double>("random"),
        .models = fields.defaulted_option<std::vector<std::string>>("models"),
        .traits = fields.defaulted_option<TraitPredicate>("traits"),
    };
  });
}

// ---------------------------------------------------------------------------------------------
// Style presets and timing

void from_json(const Json& j, StyleKey& value) { core::enum_from_json(j, value, STYLE_KEY_WIRE); }

void to_json(Json& j, StyleKey value) { core::enum_to_json(j, value, STYLE_KEY_WIRE); }

std::string_view style_preset(StyleKey key) {
  switch (key) {
  case StyleKey::Realistic:
    return STYLE_REALISTIC;
  case StyleKey::SemiRealistic:
    return STYLE_SEMI_REALISTIC;
  case StyleKey::Anime:
    return STYLE_ANIME;
  }
  throw std::logic_error("unreachable");
}

void from_json(const Json& j, FilterTiming& value) {
  toml_enum_from_json(j, value, FILTER_TIMING_WIRE);
}

// ---------------------------------------------------------------------------------------------
// Blocks

void from_json(const Json& j, TierConfig& value) {
  value = read_toml_struct(j, [](Fields& fields) {
    return TierConfig{
        .model = fields.defaulted_option<ModelSpec>("model"),
        .fallback = fields.defaulted_option<FallbackSpec>("fallback"),
        .allow_traits = fields.defaulted_option<std::vector<std::string>>("allow_traits"),
        .output_filter = fields.defaulted_option<bool>("output_filter"),
        .filter_prompt = fields.defaulted_option<PromptSpec>("filter_prompt"),
        .trigger = fields.defaulted_option<OutputFilterTrigger>("trigger"),
        .timing = fields.defaulted_option<FilterTiming>("timing"),
        .retry_depth = fields.defaulted_option<std::uint32_t>("retry_depth"),
        .model_preset = fields.defaulted_option<std::string>("model_preset"),
    };
  });
}

void from_json(const Json& j, ModelPreset& value) {
  deny_unknown_fields(j, {"model", "fallback"});
  value = read_toml_struct(j, [](Fields& fields) {
    return ModelPreset{
        .model = fields.required<ModelSpec>("model"),
        .fallback = fields.defaulted_option<FallbackSpec>("fallback"),
    };
  });
}

void from_json(const Json& j, DefaultConfig& value) {
  value = read_toml_struct(j, [](Fields& fields) {
    return DefaultConfig{
        .fallback_model = fields.defaulted_option<std::string>("fallback_model"),
        .fallback_temperature = fields.defaulted_option<double>("fallback_temperature"),
        .fallback_max_tokens = fields.defaulted_option<std::uint32_t>("fallback_max_tokens"),
        .ignore_providers = fields.defaulted<std::vector<std::string>>("ignore_providers", {}),
        .provider_sort = fields.defaulted_option<std::string>("provider_sort"),
    };
  });
}

void from_json(const Json& j, BodyRule& value) {
  deny_unknown_fields(j, {"tasks", "params"});
  value = read_toml_struct(j, [](Fields& fields) {
    auto tasks = fields.defaulted_option<std::vector<std::string>>("tasks");
    const Json params = fields.required<Json>("params");
    if (!params.is_object()) {
      bad_type(params, "table");
    }
    std::map<std::string, core::Value> map;
    for (const auto& [key, member] : params.items()) {
      map.emplace(key, to_serde_value(member));
    }
    return BodyRule{.tasks = std::move(tasks), .params = std::move(map)};
  });
}

bool ProviderEntry::is_empty() const {
  return !chat.has_value() && !embeddings.has_value() && !headers.has_value() && !body.has_value();
}

http::HeaderMap ProviderEntry::header_map() const {
  http::HeaderMap map;
  if (!headers) {
    return map;
  }
  for (const auto& [name, value] : *headers) {
    if (http::is_valid_header_name(name) && http::is_valid_header_value(value)) {
      map.insert(name, value);
    }
  }
  return map;
}

void from_json(const Json& j, ProviderEntry& value) {
  if (!j.is_object()) {
    // A scalar, or an array: the shape of a 0.9.3 configuration, or one just as far from a table.
    if (j.is_string() || j.is_boolean() || j.is_number() || j.is_array()) {
      bad_value(j, std::string{PROVIDER_ENTRY_TABLE_FORM_ERROR});
    }
    bad_type(j, "a [providers] entry table");
  }
  deny_unknown_fields(j, {"chat", "embeddings", "headers", "body"});
  value = read_toml_struct(j, [](Fields& fields) {
    return ProviderEntry{
        .chat = fields.defaulted_option<std::string>("chat"),
        .embeddings = fields.defaulted_option<std::string>("embeddings"),
        .headers = fields.defaulted_option<std::map<std::string, std::string>>("headers"),
        .body = fields.defaulted_option<std::vector<BodyRule>>("body"),
    };
  });
}

std::expected<void, std::string>
check_header_pairs(std::string_view scope, const std::map<std::string, std::string>& headers) {
  for (const auto& [name, value] : headers) {
    std::string lower = name;
    std::ranges::transform(lower, lower.begin(), [](char c) {
      return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    if (lower == "authorization" || lower == "content-type") {
      return std::unexpected{std::string{scope} + ": `" + name +
                             "` is engine-owned — the engine sets Authorization from the "
                             "provider's API key and Content-Type from the request body; it "
                             "cannot be overridden"};
    }
    if (!http::is_valid_header_name(name)) {
      return std::unexpected{std::string{scope} + ": `" + name +
                             "` is not a valid HTTP header name"};
    }
    if (!http::is_valid_header_value(value)) {
      return std::unexpected{std::string{scope} + ": value for `" + name +
                             "` is not a valid HTTP header value"};
    }
  }
  return {};
}

void from_json(const Json& j, Tones& value) {
  deny_unknown_fields(j, {"emotional", "focused", "erotic", "mean", "drowsy"});
  value = read_toml_struct(j, [](Fields& fields) {
    return Tones{
        .emotional = fields.defaulted<double>("emotional", 0.0),
        .focused = fields.defaulted<double>("focused", 0.0),
        .erotic = fields.defaulted<double>("erotic", 0.0),
        .mean = fields.defaulted<double>("mean", 0.0),
        .drowsy = fields.defaulted<double>("drowsy", 0.0),
    };
  });
}

void from_json(const Json& j, InputFilterTrigger& value) {
  if (j.is_boolean()) {
    value = InputFilterTrigger{j.get<bool>() ? 1.0 : 0.0};
    return;
  }
  if (!j.is_number()) {
    bad_type(j, "a bool, or a probability number in [0.0, 1.0]");
  }
  // An integer is a float of that value first (`x as f64`).
  const double x =
      j.is_number_float() ? j.get<double>() : static_cast<double>(j.get<std::int64_t>());
  if (!std::isfinite(x) || x < 0.0 || x > 1.0) {
    bad_value(j,
              "input_filter probability must be between 0.0 and 1.0, got " + core::f64_display(x));
  }
  value = InputFilterTrigger{x};
}

void from_json(const Json& j, TaskConfig& value) {
  value = read_toml_struct(j, [](Fields& fields) {
    TaskConfig task;
    task.model = fields.defaulted<ModelSpec>("model", detail::default_model_spec());
    task.model_read = fields.defaulted_option<std::string>("model_read");
    task.model_write = fields.defaulted_option<std::string>("model_write");
    task.temperature = fields.defaulted_option<double>("temperature");
    task.top_p = f32_field(fields, "top_p");
    task.frequency_penalty = f32_field(fields, "frequency_penalty");
    task.presence_penalty = f32_field(fields, "presence_penalty");
    task.repetition_penalty = f32_field(fields, "repetition_penalty");
    task.max_tokens = fields.defaulted_option<std::uint32_t>("max_tokens");
    task.description = fields.defaulted<std::string>("description", {});
    task.fallback = fields.defaulted_option<FallbackSpec>("fallback");
    task.model_preset = fields.defaulted_option<std::string>("model_preset");
    task.allow_traits = fields.defaulted_option<std::vector<std::string>>("allow_traits");
    task.reasoning = fields.defaulted_option<Json>("reasoning");
    task.probability = fields.defaulted_option<double>("probability");
    task.model_name_display_override =
        fields.defaulted_option<DisplayOverride>("model_name_display_override");
    task.output_filter = fields.defaulted_option<bool>("output_filter");
    task.input_filter = fields.defaulted_option<InputFilterTrigger>("input_filter");
    task.output_regex = output_regex_rules(fields.next("output_regex"));
    task.filter_prompt = fields.defaulted_option<PromptSpec>("filter_prompt");
    task.trigger = fields.defaulted_option<OutputFilterTrigger>("trigger");
    task.timing = fields.defaulted_option<FilterTiming>("timing");
    task.retry_depth = fields.defaulted_option<std::uint32_t>("retry_depth");
    task.ghosting = fields.defaulted_option<bool>("ghosting");
    task.timeout_secs = fields.defaulted_option<std::uint64_t>("timeout_secs");
    task.structured_output = fields.defaulted_option<bool>("structured_output");
    task.tiers = fields.defaulted<std::unordered_map<std::string, TierConfig>>("tiers", {});
    task.tts_audio_tags = fields.defaulted_option<bool>("tts_audio_tags");
    task.recall = fields.defaulted_option<bool>("recall");
    task.interval_hours = fields.defaulted_option<std::uint32_t>("interval_hours");
    task.retention_days = fields.defaulted_option<std::uint32_t>("retention_days");
    task.round_secs = fields.defaulted_option<std::uint64_t>("round_secs");
    task.debounce_secs = fields.defaulted_option<std::uint64_t>("debounce_secs");
    task.thread_cooldown_secs = fields.defaulted_option<std::uint64_t>("thread_cooldown_secs");
    task.daily_cap = fields.defaulted_option<std::uint32_t>("daily_cap");
    task.reply_window_secs = fields.defaulted_option<std::uint64_t>("reply_window_secs");
    task.active_window_hours = fields.defaulted_option<std::uint32_t>("active_window_hours");
    task.context_days = fields.defaulted_option<std::uint32_t>("context_days");
    task.tones = fields.defaulted_option<Tones>("tones");
    return task;
  });
}

void from_json(const Json& j, ModelConfig& value) {
  value = read_toml_struct(j, [](Fields& fields) {
    ModelConfig config;
    config.defaults = fields.defaulted<DefaultConfig>("defaults", {});
    config.providers =
        fields.defaulted<std::unordered_map<std::string, ProviderEntry>>("providers", {});
    config.model_presets =
        fields.defaulted<std::unordered_map<std::string, ModelPreset>>("model_presets", {});
    config.tasks = fields.defaulted<std::unordered_map<std::string, TaskConfig>>("tasks", {});
    return config;
  });
}

} // namespace model_config

// ---------------------------------------------------------------------------------------------
// Private items

namespace detail {

model_config::ModelSpec default_model_spec() {
  return model_config::ModelSpec{model_config::ModelSpec::Fixed{""}};
}

std::vector<std::string_view> candidate_ids(const model_config::FallbackSpec& spec) {
  using model_config::FallbackSpec;
  if (const auto* single = std::get_if<FallbackSpec::Single>(&spec.value)) {
    return single->_0.empty() ? std::vector<std::string_view>{}
                              : std::vector<std::string_view>{single->_0};
  }
  std::vector<std::string_view> ids;
  for (const std::string& id : std::get<FallbackSpec::Multiple>(spec.value)._0) {
    if (!id.empty()) {
      ids.emplace_back(id);
    }
  }
  return ids;
}

std::vector<std::string_view> candidate_ids(const model_config::ModelSpec& spec) {
  using model_config::ModelSpec;
  std::vector<std::string_view> ids;
  if (const auto* fixed = std::get_if<ModelSpec::Fixed>(&spec.value)) {
    if (!fixed->_0.empty()) {
      ids.emplace_back(fixed->_0);
    }
  } else if (const auto* round_robin = std::get_if<ModelSpec::RoundRobin>(&spec.value)) {
    ids.assign(round_robin->models.begin(), round_robin->models.end());
  } else {
    for (const auto& entry : std::get<ModelSpec::Weighted>(spec.value)._0) {
      ids.emplace_back(entry.first);
    }
  }
  return ids;
}

model_config::ModelSpec with_own_cursor(const model_config::ModelSpec& spec) {
  using model_config::ModelSpec;
  if (const auto* round_robin = std::get_if<ModelSpec::RoundRobin>(&spec.value)) {
    ModelSpec::RoundRobin copy{
        .models = round_robin->models,
        .cursor = std::make_shared<std::atomic<std::size_t>>(0),
    };
    return ModelSpec{std::move(copy)};
  }
  return spec;
}

std::string_view pick_weighted(std::span<const std::pair<std::string, double>> entries,
                               double position) {
  double acc = 0.0;
  for (const auto& [model, weight] : entries) {
    acc += weight;
    if (position < acc) {
      return model;
    }
  }
  // Reachable when position >= acc: the draw is made over the sum of the weights while this loop
  // adds them one at a time, and the two can round differently, so the last entry takes the
  // remainder.
  if (entries.empty()) {
    throw std::logic_error("caller ensures non-empty");
  }
  const std::pair<std::string, double>* last = entries.data() + (entries.size() - 1);
  return last->first;
}

namespace {

thread_local bool table_reading_active = false;

} // namespace

TableReading::TableReading() : previous_(table_reading_active) { table_reading_active = true; }

TableReading::~TableReading() { table_reading_active = previous_; }

bool TableReading::active() { return table_reading_active; }

std::string plain_or_empty(const model_config::PromptSpec* spec) {
  if (spec == nullptr) {
    return {};
  }
  const std::optional<std::string_view> plain = spec->as_plain();
  return plain ? std::string{*plain} : std::string{};
}

std::expected<void, std::string> check_variant_shape(std::string_view task,
                                                     const model_config::PromptSpec& spec) {
  using model_config::PromptSpec;
  const auto refuse = [task](const std::string& why) {
    return std::unexpected{"[tasks." + std::string{task} + "].filter_prompt " + why +
                           " — eros-engine refuses to boot."};
  };
  if (const auto* indexed = std::get_if<PromptSpec::Indexed>(&spec.value)) {
    if (indexed->_0.empty()) {
      return refuse("is an empty array");
    }
    for (std::size_t i = 0; i < indexed->_0.size(); ++i) {
      if (core::trim(indexed->_0[i]).empty()) {
        return refuse("has a blank entry at index " + std::to_string(i));
      }
    }
    return {};
  }
  if (const auto* keyed = std::get_if<PromptSpec::Keyed>(&spec.value)) {
    if (keyed->_0.empty()) {
      return refuse("is an empty table");
    }
    for (const auto& [key, prompt] : keyed->_0) {
      if (core::trim(key).empty()) {
        return refuse("has a blank key");
      }
      if (core::trim(key) != key) {
        std::string why = "has whitespace-padded key \"";
        why += key;
        why += "\": its trimmed form differs from the raw key, but `select` matches a client's "
               "`image.prompt_variant` exactly — so neither \"";
        why += key;
        why += "\" nor its trimmed form could ever select it";
        return refuse(why);
      }
      if (core::trim(prompt).empty()) {
        return refuse("has a blank value for key \"" + key + "\"");
      }
    }
  }
  return {};
}

std::expected<void, std::string> validate_headers(const model_config::ProviderEntry& provider,
                                                  std::string_view entry) {
  if (!provider.headers) {
    return {};
  }
  const std::string scope = "[providers]." + std::string{entry} + ".headers";
  if (provider.headers->empty()) {
    return std::unexpected{scope + ": table is empty"};
  }
  return model_config::check_header_pairs(scope, *provider.headers);
}

} // namespace detail

} // namespace eros::llm
