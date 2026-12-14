// SPDX-License-Identifier: MIT
#pragma once

// Reading the input of a `model_config` golden case: the config it names, and the plain fields of
// a resolved struct given in its golden form. The Rust side is `config_of` in
// `tools/llm-golden/src/ops/model_config_resolve.rs` and the readers of
// `tools/llm-golden/src/ops/model_config_types.rs`.

#include "eros/core/json.hpp"
#include "eros/llm/model_config.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::testing {

// The lines of the file `{"file", "marker"}` names, from the line that holds `marker` on, as long
// as they start with `#`, each without that `#`: the commented-out block of an example file.
inline std::string example_block(const core::Value& block) {
  const std::filesystem::path path{block.at("file").get_ref<const std::string&>()};
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    throw std::invalid_argument("the example file does not read: " + path.string());
  }
  const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  const std::size_t start = text.find(block.at("marker").get_ref<const std::string&>());
  if (start == std::string::npos) {
    throw std::invalid_argument("the example block is not there");
  }
  std::string uncommented;
  for (std::size_t at = start; at < text.size();) {
    const std::size_t newline = text.find('\n', at);
    const std::size_t end = newline == std::string::npos ? text.size() : newline;
    std::string_view line{text.data() + at, end - at};
    if (line.ends_with('\r')) {
      line.remove_suffix(1);
    }
    if (!line.starts_with('#')) {
      break;
    }
    uncommented.append(line.substr(1));
    uncommented += '\n';
    at = end + 1;
  }
  return uncommented;
}

// The config the input names, which has to load: `toml`, `example_block`, `file` or `dir`.
inline model_config::ModelConfig config_of(const core::Value& input) {
  const auto path_at = [&input](const char* name) {
    return std::filesystem::path{input.at(name).get_ref<const std::string&>()};
  };
  std::optional<std::expected<model_config::ModelConfig, LlmError>> loaded;
  if (input.contains("toml")) {
    loaded =
        model_config::ModelConfig::from_toml_str(input.at("toml").get_ref<const std::string&>());
  } else if (input.contains("example_block")) {
    loaded = model_config::ModelConfig::from_toml_str(example_block(input.at("example_block")));
  } else if (input.contains("file")) {
    loaded = model_config::ModelConfig::from_toml_file(path_at("file"));
  } else if (input.contains("dir")) {
    loaded = model_config::ModelConfig::from_toml_dir(path_at("dir"));
  } else {
    throw std::invalid_argument("the input takes `toml`, `example_block`, `file` or `dir`");
  }
  if (!*loaded) {
    throw std::invalid_argument("the config does not load: " + to_string(loaded->error()));
  }
  return std::move(**loaded);
}

inline std::string str_of(const core::Value& input, const char* name) {
  return input.contains(name) && input.at(name).is_string() ? input.at(name).get<std::string>()
                                                            : std::string{};
}

inline std::uint32_t u32_of(const core::Value& input, const char* name) {
  return input.contains(name) && input.at(name).is_number_unsigned()
             ? input.at(name).get<std::uint32_t>()
             : 0U;
}

inline std::uint64_t u64_of(const core::Value& input, const char* name) {
  return input.contains(name) && input.at(name).is_number_unsigned()
             ? input.at(name).get<std::uint64_t>()
             : 0U;
}

inline double f64_of(const core::Value& input, const char* name) {
  return input.contains(name) && input.at(name).is_number() ? input.at(name).get<double>() : 0.0;
}

inline bool bool_of(const core::Value& input, const char* name) {
  return input.contains(name) && input.at(name).is_boolean() && input.at(name).get<bool>();
}

inline std::vector<std::string> strings_of(const core::Value& value) {
  std::vector<std::string> strings;
  if (value.is_array()) {
    for (const core::Value& item : value) {
      if (item.is_string()) {
        strings.push_back(item.get<std::string>());
      }
    }
  }
  return strings;
}

inline model_config::Sampling sampling_of(const core::Value& value) {
  const auto knob = [&value](const char* name) -> std::optional<float> {
    if (value.is_object() && value.contains(name) && value.at(name).is_number()) {
      return static_cast<float>(value.at(name).get<double>());
    }
    return std::nullopt;
  };
  return model_config::Sampling{
      .top_p = knob("top_p"),
      .frequency_penalty = knob("frequency_penalty"),
      .presence_penalty = knob("presence_penalty"),
      .repetition_penalty = knob("repetition_penalty"),
  };
}

// `{"secs", "nanos"}` as a duration.
inline std::chrono::nanoseconds duration_of(const core::Value& value) {
  return std::chrono::seconds(static_cast<std::int64_t>(u64_of(value, "secs"))) +
         std::chrono::nanoseconds(static_cast<std::int64_t>(u64_of(value, "nanos")));
}

} // namespace eros::llm::testing
