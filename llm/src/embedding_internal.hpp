// SPDX-License-Identifier: MIT
#pragma once

// The crate-private view of the embedding router that upstream's own tests use (the router built
// from two Voyage clients, `read_is_voyage`, `write_is_voyage`, `read_url`). Only the library's
// tests include it.

#include "eros/llm/embedding.hpp"
#include "eros/llm/voyage.hpp"

#include <optional>
#include <string>

namespace eros::llm::detail {

struct EmbeddingProbe {
  // `EmbeddingRouter { read, write }` over two Voyage clients.
  static embedding::EmbeddingRouter with_voyage(voyage::VoyageClient read,
                                                voyage::VoyageClient write);
  static bool read_is_voyage(const embedding::EmbeddingRouter& router);
  static bool write_is_voyage(const embedding::EmbeddingRouter& router);
  // The URL of the read backend when it is OpenRouter-compatible.
  static std::optional<std::string> read_url(const embedding::EmbeddingRouter& router);
};

} // namespace eros::llm::detail
