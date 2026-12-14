// SPDX-License-Identifier: MIT
#include "http_proxy.hpp"
#include "http_uri.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/http_client.hpp"
#include "eros/llm/http_error.hpp"

#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

namespace asio = boost::asio;
namespace http = eros::llm::http;
using eros::core::Value;
using eros::llm::testing::EnvGuard;
using eros::llm::testing::FakeProvider;
using http::detail::Intercept;
using http::detail::NoProxy;
using http::detail::ProxyEnv;
using http::detail::ProxyMatcher;

// The `Uri` of `text`, which must parse.
http::detail::Uri uri_of(std::string_view text) {
  auto uri = http::detail::parse_uri(text);
  if (!uri) {
    throw std::logic_error("not a URI: " + std::string{text});
  }
  return std::move(*uri);
}

// `Matcher::intercept` of `url`; it must go through a proxy.
Intercept intercept(const ProxyMatcher& matcher, std::string_view url) {
  auto intercepted = matcher.intercept(uri_of(url));
  if (!intercepted) {
    throw std::logic_error("goes direct: " + std::string{url});
  }
  return std::move(*intercepted);
}

bool goes_direct(const ProxyMatcher& matcher, std::string_view url) {
  return !matcher.intercept(uri_of(url)).has_value();
}

// The matcher of these variables; `is_cgi` is `REQUEST_METHOD` set.
ProxyMatcher matcher_of(std::string all, std::string http, std::string https, std::string no,
                        bool is_cgi = false) {
  ProxyEnv env;
  env.is_cgi = is_cgi;
  env.all = std::move(all);
  env.http = std::move(http);
  env.https = std::move(https);
  env.no = std::move(no);
  return ProxyMatcher{env};
}

std::string proxy_uri(const Intercept& proxy) { return http::detail::to_string(proxy.uri); }

std::filesystem::path test_ca() {
  return std::filesystem::path{EROS_REPO_ROOT} / "tools" / "fake-provider" / "testdata" / "ca.pem";
}

struct Reply {
  std::uint16_t status = 0;
  std::string text;
};

asio::awaitable<std::expected<Reply, http::HttpError>> get(http::ClientOptions options,
                                                           std::string url) {
  http::Client client{std::move(options)};
  auto response = co_await client.send(
      http::Request{.method = "GET", .url = std::move(url), .headers = {}, .body = ""});
  if (!response) {
    co_return std::unexpected(response.error());
  }
  const auto status = response->status();
  auto text = co_await response->text();
  if (!text) {
    co_return std::unexpected(text.error());
  }
  co_return Reply{.status = status, .text = std::move(*text)};
}

std::expected<Reply, http::HttpError> run_get(http::ClientOptions options, std::string url) {
  asio::io_context io;
  auto result = asio::co_spawn(io, get(std::move(options), std::move(url)), asio::use_future);
  io.run();
  return result.get();
}

Value serve_text(std::string_view path, std::string_view text) {
  return Value::object({
      {"match", Value::object({{"path", path}})},
      {"respond", Value::object({{"body_text", text}})},
  });
}

} // namespace

