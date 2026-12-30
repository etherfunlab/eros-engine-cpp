// SPDX-License-Identifier: MIT
#include "http/body.hpp"

#include "http/head.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace eros::server::http {

namespace {

// hyper's `CHUNKED_EXTENSIONS_LIMIT`, for the whole body, `TRAILER_LIMIT` and
// `DEFAULT_MAX_HEADERS`.
constexpr std::size_t kExtensionLimit = std::size_t{16} * 1024;
constexpr std::size_t kTrailerLimit = std::size_t{16} * 1024;
constexpr std::size_t kMaxTrailers = 100;

} // namespace

BodyDecoder BodyDecoder::chunked() {
  BodyDecoder decoder;
  decoder.state_ = State::Start;
  return decoder;
}

std::optional<std::size_t> BodyDecoder::decode(std::string_view in, std::string& body) {
  std::size_t used = 0;
  while (used < in.size() && !done()) {
    if (state_ != State::Length && state_ != State::Body) {
      if (!step(in[used])) {
        return std::nullopt;
      }
      ++used;
      continue;
    }
    const auto taken = static_cast<std::size_t>(std::min<std::uint64_t>(left_, in.size() - used));
    body.append(in.substr(used, taken));
    used += taken;
    left_ -= taken;
    if (left_ == 0) {
      state_ = state_ == State::Length ? State::End : State::BodyCr;
    }
  }
  return used;
}

bool BodyDecoder::step(char byte) {
  switch (state_) {
  case State::Start:
    state_ = State::Size;
    return add_digit(byte);
  case State::Size:
  case State::SizeLws:
    if (byte == ' ' || byte == '\t') {
      state_ = State::SizeLws;
    } else if (byte == ';') {
      state_ = State::Extension;
    } else if (byte == '\r') {
      state_ = State::SizeLf;
    } else {
      return state_ == State::Size && add_digit(byte);
    }
    return true;
  case State::Extension:
    if (byte == '\r') {
      state_ = State::SizeLf;
      return true;
    }
    return byte != '\n' && ++extension_bytes_ < kExtensionLimit;
  case State::SizeLf:
    state_ = left_ == 0 ? State::EndCr : State::Body;
    return byte == '\n';
  case State::BodyCr:
    state_ = State::BodyLf;
    return byte == '\r';
  case State::BodyLf:
    state_ = State::Start;
    return byte == '\n';
  case State::Trailer:
    if (byte == '\r') {
      state_ = State::TrailerLf;
    }
    return add_trailer_byte(byte);
  case State::TrailerLf:
    state_ = State::EndCr;
    return byte == '\n' && trailer_count_++ < kMaxTrailers && add_trailer_byte(byte);
  case State::EndCr:
    state_ = byte == '\r' ? State::EndLf : State::Trailer;
    return add_trailer_byte(byte);
  case State::EndLf:
    state_ = State::End;
    // Without trailers these lines are the empty one alone.
    return byte == '\n' && add_trailer_byte(byte) && !headers_refusal(trailers_, trailer_count_);
  case State::Length:
  case State::Body:
  case State::End:
    break;
  }
  return false;
}

// One more hexadecimal digit of the chunk's size, which must fit in 64 bits.
bool BodyDecoder::add_digit(char byte) {
  std::uint64_t digit = 0;
  if (byte >= '0' && byte <= '9') {
    digit = static_cast<std::uint64_t>(byte - '0');
  } else if (byte >= 'a' && byte <= 'f') {
    digit = static_cast<std::uint64_t>(byte - 'a') + 10;
  } else if (byte >= 'A' && byte <= 'F') {
    digit = static_cast<std::uint64_t>(byte - 'A') + 10;
  } else {
    return false;
  }
  if (left_ > UINT64_MAX / 16) {
    return false;
  }
  left_ = (left_ * 16) + digit;
  return true;
}

bool BodyDecoder::add_trailer_byte(char byte) {
  trailers_ += byte;
  return trailers_.size() < kTrailerLimit;
}

} // namespace eros::server::http
