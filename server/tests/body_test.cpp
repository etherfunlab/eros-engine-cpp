// SPDX-License-Identifier: MIT
#include "http/body.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace {

using eros::server::http::BodyDecoder;

// What `decoder` makes of `wire`, given it in pieces of `piece` bytes: the body and, after a `|`,
// what follows it; `more` when it has not ended, `bad` when it is malformed.
std::string decoded(BodyDecoder decoder, std::string_view wire, std::size_t piece) {
  std::string body;
  while (!wire.empty() && !decoder.done()) {
    const auto used = decoder.decode(wire.substr(0, piece), body);
    if (!used) {
      return "bad";
    }
    wire.remove_prefix(*used);
  }
  return decoder.done() ? body + "|" + std::string{wire} : "more";
}

// The same of a chunked body, however it is cut.
std::string chunked(std::string_view wire) {
  const std::string whole = decoded(BodyDecoder::chunked(), wire, wire.size());
  for (const std::size_t piece : {1, 2, 3, 7}) {
    CHECK(decoded(BodyDecoder::chunked(), wire, piece) == whole);
  }
  return whole;
}

std::string repeated(std::string_view text, std::size_t count) {
  std::string out;
  for (std::size_t i = 0; i < count; ++i) {
    out += text;
  }
  return out;
}

} // namespace

TEST_CASE("body::a length") {
  CHECK(BodyDecoder().done());
  CHECK(decoded(BodyDecoder(5), "helloGET", 3) == "hello|GET");
  CHECK(decoded(BodyDecoder(5), "hell", 4) == "more");
}

TEST_CASE("body::chunks") {
  CHECK(chunked("0\r\n\r\nGET") == "|GET");
  CHECK(chunked("5\r\nhello\r\n00A\r\n, chunked \r\n000\r\n\r\n") == "hello, chunked |");
  CHECK(chunked("5\r\nhello\r\n") == "more");
  // Spaces after a size, and extensions.
  CHECK(chunked("2 \t\r\nab\r\n1 ;x=\"y\"\r\nc\r\n0;z\r\n\r\n") == "abc|");
  CHECK(chunked("ffffffffffffffff\r\nx") == "more");
  for (const std::string_view wire : {
           "\r\n",
           "x\r\n",
           " 1\r\n",
           "1x\r\n",
           "1 1\r\n",
           "1\n",
           "1\rx",
           "1;x\n",
           "1\r\nab",
           "1\r\na\n",
           "1\r\na\rx",
           "10000000000000000\r\n",
           "0\r\n\rx",
       }) {
    INFO(wire);
    CHECK(chunked(wire) == "bad");
  }
}

// The limit is on the extensions of the whole body, and does not count their semicolons.
TEST_CASE("body::extensions stay under 16 KiB") {
  const auto wire = [](std::size_t second) {
    return std::format("1;{}\r\na\r\n0;{}\r\n\r\n", std::string(8191, 'x'),
                       std::string(second, 'x'));
  };
  CHECK(chunked(wire(8192)) == "a|");
  CHECK(chunked(wire(8193)) == "bad");
}

TEST_CASE("body::trailers are checked and dropped") {
  CHECK(chunked("0\r\na: 1\r\nB-c:\r\nd: \t \x80 \r\n\r\nGET") == "|GET");
  // A line may end without its carriage return, but is not counted then.
  CHECK(chunked("0\r\na: 1\n\r\n\r\n") == "|");
  CHECK(chunked("0\r\na: 1\nb: 2\r\n\r\n") == "bad");
  for (const std::string_view trailers : {
           "a\r\n",
           ": 1\r\n",
           "a : 1\r\n",
           " a: 1\r\n",
           "a: \x01\r\n",
           "a: 1\r\n b\r\n",
           "a: 1\rx",
       }) {
    INFO(trailers);
    CHECK(chunked("0\r\n" + std::string{trailers} + "\r\n") == "bad");
  }

  CHECK(chunked("0\r\n" + repeated("a: 1\r\n", 100) + "\r\n") == "|");
  CHECK(chunked("0\r\n" + repeated("a: 1\r\n", 101) + "\r\n") == "bad");
  // 16,383 bytes with the empty line, and one more.
  CHECK(chunked("0\r\na:" + std::string(16377, 'x') + "\r\n\r\n") == "|");
  CHECK(chunked("0\r\na:" + std::string(16378, 'x') + "\r\n\r\n") == "bad");
}
