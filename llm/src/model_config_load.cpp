// SPDX-License-Identifier: MIT
#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"
#include "toml_bridge.hpp"

#include "eros/core/debug_str.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/error.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::model_config {

namespace {

// The message of an error from reading the config's types, without the `[json.exception.…] ` tag
// the JSON library puts in front of it.
std::string read_error_message(const core::Json::exception& e) {
  constexpr std::string_view TAG = "[json.exception.";
  std::string_view text = e.what();
  if (const auto end = text.find("] "); text.starts_with(TAG) && end != std::string_view::npos) {
    text.remove_prefix(end + 2);
  }
  return std::string{text};
}

// Rust's `{:?}` of a list of strings: `["a", "b"]`.
std::string debug_names(const std::vector<std::string>& names) {
  std::string text = "[";
  for (const std::string& name : names) {
    if (text.size() > 1) {
      text += ", ";
    }
    text += core::json::debug_str(name);
  }
  return text + "]";
}

// What a block that names a preset gets: a copy of the preset's `model`, counting on its own, and
// its `fallback`.
struct Expansion {
  ModelSpec model;
  std::optional<FallbackSpec> fallback;
};

// The expansion of `block`, which names `name`; `own` says that the block writes `model` or
// `fallback` itself, which a preset does not combine with.
std::expected<Expansion, std::string>
lookup(const std::unordered_map<std::string, ModelPreset>& presets,
       const std::vector<std::string>& preset_names, const std::string& block,
       const std::string& name, bool own) {
  if (own) {
    return std::unexpected{block + ": model_preset `" + name +
                           "` cannot be combined with the block's own `model` or `fallback` — a "
                           "block either names a preset or writes its own"};
  }
  const auto found = presets.find(name);
  if (found == presets.end()) {
    return std::unexpected{
        block + ": model_preset `" + name +
        "` is not defined in [model_presets] (defined: " + debug_names(preset_names) + ")"};
  }
  return Expansion{
      .model = detail::with_own_cursor(found->second.model),
      .fallback = found->second.fallback,
  };
}

// An empty `model` is the same as an absent one, as in `resolve`.
bool writes_model(const ModelSpec& model) { return !detail::candidate_ids(model).empty(); }

std::vector<std::string> sorted_keys(const auto& map) {
  std::vector<std::string> names;
  names.reserve(map.size());
  for (const auto& entry : map) {
    names.push_back(entry.first);
  }
  std::ranges::sort(names);
  return names;
}

LlmError config_error(std::string text) { return LlmError{LlmError::Config{std::move(text)}}; }

// The section `section` (`defaults`, `tasks.x`), which `file_name` gives after `previous` did.
LlmError duplicate_error(const std::string& section, const std::string& file_name,
                         const std::string& previous) {
  std::string text = "model_config merge failed: [";
  text += section;
  text += "] in ";
  text += file_name;
  text += " already defined in ";
  text += previous;
  return config_error(std::move(text));
}

// An operating-system error as Rust's `io::Error` writes it: `<message> (os error <code>)`.
std::string os_error_text(int code) {
  std::string text = std::generic_category().message(code);
  text += " (os error ";
  text += std::to_string(code);
  text += ')';
  return text;
}

// `std::fs::read_to_string`: the whole file, or the text of its I/O error. A file that is not UTF-8
// is Rust's `InvalidData` error.
std::expected<std::string, std::string> read_to_string(const std::filesystem::path& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return std::unexpected{os_error_text(errno)};
  }
  std::string text;
  std::array<char, 8192> buffer{};
  for (;;) {
    const ssize_t count = ::read(fd, buffer.data(), buffer.size());
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      const int code = errno;
      ::close(fd);
      return std::unexpected{os_error_text(code)};
    }
    if (count == 0) {
      break;
    }
    text.append(buffer.data(), static_cast<std::size_t>(count));
  }
  ::close(fd);
  if (!core::is_valid_utf8(text)) {
    return std::unexpected{std::string{"stream did not contain valid UTF-8"}};
  }
  return text;
}

// `std::env::var(name).ok()`: the value when the variable is set to text that is UTF-8.
std::optional<std::string> env_text(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr || !core::is_valid_utf8(value)) {
    return std::nullopt;
  }
  return std::string{value};
}

// Whether `value` is a TOML date-time, which `parse_toml` writes as an object of its one marker key
// and which is not a table.
bool is_date_time(const core::Json& value) {
  return value.is_object() && value.size() == 1 && value.contains("$__toml_private_datetime");
}

