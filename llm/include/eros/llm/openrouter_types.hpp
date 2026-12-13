// SPDX-License-Identifier: MIT
#pragma once

// The part of the OpenRouter module that needs no network: the reply cleaner.

#include <string>
#include <string_view>

namespace eros::llm::openrouter {

// Strips a leading markdown fence (and its language tag), then surrounding `"` and `「`/`」`, so a
// plain-text model output is preserved verbatim.
std::string clean_response(std::string_view raw);

} // namespace eros::llm::openrouter
