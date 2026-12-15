// SPDX-License-Identifier: MIT
#pragma once

#include "eros/core/json.hpp"

#include <string>

namespace eros::core {

// `dump()` of a deep copy whose object keys are sorted, recursively, by their bytes.
std::string sorted_dump(const Json& value);

} // namespace eros::core
