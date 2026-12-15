// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace eros::store::detail {

// One migration file as the build embeds it; `embedded_files` is defined by the generated source.
struct EmbeddedFile {
  std::int64_t version;
  const char* description;
  const unsigned char* sql;
  std::size_t size;
  bool no_tx;
};

std::span<const EmbeddedFile> embedded_files();

} // namespace eros::store::detail
