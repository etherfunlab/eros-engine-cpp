// SPDX-License-Identifier: MIT
#pragma once

// The proxies a client built with reqwest 0.12.28's defaults takes from the environment: hyper-util
// 0.1.20's `proxy::matcher` (`Matcher::from_system`, which without the `client-proxy-system`
// feature reads the environment only), as reqwest's system `Matcher` wraps it.

#include "http_uri.hpp"

#include <boost/asio/ip/address.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace eros::llm::http::detail {

// `IpAddr::from_str` of Rust's standard library: dotted-quad IPv4 without leading zeros, or IPv6
// (an embedded IPv4 address at its end allowed), nothing before or after.
std::optional<boost::asio::ip::address> parse_ip_addr(std::string_view text);

// `ipnet::IpNet` (2.12.2): an address and a prefix length. Its parser is older than the standard
// library's: an IPv4 octet may have leading zeros, and `::` may stand for no group at all.
struct IpNet {
  boost::asio::ip::address address;
  std::uint8_t prefix_len = 0;

  // `IpNet::contains`: an address of the same family inside the network.
  [[nodiscard]] bool contains(const boost::asio::ip::address& ip) const;
};

// `IpNet::from_str`: `<address>/<prefix length>`, IPv4 tried first.
std::optional<IpNet> parse_ip_net(std::string_view text);

// `NoProxy`: the hosts that bypass the proxy, curl's rules. Entries are comma-separated and
// trimmed; an IP network or address matches addresses (`*` never matches an address); anything
// else is a domain matching itself and its subdomains, a leading dot ignored, ASCII case ignored,
// and `*` matching every domain.
class NoProxy {
public:
  NoProxy() = default;
  static NoProxy from_string(std::string_view list);

  // `host` as `http::Uri::host` gives it: an IPv6 address in brackets.
  [[nodiscard]] bool contains(std::string_view host) const;

private:
  std::vector<std::variant<boost::asio::ip::address, IpNet>> ips_;
  std::vector<std::string> domains_;
};

// `Intercept`: the proxy a destination goes through.
struct Intercept {
  // `scheme://host:port/`: the proxy variable without its user information and path.
  Uri uri;
  // `Basic base64(user:password)` from the user information of an http or https proxy.
  std::optional<std::string> basic_auth;
};

// `matcher::Builder`: the proxy variables, each the upper-case name when it is set (to anything,
// the empty text included) and valid UTF-8, else the lower-case name.
struct ProxyEnv {
  // `REQUEST_METHOD` is set: a CGI process takes no proxy at all.
  bool is_cgi = false;
  std::string all;
  std::string http;
  std::string https;
  std::string no;

  // `Builder::from_env`: `ALL_PROXY`, `HTTP_PROXY`, `HTTPS_PROXY`, `NO_PROXY` and their lower-case
  // names, read now.
  static ProxyEnv from_env();
};

// `Matcher` as `Builder::build` makes it: `HTTP_PROXY` (else `ALL_PROXY`) for http destinations,
// `HTTPS_PROXY` (else `ALL_PROXY`) for https ones. A value is a URI; without a scheme it is http;
// schemes other than http, https and the socks ones leave the variable unused.
class ProxyMatcher {
public:
  explicit ProxyMatcher(const ProxyEnv& env);

  // `Matcher::intercept`: the proxy for `dst`, none when it goes direct.
  [[nodiscard]] std::optional<Intercept> intercept(const Uri& dst) const;

private:
  std::optional<Intercept> http_;
  std::optional<Intercept> https_;
  NoProxy no_;
};

} // namespace eros::llm::http::detail