// The cases of hyper-util 0.1.20's `proxy::matcher` tests.
TEST_CASE("http::NO_PROXY and REQUEST_METHOD rules") {
  SECTION("test_domain_matcher") {
    const auto no = NoProxy::from_string(".foo.bar,bar.foo");
    for (const auto* host : {
             "foo.bar",
             "FOO.BAR",
             "www.foo.bar",
             "WWW.FOO.BAR",
             "bar.foo",
             "Bar.foo",
             "www.bar.foo",
             "WWW.BAR.FOO",
         }) {
      CHECK(no.contains(host));
    }
    CHECK(!no.contains("notfoo.bar"));
    CHECK(!no.contains("notbar.foo"));
  }
  SECTION("test_no_proxy_wildcard") { CHECK(NoProxy::from_string("*").contains("any.where")); }
  SECTION("test_no_proxy_ip_ranges") {
    const auto no = NoProxy::from_string(".foo.bar, bar.baz,10.42.1.1/24,::1,10.124.7.8,2001::/17");
    for (const auto* host : {
             "hyper.rs",
             "notfoo.bar",
             "notbar.baz",
             "10.43.1.1",
             "10.124.7.7",
             "[ffff:db8:a0b:12f0::1]",
             "[2005:db8:a0b:12f0::1]",
         }) {
      CHECK(!no.contains(host));
    }
    for (const auto* host : {
             "hello.foo.bar",
             "bar.baz",
             "foo.bar.baz",
             "foo.bar",
             "10.42.1.100",
             "[::1]",
             "[2001:db8:a0b:12f0::1]",
             "10.124.7.8",
         }) {
      CHECK(no.contains(host));
    }
  }
  SECTION("test_all_proxy") {
    const auto matcher = matcher_of("http://om.nom", "", "", "");
    CHECK(proxy_uri(intercept(matcher, "http://example.com")) == "http://om.nom/");
    CHECK(proxy_uri(intercept(matcher, "https://example.com")) == "http://om.nom/");
  }
  SECTION("test_specific_overrides_all") {
    const auto matcher = matcher_of("http://no.pe", "http://y.ep", "", "");
    CHECK(proxy_uri(intercept(matcher, "https://example.com")) == "http://no.pe/");
    CHECK(proxy_uri(intercept(matcher, "http://example.com")) == "http://y.ep/");
  }
  SECTION("test_parse_no_scheme_defaults_to_http") {
    const auto matcher = matcher_of("", "127.0.0.1:8887", "y.ep", "");
    CHECK(proxy_uri(intercept(matcher, "https://example.local")) == "http://y.ep/");
    CHECK(proxy_uri(intercept(matcher, "http://example.local")) == "http://127.0.0.1:8887/");
  }
  SECTION("test_parse_http_auth") {
    const auto matcher = matcher_of("http://Aladdin:opensesame@y.ep", "", "", "");
    const auto proxy = intercept(matcher, "https://example.local");
    CHECK(proxy_uri(proxy) == "http://y.ep/");
    CHECK(proxy.basic_auth == "Basic QWxhZGRpbjpvcGVuc2VzYW1l");
  }
  SECTION("test_parse_http_auth_without_password") {
    const auto matcher = matcher_of("http://Aladdin@y.ep", "", "", "");
    const auto proxy = intercept(matcher, "https://example.local");
    CHECK(proxy_uri(proxy) == "http://y.ep/");
    CHECK(proxy.basic_auth == "Basic QWxhZGRpbjo=");
  }
  SECTION("test_parse_http_auth_without_scheme") {
    const auto matcher = matcher_of("Aladdin:opensesame@y.ep", "", "", "");
    const auto proxy = intercept(matcher, "https://example.local");
    CHECK(proxy_uri(proxy) == "http://y.ep/");
    CHECK(proxy.basic_auth == "Basic QWxhZGRpbjpvcGVuc2VzYW1l");
  }
  SECTION("test_dont_parse_http_when_is_cgi") {
    const auto matcher = matcher_of("", "http://never.gonna.let.you.go", "", "", true);
    CHECK(goes_direct(matcher, "http://rick.roll"));
  }
  SECTION("test_domain_matcher_case_insensitive") {
    const auto no = NoProxy::from_string(".foo.bar");
    for (const auto* host : {
             "foo.bar",
             "FOO.BAR",
             "Foo.Bar",
             "www.foo.bar",
             "WWW.FOO.BAR",
             "Www.Foo.Bar",
         }) {
      CHECK(no.contains(host));
    }
  }
  SECTION("test_no_proxy_case_insensitive") {
    const auto matcher = matcher_of("http://proxy.local", "", "", ".example.com");
    for (const auto* url : {
             "http://example.com",
             "http://EXAMPLE.COM",
             "http://Example.com",
             "http://www.example.com",
             "http://WWW.EXAMPLE.COM",
             "http://Www.Example.Com",
         }) {
      CHECK(goes_direct(matcher, url));
    }
  }
  SECTION("the environment: upper-case names first, REQUEST_METHOD set turns proxies off") {
    {
      const EnvGuard env{
          {{"HTTP_PROXY", "http://upper.test"}, {"http_proxy", "http://lower.test"}}};
      CHECK(proxy_uri(intercept(ProxyMatcher{ProxyEnv::from_env()}, "http://a.test")) ==
            "http://upper.test/");
    }
    {
      const EnvGuard env{{{"HTTP_PROXY", "http://upper.test"}, {"REQUEST_METHOD", ""}}};
      CHECK(goes_direct(ProxyMatcher{ProxyEnv::from_env()}, "http://a.test"));
    }
  }
}

