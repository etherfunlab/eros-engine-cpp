// SPDX-License-Identifier: MIT
// The boot gates and the boot-time products of `model_config.rs` that read `[providers]`: the
// `[providers]` and slug gate, `build_providers` and the `openrouter_*` readers, the gates of the
// removed tasks and the world prompts, `compile_output_regex`, and `voyage_model_generation`.

#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"
#include "serde_json_reader.hpp"
#include "toml_bridge.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/byok.hpp"
#include "eros/llm/provider.hpp"
#include "eros/llm/regex.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::detail {

namespace {

using namespace std::string_view_literals;
using model_config::BodyRule;
using model_config::EmbedRoute;
using model_config::EmbedTarget;
using model_config::ModelConfig;
using model_config::ModelSpec;
using model_config::ProviderEntry;
using model_config::TaskConfig;
using model_config::TierConfig;
using Verdict = std::expected<void, std::string>;

constexpr std::string_view VOYAGE = "voyage";
constexpr std::string_view OPENROUTER = "openrouter";

// One candidate slug of the scan: where it is written, the slug, and whether it is an embedding
// slug (where `@voyage` is legal and routing wants an `embeddings` URL, not a `chat` one).
struct Slug {
  std::string at;
  std::string_view slug;
  bool is_embedding;
};

// `s.to_uppercase()` for the names that reach it: the provider names that pass
// `validate_providers` are `[a-z0-9_]+`.
std::string ascii_upper(std::string_view s) {
  std::string out{s};
  std::ranges::transform(out, out.begin(), [](char c) {
    return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
  });
  return out;
}

// `{:?}` of a `Vec<&str>`: `["a", "b"]`.
std::string debug_list(const std::vector<std::string_view>& items) {
  std::string out = "[";
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i != 0) {
      out += ", ";
    }
    out += debug_str(items[i]);
  }
  return out + "]";
}

// The warning for one `[[providers.*.body]].tasks` entry, in the words upstream logs it in.
void warn_about_task(std::vector<ProviderWarning>& warnings, std::string_view provider,
                     std::string_view task) {
  const auto warning = body_rule_task_warning(task);
  if (!warning) {
    return;
  }
  std::string message =
      *warning == BodyTaskWarning::Unsupported
          ? "[providers] body rule names a task this mechanism does not cover — it will never apply"
          : "[providers] body rule names an unknown task — matching is exact, check for a typo";
  warnings.push_back(ProviderWarning{
      .message = std::move(message),
      .provider = std::string{provider},
      .task = std::string{task},
  });
}

// The checks of one `[providers]` entry: its shape, headers and body rules, in that order.
Verdict check_provider_entry(const ModelConfig& config, const std::string& name,
                             std::vector<ProviderWarning>& warnings) {
  if (name == VOYAGE) {
    return std::unexpected{
        "[providers]: `voyage` is reserved — $VOYAGE_API_KEY already belongs to the built-in "
        "Voyage embeddings client, so a [providers] entry named `voyage` would read the same key. "
        "Pick another name."};
  }
  if (name == byok::AUDIT_LABEL) {
    return std::unexpected{
        "[providers]: `byok` is reserved — it labels bring-your-own-key hops in audit records. "
        "Pick another name."};
  }
  if (name.empty() || !std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
      })) {
    return std::unexpected{
        cat("[providers].", name,
            ": provider names must match [a-z0-9_]+ — the name is uppercased into the "
            "`<NAME>_API_KEY` env var, so use underscores")};
  }
  const ProviderEntry& entry = config.providers.at(name);
  if (entry.is_empty()) {
    return std::unexpected{
        cat("[providers].", name,
            ": entry is empty — declare at least one of `chat = \"<url>\"` or `embeddings = "
            "\"<url>\"` (or `headers` / `body` on the `openrouter` entry)")};
  }
  if (entry.chat && entry.chat->empty()) {
    return std::unexpected{cat("[providers].", name, ".chat: URL is empty")};
  }
  if (entry.embeddings && entry.embeddings->empty()) {
    return std::unexpected{cat("[providers].", name, ".embeddings: URL is empty")};
  }
  if (const auto headers = validate_headers(entry, name); !headers) {
    return headers;
  }

  if (!entry.body) {
    return {};
  }
  if (name != OPENROUTER && !entry.chat) {
    return std::unexpected{
        cat("[providers].", name,
            ": declares body rules but no `chat` URL — body params apply to chat/completions "
            "calls only (the reserved `openrouter` entry may omit `chat`; the built-in URL serves "
            "it)")};
  }
  for (std::size_t i = 0; i < entry.body->size(); ++i) {
    const BodyRule& rule = entry.body->at(i);
    const std::string at = cat("[providers].", name, ".body[", std::to_string(i), "]");
    if (rule.params.empty()) {
      return std::unexpected{cat(at, ".params: table is empty")};
    }
    for (const std::string_view key : {"model", "messages", "stream"}) {
      if (rule.params.contains(std::string{key})) {
        return std::unexpected{cat(at, ".params: `", key,
                                   "` is engine-owned wire structure and cannot be overridden")};
      }
    }
    if (rule.tasks) {
      if (rule.tasks->empty()) {
        return std::unexpected{
            cat(at, ".tasks: empty array — omit the key to mean \"all chat tasks\"")};
      }
      for (const std::string& task : *rule.tasks) {
        warn_about_task(warnings, name, task);
      }
    }
  }
  return {};
}