// `value` with every date-time turned into its text: the `Value` deserializer a merged
// `toml::Table` is read through gives a date-time as a string.
void date_times_to_strings(core::Json& value) {
  if (is_date_time(value)) {
    core::Json text = std::move(value.begin().value());
    value = std::move(text);
  } else if (value.is_object() || value.is_array()) {
    for (core::Json& member : value) {
      date_times_to_strings(member);
    }
  }
}

// The keys of the table `table`, in byte order, which is how `toml::Table` iterates.
std::vector<std::string> table_keys(const core::Json& table) {
  std::vector<std::string> keys;
  keys.reserve(table.size());
  for (const auto& entry : table.items()) {
    keys.push_back(entry.key());
  }
  std::ranges::sort(keys);
  return keys;
}

} // namespace

std::expected<ConfigSource, LlmError> resolve_config_source(std::optional<std::string> path,
                                                            std::optional<std::string> dir) {
  if (path && path->empty()) {
    path.reset();
  }
  if (dir && dir->empty()) {
    dir.reset();
  }
  if (path && dir) {
    return std::unexpected{config_error(
        "MODEL_CONFIG_PATH and MODEL_CONFIG_DIR are mutually exclusive; set only one")};
  }
  if (dir) {
    return ConfigSource{ConfigSource::Dir{std::move(*dir)}};
  }
  if (path) {
    return ConfigSource{ConfigSource::File{std::move(*path)}};
  }
  return ConfigSource{ConfigSource::File{"examples/model_config.toml"}};
}

std::expected<ModelConfig, LlmError> ModelConfig::from_toml_str(std::string_view text) {
  const std::expected<core::Json, std::string> document = detail::parse_toml(text);
  if (!document) {
    return std::unexpected{LlmError{LlmError::TomlDecode{document.error()}}};
  }
  ModelConfig config;
  try {
    config = document->get<ModelConfig>();
  } catch (const core::Json::exception& e) {
    return std::unexpected{LlmError{LlmError::TomlDecode{read_error_message(e) + "\n"}}};
  }
  if (auto expanded = config.expand_presets(); !expanded) {
    return std::unexpected{LlmError{LlmError::Config{std::move(expanded.error())}}};
  }
  return config;
}

std::expected<ModelConfig, LlmError>
ModelConfig::from_toml_file(const std::filesystem::path& path) {
  const auto text = read_to_string(path);
  if (!text) {
    return std::unexpected{
        config_error("model_config read failed: " + path.string() + ": " + text.error())};
  }
  auto config = from_toml_str(*text);
  if (!config) {
    return std::unexpected{config_error("model_config parse failed: " + path.string() + ": " +
                                        to_string(config.error()))};
  }
  return config;
}

std::expected<ModelConfig, LlmError> ModelConfig::from_toml_dir(const std::filesystem::path& dir) {
  namespace fs = std::filesystem;
  const auto dir_error = [&dir](const std::error_code& code) {
    return std::unexpected{config_error("model_config dir read failed: " + dir.string() + ": " +
                                        os_error_text(code.value()))};
  };
  std::error_code code;
  std::vector<std::string> file_names;
  fs::directory_iterator entries{dir, code};
  if (code) {
    return dir_error(code);
  }
  for (; entries != fs::directory_iterator{}; entries.increment(code)) {
    const std::string name = entries->path().filename().string();
    std::error_code ignored;
    if (!fs::is_regular_file(entries->path(), ignored) || name.starts_with('.') ||
        !name.ends_with(".toml")) {
      continue;
    }
    file_names.push_back(name);
  }
  if (code) {
    return dir_error(code);
  }
  std::ranges::sort(file_names);
  if (file_names.empty()) {
    return std::unexpected{
        config_error("model_config dir contains no .toml files: " + dir.string())};
  }

  core::Json merged = core::Json::object();
  // Which file first defined each top-level key (or `tasks.<name>`), so that a duplicate names
  // both.
  std::unordered_map<std::string, std::string> owners;
  for (const std::string& file_name : file_names) {
    const fs::path file = dir / file_name;
    const auto text = read_to_string(file);
    if (!text) {
      return std::unexpected{
          config_error("model_config read failed: " + file.string() + ": " + text.error())};
    }
    auto table = detail::parse_toml(*text);
    if (!table) {
      return std::unexpected{
          config_error("model_config parse failed: " + file_name + ": " + table.error())};
    }
    // `toml::Table` iterates in key byte order, so the first error is the same on every run.
    for (const std::string& key : table_keys(*table)) {
      core::Json& value = (*table)[key];
      if (key == "tasks") {
        if (!value.is_object() || is_date_time(value)) {
          return std::unexpected{config_error("model_config merge failed: `tasks` in " + file_name +
                                              " is not a table")};
        }
        if (!merged.contains("tasks")) {
          merged["tasks"] = core::Json::object();
        }
        core::Json& merged_tasks = merged["tasks"];
        for (const std::string& task_name : table_keys(value)) {
          const std::string owner_key = "tasks." + task_name;
          if (const auto previous = owners.find(owner_key); previous != owners.end()) {
            return std::unexpected{
                duplicate_error("tasks." + task_name, file_name, previous->second)};
          }
          owners.emplace(owner_key, file_name);
          merged_tasks[task_name] = std::move(value[task_name]);
        }
      } else {
        if (const auto previous = owners.find(key); previous != owners.end()) {
          return std::unexpected{duplicate_error(key, file_name, previous->second)};
        }
        owners.emplace(key, file_name);
        merged[key] = std::move(value);
      }
    }
  }

  // The merged table is read through `toml::Table`'s own deserializer, not the document's.
  date_times_to_strings(merged);
  ModelConfig config;
  try {
    const detail::TableReading table_reading;
    config = merged.get<ModelConfig>();
  } catch (const core::Json::exception& e) {
    return std::unexpected{
        config_error("model_config deserialize failed after merge: " + read_error_message(e))};
  }
  if (auto expanded = config.expand_presets(); !expanded) {
    return std::unexpected{config_error(std::move(expanded.error()))};
  }
  return config;
}

