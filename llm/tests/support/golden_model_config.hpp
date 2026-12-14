// SPDX-License-Identifier: MIT
#pragma once

// The golden JSON of the `model_config` types, built the way
// `tools/llm-golden/src/ops/model_config_types.rs` builds it: a struct is an object with the Rust
// field names, none is `null`, a data enum is `{"Variant": payload}`, a fieldless enum its serde
// string, a float `golden_f64` (`golden_f32` for an `f32`), a map an object with sorted keys, a
// round-robin cursor is left out.

#include "eros/core/json.hpp"
#include "eros/llm/model_config.hpp"

namespace eros::llm::testing {

// A parsed TOML document (or a `reasoning` value) as `dep_toml::value_json` writes it.
core::Value golden_toml(const core::Json& json);

core::Value golden(const model_config::FallbackSpec& spec);
core::Value golden(const model_config::ModelSpec& spec);
core::Value golden(const model_config::PromptSpec& spec);
core::Value golden(const model_config::DisplayOverride& spec);
core::Value golden(const model_config::OutputFilterTrigger& trigger);
core::Value golden(model_config::FilterTiming timing);
core::Value golden(const model_config::Sampling& sampling);
core::Value golden(const model_config::TierConfig& tier);
core::Value golden(const model_config::ModelPreset& preset);
core::Value golden(const model_config::DefaultConfig& defaults);
core::Value golden(const model_config::BodyRule& rule);
core::Value golden(const model_config::ProviderEntry& entry);
core::Value golden(const model_config::InputFilterTrigger& trigger);
core::Value golden(const model_config::Tones& tones);
core::Value golden(const model_config::TaskConfig& task);
core::Value golden(const model_config::ModelConfig& config);
core::Value golden(const model_config::ResolvedModel& resolved);
core::Value golden(const model_config::ResolvedOutputFilter& resolved);
core::Value golden(const model_config::ResolvedInputFilter& resolved);
core::Value golden(const model_config::ResolvedVision& resolved);
core::Value golden(const model_config::ResolvedVoice& resolved);
core::Value golden(const model_config::ResolvedSpeech& resolved);
core::Value golden(const model_config::ResolvedVideoPromptCompose& resolved);
core::Value golden(const model_config::ResolvedImagePromptCompose& resolved);
core::Value golden(const model_config::ResolvedPde& resolved);
core::Value golden(const model_config::ResolvedGroupDirector& resolved);
core::Value golden(const model_config::ResolvedProductQa& resolved);
core::Value golden(const model_config::ResolvedWardrobe& resolved);
core::Value golden(const model_config::ResolvedReaction& resolved);
core::Value golden(const model_config::ResolvedScene& resolved);
core::Value golden(const model_config::ResolvedExtract& resolved);
core::Value golden(const model_config::ResolvedWorldDirector& resolved);
core::Value golden(const model_config::ResolvedWorldComment& resolved);
core::Value golden(const model_config::ResolvedWorldReply& resolved);
core::Value golden(const model_config::ResolvedWorldStories& resolved);
core::Value golden(const model_config::EmbedTarget& target);
core::Value golden(const model_config::ResolvedEmbedding& resolved);

} // namespace eros::llm::testing
