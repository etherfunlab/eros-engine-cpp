// SPDX-License-Identifier: MIT
#include "dto.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::dto {

void read_struct(core::json::JsonReader& reader, std::string_view expecting,
                 std::span<const std::string_view> fields, std::span<const bool> has_default,
                 bool deny_unknown, const std::function<void(std::size_t)>& field) {
  if (!reader.begin_struct(expecting)) {
    const std::string with = std::format("{} with {} element{}", expecting, fields.size(),
                                         fields.size() == 1 ? "" : "s");
    for (std::size_t i = 0; i < fields.size(); ++i) {
      if (!reader.next_element()) {
        for (std::size_t j = i; j < fields.size(); ++j) {
          if (!has_default[j]) {
            reader.invalid_length(j, with);
          }
        }
        return;
      }
      field(i);
    }
    reader.end_array();
    return;
  }
  std::vector<bool> seen(fields.size(), false);
  while (auto key = reader.next_key()) {
    const auto at = std::ranges::find(fields, *key);
    if (at == fields.end()) {
      if (deny_unknown) {
        reader.unknown_field(*key, fields);
      }
      reader.skip_value();
      continue;
    }
    const auto i = static_cast<std::size_t>(at - fields.begin());
    if (seen[i]) {
      reader.duplicate_field(*at);
    }
    seen[i] = true;
    field(i);
  }
}

std::optional<std::string> read_optional_string(core::json::JsonReader& reader) {
  return optional(reader, [](core::json::JsonReader& r) { return r.read_string(); });
}

std::optional<bool> read_optional_bool(core::json::JsonReader& reader) {
  return optional(reader, [](core::json::JsonReader& r) { return r.read_bool(); });
}

} // namespace eros::server::dto