// Every candidate slug of the config, in the order the scan reads them.
std::vector<Slug> candidate_slugs(const ModelConfig& config) {
  std::vector<Slug> slugs;
  const auto add = [&slugs](std::string at, std::string_view slug, bool is_embedding) {
    slugs.push_back(Slug{.at = std::move(at), .slug = slug, .is_embedding = is_embedding});
  };
  if (config.defaults.fallback_model && !config.defaults.fallback_model->empty()) {
    add("[defaults].fallback_model", *config.defaults.fallback_model, false);
  }
  for (const std::string* name : sorted_names(config.tasks)) {
    const TaskConfig& task = config.tasks.at(*name);
    const bool is_embedding = *name == EMBEDDING_TASK;
    for (const std::string_view id : candidate_ids(task.model)) {
      add(cat("[tasks.", *name, "].model"), id, is_embedding);
    }
    if (task.fallback) {
      for (const std::string_view id : candidate_ids(*task.fallback)) {
        add(cat("[tasks.", *name, "].fallback"), id, is_embedding);
      }
    }
    if (is_embedding) {
      if (task.model_read && !task.model_read->empty()) {
        add("[tasks.embedding].model_read", *task.model_read, true);
      }
      if (task.model_write && !task.model_write->empty()) {
        add("[tasks.embedding].model_write", *task.model_write, true);
      }
    }
    for (const std::string* tier_name : sorted_names(task.tiers)) {
      const TierConfig& tier = task.tiers.at(*tier_name);
      if (tier.model) {
        for (const std::string_view id : candidate_ids(*tier.model)) {
          add(cat("[tasks.", *name, ".tiers.", *tier_name, "].model"), id, false);
        }
      }
      if (tier.fallback) {
        for (const std::string_view id : candidate_ids(*tier.fallback)) {
          add(cat("[tasks.", *name, ".tiers.", *tier_name, "].fallback"), id, false);
        }
      }
    }
  }
  return slugs;
}

// Whether the env value counts as unset: none, or empty.
bool is_unset(const std::optional<std::string>& value) { return !value || value->empty(); }

// The check of one slug: its grammar, that its provider is declared with the URL its traffic needs,
// and that the provider's key is in the environment.
Verdict check_slug(const ModelConfig& config, const Slug& entry, const EnvFn& env) {
  const auto split = provider::split_model_slug(entry.slug);
  if (!split) {
    return std::unexpected{cat(entry.at, ": ", provider::to_string(split.error()))};
  }
  const std::optional<std::string_view>& provider_name = split->second;
  if (!provider_name || *provider_name == OPENROUTER) {
    // The built-in alias is valid wherever a provider suffix is, with no `[providers]` entry and no
    // key check ($OPENROUTER_API_KEY is required for chat unconditionally).
    return {};
  }
  if (*provider_name == VOYAGE) {
    if (entry.is_embedding) {
      return {};
    }
    return std::unexpected{
        cat(entry.at, ": `", entry.slug,
            "` routes to `voyage`, which serves embeddings only — `@voyage` is valid on "
            "[tasks.embedding] model fields and nowhere else")};
  }
  const std::string p{*provider_name};
  const auto found = config.providers.find(p);
  if (found == config.providers.end()) {
    std::vector<std::string_view> declared;
    for (const std::string* name : sorted_names(config.providers)) {
      declared.emplace_back(*name);
    }
    return std::unexpected{
        cat(entry.at, ": `", entry.slug, "` names provider `", p,
            "`, which is not declared in [providers] (declared: ", debug_list(declared),
            "). If the `@` is part of the model id, escape it as `\\@` (in TOML double quotes: "
            "`\"\\\\@\"`).")};
  }
  const ProviderEntry& declared = found->second;
  if (entry.is_embedding && !declared.embeddings) {
    return std::unexpected{cat(entry.at, ": `", entry.slug, "` routes embedding traffic to `", p,
                               "`, but [providers].", p, " declares no `embeddings` URL")};
  }
  if (!entry.is_embedding && !declared.chat) {
    return std::unexpected{cat(entry.at, ": `", entry.slug, "` routes chat traffic to `", p,
                               "`, but [providers].", p, " declares no `chat` URL")};
  }
  const std::string var = ascii_upper(p) + "_API_KEY";
  if (is_unset(env(var))) {
    return std::unexpected{
        cat(entry.at, ": `", entry.slug, "` routes to provider `", p, "` but $", var,
            " is unset or empty — eros-engine refuses to boot rather than fail at request time")};
  }
  return {};
}

