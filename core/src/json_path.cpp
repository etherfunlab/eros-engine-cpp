// SPDX-License-Identifier: MIT
#include "eros/core/json_path.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

namespace eros::core::json {

void PathTracker::open() { frames_.emplace_back(); }

void PathTracker::close() { frames_.pop_back(); }

void PathTracker::step(PathSegment segment) {
  frames_.back().step = std::move(segment);
  frames_.back().entered = false;
}

void PathTracker::enter() { frames_.back().entered = true; }

void PathTracker::clear() {
  frames_.back().step.reset();
  frames_.back().entered = false;
}

void PathTracker::element() {
  Frame& frame = frames_.back();
  frame.step = PathSegment{.kind = PathSegment::Kind::Seq, .index = frame.next_index++, .name = {}};
  frame.entered = true;
}

void PathTracker::record() {
  if (recorded_) {
    return;
  }
  recorded_ = true;
  for (const Frame& frame : frames_) {
    if (frame.step && frame.entered) {
      error_path_.push_back(*frame.step);
    }
  }
}

std::string path_text(const PathTracker& tracker) {
  const auto& path = tracker.error_path();
  const bool only_unknown = std::ranges::all_of(
      path, [](const PathSegment& s) { return s.kind == PathSegment::Kind::Unknown; });
  if (only_unknown) {
    return "";
  }
  std::string text;
  const char* separator = "";
  for (const PathSegment& segment : path) {
    if (segment.kind != PathSegment::Kind::Seq) {
      text += separator;
    }
    switch (segment.kind) {
    case PathSegment::Kind::Seq:
      text += "[" + std::to_string(segment.index) + "]";
      break;
    case PathSegment::Kind::Map:
    case PathSegment::Kind::Enum:
      text += segment.name;
      break;
    case PathSegment::Kind::Unknown:
      text += '?';
      break;
    }
    separator = ".";
  }
  return text;
}

std::string path_prefixed(std::string_view path, const DecodeError& error) {
  if (path.empty()) {
    return to_string(error);
  }
  return std::string{path} + ": " + to_string(error);
}

} // namespace eros::core::json
