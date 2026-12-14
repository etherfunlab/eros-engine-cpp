// SPDX-License-Identifier: MIT
#pragma once

// Server-sent events as eventsource-stream 0.2.3 reads them, the crate upstream drives with
// `.eventsource()` on reqwest's byte stream. The port is push-based: the caller hands over each
// chunk of the body as it arrives and gets back the events (and error texts) the crate's stream
// would have yielded for it.
//
// What the crate does, and the port with it:
// - Bytes are decoded as UTF-8 across chunk boundaries. A sequence cut off by the end of a chunk
//   waits for the next one; a byte that can never start or continue a sequence stops decoding for
//   good (the bytes are kept, nothing after them is read) and is reported once, by `finish()`.
// - Lines end in LF, CR or CRLF. A CR that is the last byte received waits for one more byte to
//   tell CR from CRLF, so a body that ends in a bare CR never completes its last line. A line is
//   read only when its end has arrived, and an unfinished line or event at the end of the body is
//   dropped.
// - A line is a comment (`:`), a field (`name`, `name:` or `name: value`, one space after the
//   colon dropped) or empty (which dispatches the event). Only `event`, `data`, `id` and `retry`
//   fields count. An event without data is not dispatched; the last event ID persists across
//   events.
// - The crate also has a `Parse error` for a line no rule reads. None exists: every line is one
//   of the three, so it is never produced.
// - The first non-empty text of the body is checked for a BOM, which the crate cuts off by byte
//   index 1: a body that starts with one panics in the crate, and `push` throws `std::logic_error`
//   with its message.
//
// A transport error is the caller's: it ends no state here, and is shown as `Transport error:
// <inner>`.

#include <chrono>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::llm::detail::sse {

struct Event {
  std::string event;
  std::string data;
  std::string id;
  // `Duration::from_millis` of a `u64`; a value past the range of `std::chrono::milliseconds`
  // saturates.
  std::optional<std::chrono::milliseconds> retry = std::nullopt;

  bool operator==(const Event&) const = default;
};

class EventStream {
public:
  // The bytes of the next chunk of the body (any bytes, a chunk may be empty). Every event that is
  // complete after them, in order. Throws `std::logic_error` when the first text of the body
  // starts with a BOM.
  [[nodiscard]] std::vector<std::expected<Event, std::string>> push(std::string_view bytes);

  // The end of the body: `UTF8 error: ...` when bytes that are not UTF-8 are left, else nothing.
  [[nodiscard]] std::vector<std::expected<Event, std::string>> finish();

private:
  // Bytes received that do not make valid UTF-8 yet: a cut-off sequence, or from the first byte
  // that is invalid on.
  std::string cut_off_;
  // Decoded text not yet read as lines.
  std::string text_;
  // The event being built: its `id` is the last event ID.
  Event building_;
  bool started_ = false;
};

} // namespace eros::llm::detail::sse