// The structure rules of `[tasks.embedding]`.
Verdict check_embedding_task(const TaskConfig& task) {
  const bool model_set = !candidate_ids(task.model).empty();
  const bool has_read = task.model_read.has_value();
  const bool has_write = task.model_write.has_value();
  if (model_set && (has_read || has_write)) {
    return std::unexpected{
        "[tasks.embedding]: `model` and `model_read`/`model_write` are mutually exclusive — "
        "configure one or the other"};
  }
  if (has_read != has_write) {
    return std::unexpected{
        "[tasks.embedding]: `model_read` and `model_write` must appear together (a lone half "
        "would leave the other path on an unspecified model)"};
  }
  if (model_set && !std::holds_alternative<ModelSpec::Fixed>(task.model.value)) {
    return std::unexpected{
        "[tasks.embedding].model must be a single fixed id — round-robin and weighted forms would "
        "interleave incompatible vector spaces"};
  }
  if (task.fallback) {
    return std::unexpected{
        "[tasks.embedding]: `fallback` is not supported — a fallback model would write vectors "
        "the primary cannot compare. Delete the key."};
  }
  if (!task.tiers.empty()) {
    return std::unexpected{
        "[tasks.embedding]: `tiers` are not supported on the embedding task. Delete the block."};
  }
  const std::array<std::pair<std::string_view, const std::optional<std::string>*>, 2> pair = {
      std::pair{"model_read"sv, &task.model_read},
      std::pair{"model_write"sv, &task.model_write},
  };
  for (const auto& [field, slug_ptr] : pair) {
    if (!*slug_ptr) {
      continue;
    }
    const std::string& slug = **slug_ptr;
    const auto split = provider::split_model_slug(slug);
    if (!split) {
      return std::unexpected{
          cat("[tasks.embedding].", field, ": ", provider::to_string(split.error()))};
    }
    const auto& [bare, provider_name] = *split;
    if (provider_name && *provider_name != VOYAGE) {
      return std::unexpected{
          cat("[tasks.embedding].", field, ": `", slug,
              "` — model_read/model_write are Voyage-only (bare id or `@voyage`); other providers "
              "cannot guarantee a shared vector space")};
    }
    const std::optional<double> generation = voyage_model_generation(bare);
    if (!generation || !(*generation >= 4.0)) {
      return std::unexpected{
          cat("[tasks.embedding].", field, ": `", bare,
              "` — the read/write split requires the voyage-4 series or above (a shared vector "
              "space across model sizes); voyage-3.x and domain models refuse to boot rather than "
              "silently write incomparable vectors")};
    }
  }
  return {};
}

} // namespace

std::optional<std::string> env_var(std::string_view name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read while the server boots, as upstream does.
  const char* const value = std::getenv(std::string{name}.c_str());
  if (value == nullptr || !core::is_valid_utf8(value)) {
    return std::nullopt;
  }
  return std::string{value};
}

std::vector<std::string_view> retired_task_notices(const model_config::ModelConfig& config) {
  std::vector<std::string_view> notices;
  for (const auto& [task, notice] : RETIRED_TASKS) {
    if (config.has_task(task)) {
      notices.push_back(notice);
    }
  }
  return notices;
}

std::optional<double> voyage_model_generation(std::string_view bare_id) {
  constexpr std::string_view PREFIX = "voyage-";
  if (!bare_id.starts_with(PREFIX)) {
    return std::nullopt;
  }
  std::string_view segment = bare_id.substr(PREFIX.size());
  segment = segment.substr(0, segment.find('-'));
  // Only digits and dots, checked before parsing: `f64::from_str` also takes `inf`, `nan` and
  // `4e2`, none of which is a version number.
  if (segment.empty() ||
      !std::ranges::all_of(segment, [](char c) { return (c >= '0' && c <= '9') || c == '.'; })) {
    return std::nullopt;
  }
  double n = 0.0;
  // `from_chars` takes the text as a pointer pair, which `segment` has no terminator for.
  const char* const begin = segment.data(); // NOLINT(bugprone-suspicious-stringview-data-usage)
  const char* const end = begin + segment.size();
  const auto parsed = std::from_chars(begin, end, n);
  // The text has to be one number: `4.5.1` stops at the second dot. A number out of the range of
  // a `double` is infinite in Rust, and refused as not finite.
  if (parsed.ec != std::errc{} || parsed.ptr != end) {
    return std::nullopt;
  }
  return n;
}

