// SPDX-License-Identifier: MIT
#pragma once

// The OpenAPI document. This implementation generates none of its own: it carries upstream's
// `crates/eros-engine-server/openapi.json`, which is what upstream's `print-openapi` prints, and
// replaces the fields that name the implementation.

#include <string>
#include <string_view>

namespace eros::server::openapi {

// The carried file, byte for byte, embedded when the executable is built.
std::string_view carried_document();

// What `print-openapi` prints: the carried document with `info.title`, `info.version` and
// `info.license` naming this implementation, every other byte as carried, the final new line
// included.
std::string printed_document();

} // namespace eros::server::openapi
