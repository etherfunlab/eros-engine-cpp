// SPDX-License-Identifier: MIT
// Unit tests of the HTTP value types that the goldens of `dep_http` and `error` do not reach: the
// Display of every `HttpError` kind (reqwest 0.12.28's top-level templates).

#include "eros/llm/http_error.hpp"
#include "eros/llm/http_types.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace eros::llm::http {

namespace {

HttpError error_of(HttpError::Kind kind, std::optional<std::string> url = std::nullopt) {
  return HttpError{.kind = kind, .url = std::move(url)};
}

} // namespace

TEST_CASE("http::HttpError displays the template of its kind") {
  REQUIRE(to_string(error_of(HttpError::Kind::Builder)) == "builder error");
  REQUIRE(to_string(error_of(HttpError::Kind::Request)) == "error sending request");
  REQUIRE(to_string(error_of(HttpError::Kind::Body)) == "request or response body error");
  REQUIRE(to_string(error_of(HttpError::Kind::Decode)) == "error decoding response body");
  REQUIRE(to_string(error_of(HttpError::Kind::Redirect)) == "error following redirect");
  REQUIRE(to_string(error_of(HttpError::Kind::Upgrade)) == "error upgrading connection");
}

TEST_CASE("http::HttpError appends the url it names") {
  REQUIRE(to_string(error_of(HttpError::Kind::Request, "http://127.0.0.1:9/v1/chat")) ==
          "error sending request for url (http://127.0.0.1:9/v1/chat)");
  REQUIRE(to_string(error_of(HttpError::Kind::Redirect, "https://a.example/b?c=d")) ==
          "error following redirect for url (https://a.example/b?c=d)");
}

TEST_CASE("http::HttpError of a status names the status") {
  HttpError client = error_of(HttpError::Kind::Status, "http://h/x");
  client.status = 404;
  REQUIRE(to_string(client) == "HTTP status client error (404 Not Found) for url (http://h/x)");
  HttpError server = error_of(HttpError::Kind::Status);
  server.status = 503;
  REQUIRE(to_string(server) == "HTTP status server error (503 Service Unavailable)");
}

TEST_CASE("http::HttpError::without_url drops the url and nothing else") {
  const HttpError with_url{
      .kind = HttpError::Kind::Request,
      .url = "http://h/x?key=secret",
      .timeout = true,
      .connect = true,
  };
  const HttpError stripped = with_url.without_url();
  REQUIRE(stripped.url == std::nullopt);
  REQUIRE(stripped.kind == HttpError::Kind::Request);
  REQUIRE(stripped.timeout);
  REQUIRE(stripped.connect);
  REQUIRE(to_string(stripped) == "error sending request");
  REQUIRE(with_url.url.has_value());
}

TEST_CASE("http::status_display writes the code and its reason") {
  REQUIRE(status_display(429) == "429 Too Many Requests");
  REQUIRE(status_display(570) == "570 <unknown status code>");
}

} // namespace eros::llm::http
