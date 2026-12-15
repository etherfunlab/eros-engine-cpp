// SPDX-License-Identifier: MIT
#pragma once

// The persona files `seed-personas` reads: upstream's `PersonaFile`, read as `toml` 0.8.23 reads
// it through serde.

#include "eros/core/persona.hpp"

#include <expected>
#include <string>
#include <string_view>

namespace eros::server::personas {

// `toml::from_str::<PersonaFile>(text)`, as the genome it seeds (with no id): `name` and
// `system_prompt` are required strings, `tip_personality` an optional string, `art_metadata` any
// value, `null` when absent; other keys are ignored. The error is the text of the first problem:
// the TOML parser's, or serde's `missing field` or `invalid type` message and a new line.
std::expected<core::PersonaGenome, std::string> parse_persona(std::string_view text);

} // namespace eros::server::personas