std::expected<std::shared_ptr<const ModelConfig>, LlmError> ModelConfig::load() {
  const auto source =
      resolve_config_source(env_text("MODEL_CONFIG_PATH"), env_text("MODEL_CONFIG_DIR"));
  if (!source) {
    return std::unexpected{source.error()};
  }
  const auto* file = std::get_if<ConfigSource::File>(&source->value);
  auto config =
      file != nullptr
          ? from_toml_file(std::filesystem::path{file->_0})
          : from_toml_dir(std::filesystem::path{std::get<ConfigSource::Dir>(source->value)._0});
  if (!config) {
    return std::unexpected{std::move(config.error())};
  }
  return std::make_shared<const ModelConfig>(std::move(*config));
}

std::expected<void, std::string> ModelConfig::expand_presets() {
  const std::vector<std::string> preset_names = sorted_keys(model_presets);
  for (const std::string& name : preset_names) {
    if (detail::candidate_ids(model_presets.at(name).model).empty()) {
      return std::unexpected{"[model_presets." + name + "]: `model` must name at least one model"};
    }
  }
  if (const auto embedding = tasks.find("embedding");
      embedding != tasks.end() && embedding->second.model_preset) {
    return std::unexpected{"[tasks.embedding]: model_preset `" + *embedding->second.model_preset +
                           "` is not supported — the embedding model is a read/write pair and "
                           "takes no fallback"};
  }

  // Sorted walk, so that the first error is the same on every boot.
  for (const std::string& name : sorted_keys(tasks)) {
    TaskConfig& task = tasks.at(name);
    if (task.model_preset) {
      const bool own = writes_model(task.model) || task.fallback.has_value();
      auto expansion =
          lookup(model_presets, preset_names, "[tasks." + name + "]", *task.model_preset, own);
      if (!expansion) {
        return std::unexpected{std::move(expansion.error())};
      }
      task.model = std::move(expansion->model);
      task.fallback = std::move(expansion->fallback);
      task.model_preset.reset();
    }
    for (const std::string& tier_name : sorted_keys(task.tiers)) {
      TierConfig& tier = task.tiers.at(tier_name);
      if (!tier.model_preset) {
        continue;
      }
      const bool own = (tier.model && writes_model(*tier.model)) || tier.fallback.has_value();
      std::string block = "[tasks.";
      block += name;
      block += ".tiers.";
      block += tier_name;
      block += ']';
      auto expansion = lookup(model_presets, preset_names, block, *tier.model_preset, own);
      if (!expansion) {
        return std::unexpected{std::move(expansion.error())};
      }
      tier.model = std::move(expansion->model);
      tier.fallback = std::move(expansion->fallback);
      tier.model_preset.reset();
    }
  }
  return {};
}

} // namespace eros::llm::model_config