std::expected<void, std::string> validate_providers_with(const model_config::ModelConfig& config,
                                                         const EnvFn& env,
                                                         std::vector<ProviderWarning>* warnings) {
  std::vector<ProviderWarning> discarded;
  std::vector<ProviderWarning>& log = warnings != nullptr ? *warnings : discarded;

  // 1. The provider table, in name order.
  for (const std::string* name : sorted_names(config.providers)) {
    if (const auto entry = check_provider_entry(config, *name, log); !entry) {
      return entry;
    }
  }

  // Retired task blocks warn here, beside the unknown-task warning above: present, ignored config
  // the operator should clean up.
  for (const std::string_view notice : retired_task_notices(config)) {
    log.push_back(ProviderWarning{.message = std::string{notice}, .provider = {}, .task = {}});
  }

  // 1.5. The removed `[defaults]` keys: they still parse, so that an operator upgrading across the
  // removal gets this message and not a silently dead key.
  if (!config.defaults.ignore_providers.empty() || config.defaults.provider_sort) {
    return std::unexpected{
        "[defaults].ignore_providers / [defaults].provider_sort were removed: provider routing "
        "prefs are now ordinary body params on the reserved `openrouter` entry —\n"
        "[[providers.openrouter.body]]\n"
        "params = { provider = { ignore = [\"<slug>\"], sort = \"price\" } }\n"
        "(bare OpenRouter provider slugs — no @openrouter suffix; add tasks = [\"…\"] to scope "
        "the rule). Delete the [defaults] keys."};
  }

  // 2. The literal scan of every candidate slug.
  for (const Slug& slug : candidate_slugs(config)) {
    if (const auto checked = check_slug(config, slug, env); !checked) {
      return checked;
    }
  }

  // 3. `[tasks.embedding]`.
  if (const TaskConfig* embedding = find_task(config, EMBEDDING_TASK); embedding != nullptr) {
    if (const auto checked = check_embedding_task(*embedding); !checked) {
      return checked;
    }
  }

  // 4. VOYAGE_API_KEY: required iff a Voyage backend is in play.
  const model_config::ResolvedEmbedding resolved = config.resolve_embedding();
  const auto is_voyage = [](const EmbedTarget& target) {
    return std::holds_alternative<EmbedRoute::Voyage>(target.route.value);
  };
  if (is_voyage(resolved.read) || is_voyage(resolved.write)) {
    const std::optional<std::string> key = env("VOYAGE_API_KEY");
    if (!key || core::trim(*key).empty()) {
      return std::unexpected{
          "VOYAGE_API_KEY is unset or empty but the embedding config resolves to the built-in "
          "Voyage client — eros-engine refuses to boot rather than silently disable embeddings"};
    }
  }
  return {};
}

std::unordered_map<std::string, provider::ProviderEndpoint>
build_providers_with(const model_config::ModelConfig& config, const EnvFn& env) {
  std::unordered_map<std::string, provider::ProviderEndpoint> endpoints;
  for (const auto& [name, entry] : config.providers) {
    if (!entry.chat) {
      continue;
    }
    endpoints.emplace(name,
                      provider::ProviderEndpoint{
                          .base_url = *entry.chat,
                          .api_key = env(ascii_upper(name) + "_API_KEY").value_or(std::string{}),
                          .headers = entry.header_map(),
                          .body_rules = entry.body.value_or(std::vector<BodyRule>{}),
                      });
  }
  return endpoints;
}

} // namespace eros::llm::detail

