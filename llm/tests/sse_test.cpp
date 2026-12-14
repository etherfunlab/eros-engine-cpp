// SPDX-License-Identifier: MIT
// What the goldens of `dep.sse.parse` cannot say: when events are handed out, the call contract of
// `push` and `finish`, and the one place the port departs from the crate's range of numbers.

#include "sse.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using eros::llm::detail::sse::Event;
using eros::llm::detail::sse::EventStream;

namespace {

using Items = std::vector<std::expected<Event, std::string>>;

// The events of `items`; an error item is a failure of the test.
std::vector<Event> events_of(const Items& items) {
  std::vector<Event> events;
  for (const auto& item : items) {
    if (!item) {
      throw std::logic_error("an error item: " + item.error());
    }
    events.push_back(*item);
  }
  return events;
}

constexpr std::string_view BOM = "\xEF\xBB\xBF";

Event plain_event(std::string data) {
  return Event{.event = "message", .data = std::move(data), .id = "", .retry = std::nullopt};
}

// Every event of `body` pushed in the given pieces, then `finish`ed.
std::vector<Event> read_pieces(const std::vector<std::string_view>& pieces) {
  EventStream stream;
  std::vector<Event> events;
  for (const std::string_view piece : pieces) {
    for (Event& event : events_of(stream.push(piece))) {
      events.push_back(std::move(event));
    }
  }
  for (Event& event : events_of(stream.finish())) {
    events.push_back(std::move(event));
  }
  return events;
}

} // namespace

TEST_CASE("sse::an_event_is_handed_out_by_the_push_that_completes_it") {
  EventStream stream;
  CHECK(stream.push("data: a\n").empty());
  CHECK(events_of(stream.push("\n")) == std::vector<Event>{plain_event("a")});
  CHECK(stream.push("data: b").empty());
  CHECK(stream.push("\n").empty());
  CHECK(events_of(stream.push("\r\n")) == std::vector<Event>{plain_event("b")});
}

TEST_CASE("sse::one_push_hands_out_every_event_it_completes_in_order") {
  EventStream stream;
  const auto events =
      events_of(stream.push("data: a\n\ndata: b\n\n: keepalive\n\ndata: c\n\ndata: d"));
  CHECK(events == std::vector<Event>{plain_event("a"), plain_event("b"), plain_event("c")});
  CHECK(events_of(stream.push("\n\n")) == std::vector<Event>{plain_event("d")});
}

TEST_CASE("sse::an_empty_push_changes_nothing") {
  EventStream stream;
  CHECK(stream.push("").empty());
  CHECK(stream.push("data: a\n").empty());
  CHECK(stream.push("").empty());
  CHECK(events_of(stream.push("\n")) == std::vector<Event>{plain_event("a")});
  CHECK(stream.finish().empty());
}

TEST_CASE("sse::finish_has_nothing_to_say_after_a_whole_body") {
  EventStream stream;
  CHECK(events_of(stream.push("data: a\n\n")).size() == 1);
  CHECK(stream.finish().empty());
  // An unfinished line or event is dropped, not reported.
  EventStream cut;
  CHECK(cut.push("data: a\n\ndata: b").size() == 1);
  CHECK(cut.finish().empty());
}

TEST_CASE("sse::finish_reports_bytes_that_are_not_utf_8_once") {
  EventStream stream;
  CHECK(stream.push("data: a\n\n\xE4\xBD").size() == 1);
  const Items items = stream.finish();
  REQUIRE(items.size() == 1);
  CHECK(!items.front());
  CHECK(items.front().error() == "UTF8 error: incomplete utf-8 byte sequence from index 0");
  CHECK(stream.finish().empty());
}

TEST_CASE("sse::bytes_after_an_invalid_byte_are_kept_back_not_read") {
  EventStream stream;
  CHECK(stream.push("data: a\n\n\xFF").size() == 1);
  CHECK(stream.push("data: b\n\n").empty());
  const Items items = stream.finish();
  REQUIRE(items.size() == 1);
  CHECK(items.front().error() == "UTF8 error: invalid utf-8 sequence of 1 bytes from index 0");
}

TEST_CASE("sse::a_body_that_starts_with_a_bom_panics_as_the_crate_does") {
  EventStream stream;
  CHECK_THROWS_MATCHES(
      stream.push(std::string{BOM} + "data: a\n\n"), std::logic_error,
      Catch::Matchers::Message("start byte index 1 is not a char boundary; it is inside "
                               "'\\u{feff}' (bytes 0..3 of string)"));
  // Later texts are not looked at: a BOM there is part of a field name.
  EventStream later;
  CHECK(later.push("data: a\n\n").size() == 1);
  CHECK(later.push(std::string{BOM} + "data: b\n\n").empty());
}

TEST_CASE("sse::retry_saturates_past_the_range_of_milliseconds") {
  using Millis = std::chrono::milliseconds;
  const auto retry_of = [](std::string_view value) {
    EventStream stream;
    const auto events = events_of(stream.push("retry: " + std::string{value} + "\ndata: x\n\n"));
    return events.at(0).retry;
  };
  CHECK(retry_of("9223372036854775807") == Millis::max());
  // `u64::from_str` takes these, `Duration::from_millis` holds them, `milliseconds` cannot.
  CHECK(retry_of("9223372036854775808") == Millis::max());
  CHECK(retry_of("18446744073709551615") == Millis::max());
  CHECK(retry_of("18446744073709551616") == std::nullopt);
  CHECK(retry_of("1500") == Millis{1500});
}

TEST_CASE("sse::the_events_do_not_depend_on_where_the_body_is_cut") {
  // A CJK frame and an emoji in a CRLF body, cut into three pieces at every pair of offsets, so
  // that every code point and the CR-LF pairs are cut in every way.
  const std::string body = ": OPENROUTER PROCESSING\r\n\r\n"
                           "data: {\"content\":\"你好🙂\"}\r\n\r\n"
                           "event: end\r\nid: 7\r\ndata: [DONE]\r\n\r\n";
  const std::vector<Event> whole = read_pieces({body});
  REQUIRE(whole.size() == 2);
  CHECK(whole.at(1).event == "end");
  const std::string_view text = body;
  for (std::size_t first = 0; first <= text.size(); ++first) {
    for (std::size_t second = first; second <= text.size(); ++second) {
      INFO("cut at " << first << " and " << second);
      const std::vector<Event> pieces = read_pieces(
          {text.substr(0, first), text.substr(first, second - first), text.substr(second)});
      CHECK(pieces == whole);
    }
  }
}
