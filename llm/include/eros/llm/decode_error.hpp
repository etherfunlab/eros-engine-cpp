// SPDX-License-Identifier: MIT
#pragma once

// A JSON decode failure as serde_json 1.0.151 reports it: the message (an `ErrorCode`'s text, or
// serde's wording of a data error) and the position of the byte that ended the decode.

#include <cstddef>
#include <string>

namespace eros::llm {

struct DecodeError {
  std::string message;
  // 1-based; 0 when the error has no position.
  std::size_t line = 0;
  // The number of bytes between the start of the line and the position.
  std::size_t column = 0;

  bool operator==(const DecodeError&) const = default;
};

// serde_json's Display: `<message> at line <line> column <column>`, or the message alone when the
// error has no position.
inline std::string to_string(const DecodeError& error) {
  if (error.line == 0) {
    return error.message;
  }
  return error.message + " at line " + std::to_string(error.line) + " column " +
         std::to_string(error.column);
}

} // namespace eros::llm
