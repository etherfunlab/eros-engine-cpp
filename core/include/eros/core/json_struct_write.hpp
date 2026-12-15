// SPDX-License-Identifier: MIT
#pragma once

// Writing what serde derives `Serialize` for, as `serde_json::to_string` writes it, and a `Value`
// as `serde_json::to_string_pretty` writes it.
//
// A derived struct is an object of its fields in declaration order; `Option::None` is `null`
// unless the field has `skip_serializing_if`; a float that is not finite is `null`. Enums are
// written through the same calls:
// - external tagging: a unit variant is `value("name")`, one with data
//   `begin_object().field("name").value(data).end_object()`;
// - internal tagging (`tag = "type"`): `begin_object().field("type").value("name")`, then the
//   variant's fields;
// - untagged: the data alone;
// - a `flatten`ed struct: its fields in place.
//
//   StructWriter w;
//   w.begin_object()
//       .field("kind").value(kind)
//       .skip_if(!note).field("note").value(note)
//       .end_object();
//   std::string text = std::move(w).text();

#include "eros/core/json.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace eros::core::json {

class StructWriter {
public:
  StructWriter& begin_object();
  StructWriter& end_object();
  StructWriter& begin_array();
  StructWriter& end_array();
  // The key of the next value, in the open object.
  StructWriter& field(std::string_view name);
  // `skip_serializing_if`: when `skip`, the next field and its value, a container included, are
  // left out.
  StructWriter& skip_if(bool skip);

  // A value: an element of the open array, the value of the field just named, or the whole text.
  StructWriter& value(std::nullptr_t);
  StructWriter& value(bool b);
  template <std::integral T>
    requires(!std::same_as<T, bool>)
  StructWriter& value(T n) {
    if constexpr (std::is_signed_v<T>) {
      return integer(std::to_string(static_cast<std::int64_t>(n)));
    } else {
      return integer(std::to_string(static_cast<std::uint64_t>(n)));
    }
  }
  // zmij's text of the double; `null` when it is not finite.
  StructWriter& value(double x);
  // zmij's `f32` text; `null` when it is not finite.
  StructWriter& value(float x);
  StructWriter& value(std::string_view s);
  StructWriter& value(const char* s) { return value(std::string_view{s}); }
  StructWriter& value(const std::string& s) { return value(std::string_view{s}); }
  // A `serde_json::Value`: object keys in byte order.
  StructWriter& value(const core::Value& v);
  template <class T> StructWriter& value(const std::optional<T>& v) {
    return v ? value(*v) : value(nullptr);
  }

  // The text written.
  [[nodiscard]] const std::string& text() const& { return out_; }
  [[nodiscard]] std::string text() && { return std::move(out_); }

private:
  struct Frame {
    bool object;
    bool first = true;
  };
  // A field left out once its value is written: where the text and the object stood before it.
  struct Skip {
    std::size_t mark;
    bool first;
    std::size_t depth;
  };

  // The separator before an element of an array.
  void before_value();
  // A value is complete at the current depth; a field to skip is taken back out.
  void after_value();
  StructWriter& integer(const std::string& digits);

  std::string out_;
  std::vector<Frame> frames_;
  bool skip_next_ = false;
  std::optional<Skip> skip_;
};

// `serde_json::to_string_pretty` of `value`: two spaces per level, each element and member on its
// own line, `"key": value`, and `[]` and `{}` for empty containers. Strings and numbers are
// written as `value_text` writes them.
std::string pretty_text(const core::Value& value);

} // namespace eros::core::json