TEST_CASE("http::Uri splits and checks as http 1.5.0 does") {
  const auto parts = uri_of("https://u:p@[::1]:8443/a/b?q=1#frag");
  CHECK(parts.scheme == "https");
  CHECK(parts.authority == "u:p@[::1]:8443");
  CHECK(parts.path_and_query == "/a/b?q=1");
  CHECK(parts.host() == "[::1]");
  CHECK(parts.port() == 8443);
  CHECK(parts.path() == "/a/b");
  CHECK(parts.query() == "q=1");
  CHECK(http::detail::to_string(parts) == "https://u:p@[::1]:8443/a/b?q=1");

  CHECK(http::detail::to_string(uri_of("http://h")) == "http://h/");
  // An authority alone, a path alone, an unknown scheme.
  CHECK(uri_of("mailto:a@b").authority == "mailto:a@b");
  CHECK(uri_of("/only/path").path() == "/only/path");
  CHECK(uri_of("foo://h/x").scheme == "foo");
  // A space, a second `[`, an empty port after `@`.
  CHECK(!http::detail::parse_uri("http://h/a b"));
  CHECK(!http::detail::parse_uri("http://[::1/"));
  CHECK(!http::detail::parse_uri("http://u@/"));
  CHECK(!http::detail::parse_uri(std::string(65535, 'a')));
}

TEST_CASE("http::an https proxy carries a tunnel, and a forwarded request, over TLS") {
  const FakeProvider proxy{
      Value::object({{"rules", Value::array({serve_text("/v1/plain", "forwarded")})}}), true};
  const FakeProvider origin{
      Value::object({{"rules", Value::array({serve_text("/v1/x", "tunnelled")})}}), true};
  const FakeProvider plain_origin{Value::object({{"rules", Value::array()}})};
  const EnvGuard env{{{"ALL_PROXY", proxy.base_url()}}};
  http::ClientOptions options;
  options.connect_timeout = std::chrono::seconds(5);
  options.extra_ca_file = test_ca();

  // An https destination: CONNECT inside the proxy's TLS, then the origin's TLS inside that.
  const auto tunnelled = run_get(options, origin.base_url() + "/v1/x");
  REQUIRE(tunnelled.has_value());
  CHECK(tunnelled.value().text == "tunnelled");
  const auto connects = proxy.requests();
  REQUIRE(connects.size() == 1);
  CHECK(connects[0].at("method") == "CONNECT");
  CHECK(connects[0].at("path") == "127.0.0.1:" + std::to_string(origin.port()));
  REQUIRE(origin.requests().size() == 1);
  CHECK(origin.requests()[0].at("path") == "/v1/x");

  // An http destination: the request in absolute form, to the proxy over TLS.
  const auto forwarded = run_get(options, plain_origin.base_url() + "/v1/plain");
  REQUIRE(forwarded.has_value());
  CHECK(forwarded.value().text == "forwarded");
  CHECK(proxy.requests().size() == 2);
  CHECK(plain_origin.requests().empty());
}

TEST_CASE("http::a redirect from https to http sends no referer") {
  Value redirect = Value::object();
  redirect["match"]["path"] = "/r";
  redirect["times"] = 2;
  redirect["respond"]["status"] = 302;
  redirect["respond"]["headers"]["location"] = "{{query:to}}";
  const FakeProvider secure{Value::object({{"rules", Value::array({std::move(redirect)})}}), true};
  const FakeProvider plain{
      Value::object({{"rules", Value::array({serve_text("/v1/y", "landed")})}})};
  const EnvGuard env{{}};
  http::ClientOptions options;
  options.extra_ca_file = test_ca();

  const auto reply = run_get(options, secure.base_url() + "/r?to=" + plain.base_url() + "/v1/y");
  REQUIRE(reply.has_value());
  CHECK(reply.value().text == "landed");
  REQUIRE(plain.requests().size() == 1);
  CHECK(!plain.requests()[0].at("headers").contains("referer"));

  // Under `https_only` the same hop is a redirect error naming the http URL.
  options.https_only = true;
  const auto refused = run_get(options, secure.base_url() + "/r?to=" + plain.base_url() + "/v1/y");
  REQUIRE(!refused.has_value());
  CHECK(refused.error().kind == http::HttpError::Kind::Redirect);
  CHECK(http::to_string(refused.error()) ==
        "error following redirect for url (" + plain.base_url() + "/v1/y)");
}
