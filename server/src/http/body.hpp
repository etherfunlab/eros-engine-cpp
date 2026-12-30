// SPDX-License-Identifier: MIT
#pragma once

// hyper's `Decoder` for the body of a request: its framing, and the limits on what frames it.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::http {

// Takes a body out of the bytes of a connection. It keeps no more of them than the trailers, which
// it checks and drops: a client cannot make it hold what is not body.
class BodyDecoder {
public:
  // A body of `length` bytes; one of none is done at once.
  explicit BodyDecoder(std::uint64_t length = 0)
      : state_(length == 0 ? State::End : State::Length), left_(length) {}

  // A body in chunks. Malformed, by hyper's reading, are also one whose chunk extensions come to
  // 16 KiB together, one whose trailers do, and one of more than 100 trailers.
  static BodyDecoder chunked();

  // The whole body has been decoded.
  [[nodiscard]] bool done() const { return state_ == State::End; }

  // Appends to `body` what `in` holds of it: how many bytes of `in` that took, all of them unless
  // the body ends among them; none when the body is malformed, and then it must not be called
  // again.
  std::optional<std::size_t> decode(std::string_view in, std::string& body);

private:
  enum class State : std::uint8_t {
    Length,
    // hyper's `ChunkedState`.
    Start,
    Size,
    SizeLws,
    Extension,
    SizeLf,
    Body,
    BodyCr,
    BodyLf,
    Trailer,
    TrailerLf,
    EndCr,
    EndLf,
    End,
  };

  // Each takes one byte of the framing; false when it is malformed.
  bool step(char byte);
  bool add_digit(char byte);
  bool add_trailer_byte(char byte);

  State state_;
  // Of the body, or of the chunk at hand.
  std::uint64_t left_;
  std::size_t extension_bytes_ = 0;
  // The lines of the trailers so far.
  std::string trailers_;
  std::size_t trailer_count_ = 0;
};

} // namespace eros::server::http
