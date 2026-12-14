// SPDX-License-Identifier: MIT
#include "sse.hpp"

#include "rust_parse.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

namespace eros::llm::detail::sse {

namespace {

// The crate cuts a BOM off the first text with `&string[1..]`, but a BOM is three bytes long, so
// that slice panics; this is the message of the panic.
constexpr std::string_view BOM = "\xEF\xBB\xBF";
constexpr std::string_view BOM_PANIC =
    "start byte index 1 is not a char boundary; it is inside '\\u{feff}' (bytes 0..3 of string)";

// `str::from_utf8`'s verdict on `bytes`: the length of the valid prefix and, when the bytes after
// it are not just cut off, how many of them are invalid. A valid text has `valid_up_to` equal to
// its length.
struct Utf8Check {
  std::size_t valid_up_to;
  std::optional<std::size_t> error_len;
};

Utf8Check check_utf8(std::string_view bytes) {
  const auto byte = [&bytes](std::size_t at) { return static_cast<unsigned char>(bytes[at]); };
  std::size_t at = 0;
  while (at < bytes.size()) {
    const unsigned first = byte(at);
    if (first < 0x80U) {
      ++at;
      continue;
    }
    std::size_t width = 0;
    // The range of the second byte: narrower after the leads that would give an overlong form, a
    // surrogate or a code point past U+10FFFF.
    unsigned low = 0x80U;
    unsigned high = 0xBFU;
    if (first >= 0xC2U && first <= 0xDFU) {
      width = 2;
    } else if (first >= 0xE0U && first <= 0xEFU) {
      width = 3;
      if (first == 0xE0U) {
        low = 0xA0U;
      } else if (first == 0xEDU) {
        high = 0x9FU;
      }
    } else if (first >= 0xF0U && first <= 0xF4U) {
      width = 4;
      if (first == 0xF0U) {
        low = 0x90U;
      } else if (first == 0xF4U) {
        high = 0x8FU;
      }
    } else {
      return {.valid_up_to = at, .error_len = 1};
    }
    for (std::size_t k = 1; k < width; ++k) {
      if (at + k >= bytes.size()) {
        return {.valid_up_to = at, .error_len = std::nullopt};
      }
      const unsigned b = byte(at + k);
      const bool fits = k == 1 ? (b >= low && b <= high) : (b & 0xC0U) == 0x80U;
      if (!fits) {
        return {.valid_up_to = at, .error_len = k};
      }
    }
    at += width;
  }
  return {.valid_up_to = bytes.size(), .error_len = std::nullopt};
}

// `FromUtf8Error`'s Display, and the crate's `UTF8 error: ` before it.
std::string utf8_error_text(const Utf8Check& check) {
  const std::string index = std::to_string(check.valid_up_to);
  if (check.error_len) {
    return "UTF8 error: invalid utf-8 sequence of " + std::to_string(*check.error_len) +
           " bytes from index " + index;
  }
  return "UTF8 error: incomplete utf-8 byte sequence from index " + index;
}

enum class LineKind : std::uint8_t { Comment, Field, Empty };

// One line as the crate's `line` parser reads it. A field with no colon has no value.
struct Line {
  LineKind kind;
  std::string_view name;
  std::optional<std::string_view> value;
  // Bytes the line takes, its end included.
  std::size_t length;
};

// How long the end of line at `in[at]` (a CR or an LF) is; nothing for a CR that is the last byte,
// which may still turn out to be the first half of a CRLF.
std::optional<std::size_t> end_of_line(std::string_view in, std::size_t at) {
  if (in[at] == '\n') {
    return 1;
  }
  if (at + 1 == in.size()) {
    return std::nullopt;
  }
  return in[at + 1] == '\n' ? 2 : 1;
}

// The first line of `in`, or nothing when `in` does not hold a whole one yet (the crate's
// `Incomplete`). Every name character is anything but CR, LF and the colon, so a UTF-8 sequence is
// never cut by looking at bytes.
std::optional<Line> next_line(std::string_view in) {
  if (in.empty()) {
    return std::nullopt;
  }
  const auto ended_by = [&in](LineKind kind, std::string_view name,
                              std::optional<std::string_view> value,
                              std::size_t end) -> std::optional<Line> {
    const std::optional<std::size_t> eol = end_of_line(in, end);
    if (!eol) {
      return std::nullopt;
    }
    return Line{.kind = kind, .name = name, .value = value, .length = end + *eol};
  };
  if (in.front() == ':') {
    const std::size_t end = in.find_first_of("\r\n", 1);
    return end == std::string_view::npos ? std::nullopt : ended_by(LineKind::Comment, {}, {}, end);
  }
  if (in.front() == '\r' || in.front() == '\n') {
    return ended_by(LineKind::Empty, {}, {}, 0);
  }
  const std::size_t name_end = in.find_first_of(":\r\n");
  if (name_end == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view name = in.substr(0, name_end);
  if (in[name_end] != ':') {
    return ended_by(LineKind::Field, name, std::nullopt, name_end);
  }
  std::size_t value_start = name_end + 1;
  // The byte after the colon decides whether a space is there to drop.
  if (value_start == in.size()) {
    return std::nullopt;
  }
  if (in[value_start] == ' ') {
    ++value_start;
  }
  const std::size_t end = in.find_first_of("\r\n", value_start);
  if (end == std::string_view::npos) {
    return std::nullopt;
  }
  return ended_by(LineKind::Field, name, in.substr(value_start, end - value_start), end);
}

// `Duration::from_millis(u64)` as milliseconds, saturating.
std::chrono::milliseconds milliseconds_of(std::uint64_t millis) {
  using Rep = std::chrono::milliseconds::rep;
  constexpr auto LARGEST = static_cast<std::uint64_t>(std::numeric_limits<Rep>::max());
  return std::chrono::milliseconds{static_cast<Rep>(std::min(millis, LARGEST))};
}

// The field of a line, applied to the event being built.
void add_field(Event& building, std::string_view name, std::string_view value) {
  if (name == "event") {
    building.event = value;
  } else if (name == "data") {
    building.data += value;
    building.data += '\n';
  } else if (name == "id") {
    if (!value.contains('\0')) {
      building.id = value;
    }
  } else if (name == "retry") {
    // `u64::from_str`, which `usize` is here.
    if (const auto millis = parse_usize(value)) {
      building.retry = milliseconds_of(*millis);
    }
  }
}

// An empty line: the event is built whatever it holds, and the next one starts from nothing but
// the last event ID. Nothing is dispatched for an event without data.
std::optional<Event> dispatch(Event& building) {
  Event event = std::exchange(building, Event{});
  building.id = event.id;
  if (event.data.empty()) {
    return std::nullopt;
  }
  // Every data field leaves a LF at the end of the buffer.
  event.data.pop_back();
  if (event.event.empty()) {
    event.event = "message";
  }
  return event;
}

} // namespace

std::vector<std::expected<Event, std::string>> EventStream::push(std::string_view bytes) {
  cut_off_.append(bytes);
  const std::size_t valid = check_utf8(cut_off_).valid_up_to;
  std::string text = cut_off_.substr(0, valid);
  cut_off_.erase(0, valid);

  std::vector<std::expected<Event, std::string>> out;
  if (text.empty()) {
    return out;
  }
  if (!started_) {
    started_ = true;
    if (text.starts_with(BOM)) {
      throw std::logic_error(std::string{BOM_PANIC});
    }
  }
  text_ += text;

  std::size_t read = 0;
  while (const auto line = next_line(std::string_view{text_}.substr(read))) {
    read += line->length;
    if (line->kind == LineKind::Field) {
      add_field(building_, line->name, line->value.value_or(std::string_view{}));
    } else if (line->kind == LineKind::Empty) {
      if (auto event = dispatch(building_)) {
        out.emplace_back(std::move(*event));
      }
    }
  }
  text_.erase(0, read);
  return out;
}

std::vector<std::expected<Event, std::string>> EventStream::finish() {
  std::vector<std::expected<Event, std::string>> out;
  if (!cut_off_.empty()) {
    // `push` keeps only bytes that are not valid UTF-8, so this is always an error.
    out.emplace_back(std::unexpected{utf8_error_text(check_utf8(cut_off_))});
    cut_off_.clear();
  }
  return out;
}

} // namespace eros::llm::detail::sse
