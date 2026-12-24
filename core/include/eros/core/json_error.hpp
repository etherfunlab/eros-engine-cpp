// SPDX-License-Identifier: MIT
#pragma once

// A JSON decode failure as serde_json 1.0.151 reports it, apart from the reader that raises it.

#include <cstddef>
#include <cstdint>
#include <string>

namespace eros::core::json {

// serde_json's `Error::classify`: what kind of input the error stops at. axum's `Json` answers
// `Data` with 422 and the other two with 400.
enum class Category : std::uint8_t {
  // Not well-formed JSON.
  Syntax,
  // The input ended inside a value.
  Eof,
  // Well-formed JSON that the target type refuses, or an error the type raised itself.
  Data,
};

// The message (an `ErrorCode`'s text, or serde's wording of a data error), the position of the
// byte that ended the decode, and the error's category.
struct DecodeError {
  std::string message;
  // 1-based; 0 when the error has no position.
  std::size_t line = 0;
  // The number of bytes between the start of the line and the position.
  std::size_t column = 0;
  Category category = Category::Data;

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

} // namespace eros::core::json
