// SPDX-License-Identifier: MIT
#include "eros/store/repo/lib.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::store::repo {

core::Value parse_error_payload(std::string_view raw) {
  std::size_t end = 0;
  for (std::size_t chars = 0; chars < RAW_PAYLOAD_MAX_CHARS && end < raw.size(); ++chars) {
    core::next_char(raw, end);
  }
  core::Value payload = core::Value::object();
  payload["raw"] = std::string(raw.substr(0, end));
  return payload;
}

std::vector<std::string> existing_keys(const std::optional<core::Value>& existing) {
  std::vector<std::string> keys;
  if (existing && existing->is_object()) {
    for (const auto& field : existing->items()) {
      keys.push_back(field.key());
    }
  }
  return keys;
}

} // namespace eros::store::repo
