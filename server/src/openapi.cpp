// SPDX-License-Identifier: MIT
#include "openapi.hpp"

#include "eros/core/json_write.hpp"
#include "eros/server/build_info.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

namespace eros::server::openapi {

namespace {

// Replaces the value on the first line after `from` that starts with `key_line` (the indentation
// and the quoted key), keeping a trailing comma.
void replace_value(std::string& document, std::size_t from, std::string_view key_line,
                   std::string_view value) {
  const std::string needle = "\n" + std::string{key_line} + ": ";
  const std::size_t at = document.find(needle, from);
  if (at == std::string::npos) {
    // The carried document is fixed at build time; a shape it does not have is a build error.
    throw std::logic_error("the carried OpenAPI document has no " + std::string{key_line});
  }
  const std::size_t start = at + needle.size();
  const std::size_t end = document.find('\n', start);
  const bool comma = document[end - 1] == ',';
  std::string text;
  core::json::write_string(value, text);
  if (comma) {
    text += ',';
  }
  document.replace(start, end - start, text);
}

} // namespace

std::string printed_document() {
  std::string document{carried_document()};
  const std::size_t info = document.find("\n  \"info\": {");
  replace_value(document, info, "    \"title\"", "eros-engine-cpp API");
  const std::size_t license = document.find("\n    \"license\": {", info);
  replace_value(document, license, "      \"name\"", "MIT");
  replace_value(document, license, "      \"identifier\"", "MIT");
  replace_value(document, info, "    \"version\"", build_info::kVersion);
  return document;
}

} // namespace eros::server::openapi
