// SPDX-License-Identifier: MIT
#pragma once

// serde_path_to_error 0.1.20 over a read: where in the document an error was raised, as axum's
// `Json` extractor puts it before serde_json's message.

#include "eros/core/json_error.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::core::json {

// One step of a path: a sequence element, a map key or struct field, an enum variant, or a key
// that could not be read.
struct PathSegment {
  enum class Kind : std::uint8_t { Seq, Map, Enum, Unknown };
  Kind kind = Kind::Unknown;
  // The element's index, for `Seq`.
  std::size_t index = 0;
  // The key or the variant, for `Map` and `Enum`.
  std::string name;

  bool operator==(const PathSegment&) const = default;
};

// serde_path_to_error's `Track` over one read. `JsonReader` keeps it up to date: one frame per
// open container (and per enum whose variant is known), each with the step to the value being
// read in it, and that step counts once the value's own read has started. The path of an error is
// the steps counted when it is raised. So an error between the elements or keys of a container,
// or at its end, has the container's path; an error while a key is read has the container's path
// and `?`; an error in a value has the value's path.
class PathTracker {
public:
  // A container was entered, or an enum's variant is about to be named.
  void open();
  // The innermost one ended.
  void close();
  // The innermost frame's step, not yet counted.
  void step(PathSegment segment);
  // The innermost frame's step counts: its value is being read.
  void enter();
  // The innermost frame has no step: the container itself is being read.
  void clear();
  // The next element of the innermost frame, a sequence, counted at once.
  void element();
  // Keeps the current path as the error's. Only the first call counts.
  void record();

  // The path recorded with `record`, or empty.
  [[nodiscard]] const std::vector<PathSegment>& error_path() const { return error_path_; }

private:
  struct Frame {
    std::optional<PathSegment> step;
    bool entered = false;
    std::size_t next_index = 0;
  };
  std::vector<Frame> frames_;
  std::vector<PathSegment> error_path_;
  bool recorded_ = false;
};

// serde_path_to_error's Display of the recorded path: keys and variants joined by `.`, an element
// as `[i]` with no `.` before it, a key that could not be read as `?`. Empty when the path is
// empty or only `?` steps, which serde_path_to_error leaves out of its message.
std::string path_text(const PathTracker& tracker);

// serde_path_to_error's Display of the error raised at `path` (`path_text`'s): `<path>: ` and
// serde_json's Display, or serde_json's Display alone when `path` is empty.
std::string path_prefixed(std::string_view path, const DecodeError& error);

} // namespace eros::core::json
