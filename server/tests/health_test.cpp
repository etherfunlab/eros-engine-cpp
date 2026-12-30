// SPDX-License-Identifier: MIT
#include "eros/server/build_info.hpp"
#include "http/router.hpp"
#include "routes/health.hpp"
#include "support/http_server.hpp"

#include "eros/core/time.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <regex>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace http = eros::server::http;
using eros::server::build_info::kVersion;
using eros::server::testing::Client;
using eros::server::testing::TestServer;
using eros::server::testing::without_date;

std::string body_at(std::string_view rfc3339) {
  const auto now = eros::core::parse_rfc3339(rfc3339);
  REQUIRE(now);
  return eros::server::routes::health_body(now.value_or(eros::core::Timestamp{}));
}

std::string expected(std::string_view timestamp) {
  return std::format(
      R"({{"status":"ok","service":"eros-engine-cpp","version":"{}","timestamp":"{}"}})", kVersion,
      timestamp);
}

} // namespace

// Upstream's fields in its order, this implementation's name and version, and chrono's
// `to_rfc3339`: `+00:00`, and the shortest of no, 3, 6 or 9 fraction digits that is exact.
TEST_CASE("health::body_has_identity_and_plus_00_00") {
  CHECK(body_at("2026-12-15T05:12:00.123456789Z") ==
        expected("2026-12-15T05:12:00.123456789+00:00"));
  CHECK(body_at("2026-12-15T05:12:00.123456Z") == expected("2026-12-15T05:12:00.123456+00:00"));
  CHECK(body_at("2026-12-15T05:12:00.120Z") == expected("2026-12-15T05:12:00.120+00:00"));
  CHECK(body_at("2026-12-15T05:12:00Z") == expected("2026-12-15T05:12:00+00:00"));

  http::Router router;
  eros::server::routes::health(router);
  const TestServer server(std::move(router));
  Client client(server.port());
  client.send("GET /healthz HTTP/1.1\r\nhost: localhost\r\n\r\n");
  const std::string head = without_date(client.read_head());
  std::smatch length;
  REQUIRE(std::regex_search(head, length, std::regex("content-length: ([0-9]+)\r\n")));
  CHECK(head == std::format("HTTP/1.1 200 OK\r\ncontent-type: application/json\r\n"
                            "content-length: {}\r\ndate: <date>\r\n\r\n",
                            length[1].str()));
  const std::string body = client.read(std::stoul(length[1].str()));
  CHECK(std::regex_match(
      body, std::regex(std::format(R"(\{{"status":"ok","service":"eros-engine-cpp","version":"{}",)"
                                   R"("timestamp":"\d{{4}}-\d\d-\d\dT\d\d:\d\d:\d\d)"
                                   R"((\.\d{{3}}|\.\d{{6}}|\.\d{{9}})?\+00:00"\}})",
                                   kVersion))));

  // HEAD: the head with the body's length, the body left out; the connection goes on.
  client.send("HEAD /healthz HTTP/1.1\r\nhost: localhost\r\n\r\n");
  CHECK(std::regex_match(without_date(client.read_head()),
                         std::regex("HTTP/1\\.1 200 OK\r\ncontent-type: application/json\r\n"
                                    "content-length: [0-9]+\r\ndate: <date>\r\n\r\n")));
  client.send("POST /healthz HTTP/1.1\r\nhost: localhost\r\ncontent-length: 0\r\n\r\n");
  CHECK(without_date(client.read_head()) ==
        "HTTP/1.1 405 Method Not Allowed\r\nallow: GET,HEAD\r\ncontent-length: 0\r\n"
        "date: <date>\r\n\r\n");
}
