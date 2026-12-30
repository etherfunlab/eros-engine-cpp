// SPDX-License-Identifier: MIT
#include "support/sorted_dump.hpp"

#include "eros/core/json.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace eros::core {

namespace {

Json sorted_copy(const Json& value) {
  if (value.is_object()) {
    std::vector<std::pair<std::string, Json>> entries;
    entries.reserve(value.size());
    for (const auto& [key, member] : value.items()) {
      entries.emplace_back(key, sorted_copy(member));
    }
    std::ranges::sort(entries, {}, &std::pair<std::string, Json>::first);
    Json sorted = Json::object();
    for (auto& [key, member] : entries) {
      sorted[key] = std::move(member);
    }
    return sorted;
  }
  if (value.is_array()) {
    Json sorted = Json::array();
    for (const auto& element : value) {
      sorted.push_back(sorted_copy(element));
    }
    return sorted;
  }
  return value;
}

} // namespace

std::string sorted_dump(const Json& value) { return sorted_copy(value).dump(); }

} // namespace eros::core
