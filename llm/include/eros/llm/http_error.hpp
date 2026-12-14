// SPDX-License-Identifier: MIT
#pragma once

// `reqwest::Error`: what went wrong with a request, as reqwest 0.12.28 reports it at its top level.
// Its Display is a fixed template per kind, plus the URL when the error names one; the wording of
// the hyper, rustls or OS error underneath is not part of it.

#include <cstdint>
#include <optional>
#include <string>

namespace eros::llm::http {

struct HttpError {
  enum class Kind : std::uint8_t { Builder, Request, Redirect, Status, Body, Decode, Upgrade };

  Kind kind;
  // The URL of the request the error is about, as `url::Url` writes it; reqwest's `url()`.
  std::optional<std::string> url = std::nullopt;
  // `is_timeout()`: a timeout is part of the cause.
  bool timeout = false;
  // `is_connect()`: the connection could not be made.
  bool connect = false;
  // The response status of a `Status` error; 0 for every other kind.
  std::uint16_t status = 0;
  // The text that ends reqwest's `source()` chain when the port carries it: a `Resolver`'s failure
  // (the BYOK address guard's `byok: destination address not allowed`); none for every other
  // cause. For the system resolver it is Asio's wording of the OS error, which upstream's is not.
  std::optional<std::string> source = std::nullopt;

  // `Error::without_url`: the same error without its URL.
  [[nodiscard]] HttpError without_url() const;
};

// reqwest's Display: `builder error`, `error sending request`, `request or response body error`,
// `error decoding response body`, `error following redirect`, `error upgrading connection`, or
// `HTTP status client error (404 Not Found)` / `HTTP status server error (…)`; each followed by
// ` for url (<url>)` when the error has a URL.
std::string to_string(const HttpError& error);

} // namespace eros::llm::http
