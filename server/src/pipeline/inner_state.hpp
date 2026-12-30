// SPDX-License-Identifier: MIT
#pragma once

// How a model's prose about her becomes text another prompt can hold.

#include <string>
#include <string_view>

namespace eros::server::pipeline {

// `sanitize_inner_state` (`pipeline/stream.rs`): `raw` as one line of plain prose. Lines that open
// like a prompt's section header (`[`, `---`, `#`) are dropped, square brackets and control
// characters removed, white space collapsed, and 200 characters kept. Empty means there is nothing
// to say.
std::string sanitize_inner_state(std::string_view raw);

} // namespace eros::server::pipeline