namespace eros::llm::model_config {

std::expected<void, std::string> ModelConfig::validate_providers() const {
  return detail::validate_providers_with(*this, detail::env_var, nullptr);
}

std::unordered_map<std::string, provider::ProviderEndpoint> ModelConfig::build_providers() const {
  return detail::build_providers_with(*this, detail::env_var);
}

namespace {

// The reserved `[providers].openrouter` entry, null when it is not declared.
const ProviderEntry* openrouter_entry(const ModelConfig& config) {
  const auto found = config.providers.find("openrouter");
  return found == config.providers.end() ? nullptr : &found->second;
}

} // namespace

std::optional<std::string> ModelConfig::openrouter_chat_url() const {
  const ProviderEntry* entry = openrouter_entry(*this);
  return entry != nullptr ? entry->chat : std::nullopt;
}

http::HeaderMap ModelConfig::openrouter_header_map() const {
  const ProviderEntry* entry = openrouter_entry(*this);
  return entry != nullptr ? entry->header_map() : http::HeaderMap{};
}

std::vector<BodyRule> ModelConfig::openrouter_body_rules() const {
  const ProviderEntry* entry = openrouter_entry(*this);
  return entry != nullptr ? entry->body.value_or(std::vector<BodyRule>{}) : std::vector<BodyRule>{};
}

std::expected<void, std::string> ModelConfig::validate_removed_tasks() const {
  if (has_task("chat_image_generation")) {
    return std::unexpected{
        "[tasks.chat_image_generation] was removed: the engine no longer draws images. The chat "
        "stream emits an `image_request` frame and the consumer calls its own image vendor; the "
        "draw endpoint POST /comp/chat/{session_id}/image/stream is gone. Delete this block."};
  }
  // `[tasks.*].reasoning` still parses, so that an operator upgrading across the removal gets this
  // message and not a silently dead key. It is refused in every shape, blank included.
  for (const std::string* task : detail::sorted_names(tasks)) {
    const TaskConfig& block = tasks.at(*task);
    if (!block.reasoning) {
      continue;
    }
    const core::Json& value = *block.reasoning;
    // Echo the operator's own object so that following the message keeps the behaviour; a value
    // that is not a table has no rule equivalent, so the common case stands in.
    std::string rule_value = "{ enabled = false }";
    if (value.is_object() && !value.empty() && !detail::is_toml_datetime(value)) {
      std::vector<std::pair<std::string_view, const core::Json*>> fields;
      for (const auto& [key, member] : value.items()) {
        fields.emplace_back(key, &member);
      }
      std::ranges::sort(fields, {}, &std::pair<std::string_view, const core::Json*>::first);
      std::string joined;
      for (const auto& [key, member] : fields) {
        if (!joined.empty()) {
          joined += ", ";
        }
        joined += detail::cat(key, " = ", detail::toml_value_text(*member));
      }
      rule_value = detail::cat("{ ", joined, " }");
    }
    return std::unexpected{detail::cat(
        "[tasks.", *task,
        "].reasoning was removed: reasoning control is an ordinary body param on the provider "
        "entry —\n[[providers.openrouter.body]]\ntasks  = [\"",
        *task, "\"]\nparams = { reasoning = ", rule_value,
        " }\n(omit `tasks` to apply it to every task on that provider). Delete the [tasks.*] "
        "key.")};
  }
  return {};
}

std::expected<void, std::string> ModelConfig::validate_world_prompts(bool include_town,
                                                                     bool include_stories) const {
  std::vector<std::pair<std::string_view, bool>> checks;
  checks.emplace_back("world_director", !resolve_world_director());
  if (include_town) {
    checks.emplace_back("world_comment", !resolve_world_comment());
    checks.emplace_back("world_reply", !resolve_world_reply());
  }
  if (include_stories) {
    checks.emplace_back("world_stories_director", !resolve_world_stories_director());
  }
  for (const auto& [name, unresolved] : checks) {
    if (has_task(name) && unresolved) {
      return std::unexpected{detail::cat(
          "[tasks.", name,
          "] is present but its filter_prompt is unset — eros-engine refuses to boot. Set a "
          "filter_prompt, or remove the [tasks.",
          name, "] section to disable it.")};
    }
  }
  return {};
}

std::expected<std::vector<CompiledRegexRule>, std::string>
ModelConfig::compile_output_regex() const {
  const TaskConfig* task = detail::find_task(*this, "chat_companion");
  std::vector<CompiledRegexRule> out;
  if (task == nullptr) {
    return out;
  }
  out.reserve(task->output_regex.size());
  for (std::size_t i = 0; i < task->output_regex.size(); ++i) {
    const OutputRegexRule& rule = task->output_regex[i];
    auto compiled = regex::Regex::compile(rule.pattern);
    if (!compiled) {
      return std::unexpected{detail::cat("[tasks.chat_companion].output_regex[", std::to_string(i),
                                         "]: invalid pattern ", detail::debug_str(rule.pattern),
                                         ": ", regex::to_string(compiled.error()))};
    }
    out.push_back(CompiledRegexRule{
        .models = rule.models,
        .regex = std::move(*compiled),
        .replacement = rule.replacement.value_or(std::string{}),
    });
  }
  return out;
}

} // namespace eros::llm::model_config
