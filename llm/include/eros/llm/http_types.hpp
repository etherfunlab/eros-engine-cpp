// SPDX-License-Identifier: MIT
#pragma once

// The HTTP value types reqwest takes from the `http` crate (1.5.0): a header map, the validity of a
// header name and value, and a status code's text.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::http {

// `http::HeaderMap`. A name is stored in lower case and compared without regard to case. Iteration
// is by name in the order each name first appeared, and by value in the order the values were added
// to that name, as `HeaderMap::iter` yields them.
class HeaderMap {
public:
  // `HeaderMap::insert`: `value` replaces every value of `name`, in the place of the first; a new
  // name goes last. The name is a valid header name (`is_valid_header_name`).
  void insert(std::string name, std::string value);

  // `HeaderMap::append`: `value` goes after the last value of `name`; a new name goes last.
  void append(std::string name, std::string value);

  // `HeaderMap::remove`: every value of `name` goes.
  void remove(std::string_view name);

  // `HeaderMap::get`: the first value of `name`, or nullptr when it has none. The pointer is into
  // the map.
  [[nodiscard]] const std::string* get(std::string_view name) const;

  // Every (name, value) pair in iteration order.
  [[nodiscard]] std::span<const std::pair<std::string, std::string>> entries() const {
    return entries_;
  }

  [[nodiscard]] bool empty() const { return entries_.empty(); }

  // `HeaderMap`'s `PartialEq`: as many values, and every name has the same values in the same
  // order in both. The order of the names does not matter.
  [[nodiscard]] bool operator==(const HeaderMap& other) const;

private:
  std::vector<std::pair<std::string, std::string>> entries_;
};

// Whether `HeaderName::from_bytes` accepts `bytes`: 1 to 65535 bytes, each a letter, a digit or one
// of ``!#$%&'*+-.^_`|~``. Upper case is accepted and stored as lower case.
bool is_valid_header_name(std::string_view bytes);

// Whether `HeaderValue::from_bytes` (and `from_str`) accepts `bytes`: no control byte but a tab,
// and no DEL. Bytes from 0x80 on are accepted.
bool is_valid_header_value(std::string_view bytes);

// `StatusCode`'s Display: the code and its canonical reason, `<unknown status code>` for a code
// without one (`429 Too Many Requests`, `570 <unknown status code>`). Defined for 100..=999, the
// codes `StatusCode::from_u16` takes.
std::string status_display(std::uint16_t code);

} // namespace eros::llm::http
