// SPDX-License-Identifier: MIT
#include "eros/core/json_struct_write.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/json_write.hpp"

#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>

namespace eros::core::json {

void StructWriter::before_value() {
  if (frames_.empty() || frames_.back().object) {
    return;
  }
  if (!frames_.back().first) {
    out_ += ',';
  }
  frames_.back().first = false;
}

void StructWriter::after_value() {
  if (skip_ && skip_->depth == frames_.size()) {
    out_.resize(skip_->mark);
    frames_.back().first = skip_->first;
    skip_.reset();
  }
}

StructWriter& StructWriter::begin_object() {
  before_value();
  out_ += '{';
  frames_.push_back(Frame{.object = true});
  return *this;
}

StructWriter& StructWriter::end_object() {
  out_ += '}';
  frames_.pop_back();
  after_value();
  return *this;
}

StructWriter& StructWriter::begin_array() {
  before_value();
  out_ += '[';
  frames_.push_back(Frame{.object = false});
  return *this;
}

StructWriter& StructWriter::end_array() {
  out_ += ']';
  frames_.pop_back();
  after_value();
  return *this;
}

StructWriter& StructWriter::skip_if(bool skip) {
  skip_next_ = skip;
  return *this;
}

StructWriter& StructWriter::field(std::string_view name) {
  Frame& frame = frames_.back();
  if (skip_next_) {
    skip_next_ = false;
    skip_ = Skip{.mark = out_.size(), .first = frame.first, .depth = frames_.size()};
  }
  if (!frame.first) {
    out_ += ',';
  }
  frame.first = false;
  write_string(name, out_);
  out_ += ':';
  return *this;
}

StructWriter& StructWriter::value(std::nullptr_t) {
  before_value();
  out_ += "null";
  after_value();
  return *this;
}

StructWriter& StructWriter::value(bool b) {
  before_value();
  out_ += b ? "true" : "false";
  after_value();
  return *this;
}

StructWriter& StructWriter::integer(const std::string& digits) {
  before_value();
  out_ += digits;
  after_value();
  return *this;
}

StructWriter& StructWriter::value(double x) {
  before_value();
  out_ += std::isfinite(x) ? float_text(x) : "null";
  after_value();
  return *this;
}

StructWriter& StructWriter::value(float x) {
  before_value();
  out_ += f32_text(x);
  after_value();
  return *this;
}

StructWriter& StructWriter::value(std::string_view s) {
  before_value();
  write_string(s, out_);
  after_value();
  return *this;
}

StructWriter& StructWriter::value(const core::Value& v) {
  before_value();
  write_value(v, out_);
  after_value();
  return *this;
}

namespace {

void indent(std::size_t depth, std::string& out) { out.append(depth * 2, ' '); }

// serde_json's `PrettyFormatter` with its default indent of two spaces.
void write_pretty(const core::Value& value, std::size_t depth, std::string& out) {
  if (value.is_array() && !value.empty()) {
    out += '[';
    bool first = true;
    for (const core::Value& element : value) {
      out += first ? "\n" : ",\n";
      first = false;
      indent(depth + 1, out);
      write_pretty(element, depth + 1, out);
    }
    out += '\n';
    indent(depth, out);
    out += ']';
    return;
  }
  if (value.is_object() && !value.empty()) {
    out += '{';
    bool first = true;
    for (const auto& [key, member] : value.items()) {
      out += first ? "\n" : ",\n";
      first = false;
      indent(depth + 1, out);
      write_string(key, out);
      out += ": ";
      write_pretty(member, depth + 1, out);
    }
    out += '\n';
    indent(depth, out);
    out += '}';
    return;
  }
  write_value(value, out);
}

} // namespace

std::string pretty_text(const core::Value& value) {
  std::string out;
  write_pretty(value, 0, out);
  return out;
}

} // namespace eros::core::json
