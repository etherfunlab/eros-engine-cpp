// SPDX-License-Identifier: MIT
#include <ada.h>
#include <re2/re2.h>
#include <toml++/toml.hpp>

#include <boost/asio/ssl/context.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/ostream.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>

TEST_CASE("deps::every stage 2 dependency compiles and links") {
  SECTION("toml++") { REQUIRE(toml::parse("a = 1")["a"].value<std::int64_t>() == std::int64_t{1}); }

  SECTION("RE2") { REQUIRE(RE2("a+b").ok()); }

  SECTION("ada-url") {
    const auto url = ada::parse<ada::url_aggregator>("HTTP://Example.COM:80/a");
    REQUIRE(url.has_value());
    REQUIRE(url->get_href() == "http://example.com/a");
  }

  SECTION("Boost.Asio with OpenSSL") {
    boost::asio::ssl::context context(boost::asio::ssl::context::tls_client);
    REQUIRE_NOTHROW(context.set_default_verify_paths());
  }

  SECTION("Boost.Beast") {
    boost::beast::http::request<boost::beast::http::string_body> request(
        boost::beast::http::verb::post, "/v1/chat", 11);
    request.set(boost::beast::http::field::host, "example.com");
    request.body() = "{}";
    request.prepare_payload();

    boost::beast::flat_buffer buffer;
    {
      auto out = boost::beast::ostream(buffer);
      out << request;
    }
    const std::string wire = boost::beast::buffers_to_string(buffer.data());
    REQUIRE(wire.starts_with("POST /v1/chat HTTP/1.1\r\n"));
    REQUIRE(wire.ends_with("\r\n\r\n{}"));
  }
}
