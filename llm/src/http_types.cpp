// SPDX-License-Identifier: MIT
#include "eros/llm/http_types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::http {

namespace {

using Entry = std::pair<std::string, std::string>;

char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::string lower_ascii(std::string_view text) {
  std::string out{text};
  std::ranges::transform(out, out.begin(), [](char c) { return lower_ascii(c); });
  return out;
}

bool is_name_byte(char c) {
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
    return true;
  }
  return std::string_view{"!#$%&'*+-.^_`|~"}.contains(c);
}

// `MAX_HEADER_NAME_LEN`.
constexpr std::size_t MAX_HEADER_NAME_LEN = (1U << 16U) - 1U;

// `status.rs`'s `canonical_reason`.
constexpr auto REASONS = std::to_array<std::pair<std::uint16_t, std::string_view>>({
    {100, "Continue"},
    {101, "Switching Protocols"},
    {102, "Processing"},
    {103, "Early Hints"},
    {200, "OK"},
    {201, "Created"},
    {202, "Accepted"},
    {203, "Non Authoritative Information"},
    {204, "No Content"},
    {205, "Reset Content"},
    {206, "Partial Content"},
    {207, "Multi-Status"},
    {208, "Already Reported"},
    {226, "IM Used"},
    {300, "Multiple Choices"},
    {301, "Moved Permanently"},
    {302, "Found"},
    {303, "See Other"},
    {304, "Not Modified"},
    {305, "Use Proxy"},
    {307, "Temporary Redirect"},
    {308, "Permanent Redirect"},
    {400, "Bad Request"},
    {401, "Unauthorized"},
    {402, "Payment Required"},
    {403, "Forbidden"},
    {404, "Not Found"},
    {405, "Method Not Allowed"},
    {406, "Not Acceptable"},
    {407, "Proxy Authentication Required"},
    {408, "Request Timeout"},
    {409, "Conflict"},
    {410, "Gone"},
    {411, "Length Required"},
    {412, "Precondition Failed"},
    {413, "Payload Too Large"},
    {414, "URI Too Long"},
    {415, "Unsupported Media Type"},
    {416, "Range Not Satisfiable"},
    {417, "Expectation Failed"},
    {418, "I'm a teapot"},
    {421, "Misdirected Request"},
    {422, "Unprocessable Entity"},
    {423, "Locked"},
    {424, "Failed Dependency"},
    {425, "Too Early"},
    {426, "Upgrade Required"},
    {428, "Precondition Required"},
    {429, "Too Many Requests"},
    {431, "Request Header Fields Too Large"},
    {451, "Unavailable For Legal Reasons"},
    {500, "Internal Server Error"},
    {501, "Not Implemented"},
    {502, "Bad Gateway"},
    {503, "Service Unavailable"},
    {504, "Gateway Timeout"},
    {505, "HTTP Version Not Supported"},
    {506, "Variant Also Negotiates"},
    {507, "Insufficient Storage"},
    {508, "Loop Detected"},
    {510, "Not Extended"},
    {511, "Network Authentication Required"},
});

} // namespace

void HeaderMap::insert(std::string name, std::string value) {
  name = lower_ascii(name);
  const auto first = std::ranges::find(entries_, name, &Entry::first);
  if (first == entries_.end()) {
    entries_.emplace_back(std::move(name), std::move(value));
    return;
  }
  // The place of the first value is kept; the other values of the name go.
  first->second = std::move(value);
  const auto rest = std::remove_if(std::next(first), entries_.end(),
                                   [&](const Entry& entry) { return entry.first == first->first; });
  entries_.erase(rest, entries_.end());
}

void HeaderMap::append(std::string name, std::string value) {
  name = lower_ascii(name);
  const auto last = std::ranges::find(entries_.rbegin(), entries_.rend(), name, &Entry::first);
  if (last == entries_.rend()) {
    entries_.emplace_back(std::move(name), std::move(value));
    return;
  }
  entries_.emplace(last.base(), std::move(name), std::move(value));
}

void HeaderMap::remove(std::string_view name) {
  std::erase_if(entries_, [lowered = lower_ascii(name)](const Entry& entry) {
    return entry.first == lowered;
  });
}

const std::string* HeaderMap::get(std::string_view name) const {
  const auto first = std::ranges::find(entries_, lower_ascii(name), &Entry::first);
  return first == entries_.end() ? nullptr : &first->second;
}

bool HeaderMap::operator==(const HeaderMap& other) const {
  if (entries_.size() != other.entries_.size()) {
    return false;
  }
  const auto values_of = [](const std::vector<Entry>& entries, const std::string& name) {
    std::vector<std::string_view> values;
    for (const Entry& entry : entries) {
      if (entry.first == name) {
        values.emplace_back(entry.second);
      }
    }
    return values;
  };
  return std::ranges::all_of(entries_, [&](const Entry& entry) {
    return values_of(entries_, entry.first) == values_of(other.entries_, entry.first);
  });
}

bool is_valid_header_name(std::string_view bytes) {
  return !bytes.empty() && bytes.size() <= MAX_HEADER_NAME_LEN &&
         std::ranges::all_of(bytes, is_name_byte);
}

bool is_valid_header_value(std::string_view bytes) {
  return std::ranges::all_of(bytes, [](char c) {
    const auto b = static_cast<unsigned char>(c);
    return (b >= 32 && b != 127) || b == '\t';
  });
}

std::string status_display(std::uint16_t code) {
  const auto* const reason =
      std::ranges::find(REASONS, code, &std::pair<std::uint16_t, std::string_view>::first);
  const std::string_view text =
      reason == REASONS.end() ? std::string_view{"<unknown status code>"} : reason->second;
  return std::to_string(code) + ' ' + std::string{text};
}

} // namespace eros::llm::http
