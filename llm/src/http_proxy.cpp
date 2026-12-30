// SPDX-License-Identifier: MIT
#include "http_proxy.hpp"

#include "eros/core/base64.hpp"
#include "eros/core/text.hpp"
#include "http_client_internal.hpp"
#include "http_uri.hpp"

#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/address_v6.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm::http::detail {

namespace {

using boost::asio::ip::address;
using boost::asio::ip::address_v4;
using boost::asio::ip::address_v6;

// The byte-cursor parser both Rust's standard library and ipnet use. Every `read_*` either
// consumes what it read and returns a value, or consumes nothing and returns none.
class Parser {
public:
  explicit Parser(std::string_view text) : text_(text) {}

  [[nodiscard]] bool at_end() const { return pos_ == text_.size(); }

  template <class F> auto atomically(F&& read) -> decltype(read()) {
    const std::size_t start = pos_;
    auto result = std::forward<F>(read)();
    if (!result) {
      pos_ = start;
    }
    return result;
  }

  bool given(char c) {
    if (pos_ < text_.size() && text_[pos_] == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  // One digit of `radix` (10 or 16), consumed.
  std::optional<std::uint32_t> digit(std::uint32_t radix) {
    if (pos_ == text_.size()) {
      return std::nullopt;
    }
    const char c = text_[pos_];
    std::uint32_t value = 0;
    if (c >= '0' && c <= '9') {
      value = static_cast<std::uint32_t>(c - '0');
    } else if (radix == 16 && c >= 'a' && c <= 'f') {
      value = static_cast<std::uint32_t>(c - 'a' + 10);
    } else if (radix == 16 && c >= 'A' && c <= 'F') {
      value = static_cast<std::uint32_t>(c - 'A' + 10);
    } else {
      return std::nullopt;
    }
    ++pos_;
    return value;
  }

  [[nodiscard]] std::optional<char> peek() const {
    return pos_ < text_.size() ? std::optional<char>{text_[pos_]} : std::nullopt;
  }

private:
  std::string_view text_;
  std::size_t pos_ = 0;
};

// The two dialects: the standard library's (`core::net::parser`) and ipnet's older copy of it.
enum class Dialect : std::uint8_t { Std, IpNet };

// `read_number`: up to `max_digits` digits below `upto`. The standard library refuses a leading
// zero in an IPv4 octet; ipnet does not.
std::optional<std::uint32_t> read_number(Parser& p, Dialect dialect, std::uint32_t radix,
                                         std::uint32_t max_digits, std::uint32_t upto,
                                         bool allow_zero_prefix) {
  return p.atomically([&] -> std::optional<std::uint32_t> {
    const bool leading_zero = p.peek() == '0';
    std::uint32_t value = 0;
    std::uint32_t digits = 0;
    while (const auto d = p.digit(radix)) {
      value = (value * radix) + *d;
      ++digits;
      if (digits > max_digits || (dialect == Dialect::IpNet && value >= upto)) {
        return std::nullopt;
      }
    }
    if (digits == 0 || value >= upto) {
      return std::nullopt;
    }
    if (dialect == Dialect::Std && !allow_zero_prefix && leading_zero && digits > 1) {
      return std::nullopt;
    }
    return value;
  });
}

std::optional<std::array<std::uint8_t, 4>> read_ipv4(Parser& p, Dialect dialect) {
  return p.atomically([&] -> std::optional<std::array<std::uint8_t, 4>> {
    std::array<std::uint8_t, 4> octets{};
    for (std::size_t i = 0; i < octets.size(); ++i) {
      if (i != 0 && !p.given('.')) {
        return std::nullopt;
      }
      const auto octet = read_number(p, dialect, 10, 3, 0x100, false);
      if (!octet) {
        return std::nullopt;
      }
      octets.at(i) = static_cast<std::uint8_t>(*octet);
    }
    return octets;
  });
}

// `read_groups`: up to `limit` groups into `groups`; how many, and whether the last two came from
// an embedded IPv4 address.
std::pair<std::size_t, bool> read_groups(Parser& p, Dialect dialect,
                                         std::array<std::uint16_t, 8>& groups, std::size_t limit) {
  for (std::size_t i = 0; i < limit; ++i) {
    if (i + 1 < limit) {
      const auto v4 = p.atomically([&] -> std::optional<std::array<std::uint8_t, 4>> {
        if (i != 0 && !p.given(':')) {
          return std::nullopt;
        }
        return read_ipv4(p, dialect);
      });
      if (v4) {
        groups.at(i) = static_cast<std::uint16_t>((unsigned{v4->at(0)} << 8U) | v4->at(1));
        groups.at(i + 1) = static_cast<std::uint16_t>((unsigned{v4->at(2)} << 8U) | v4->at(3));
        return {i + 2, true};
      }
    }
    const auto group = p.atomically([&] -> std::optional<std::uint32_t> {
      if (i != 0 && !p.given(':')) {
        return std::nullopt;
      }
      return read_number(p, dialect, 16, 4, 0x10000, true);
    });
    if (!group) {
      return {i, false};
    }
    groups.at(i) = static_cast<std::uint16_t>(*group);
  }
  return {limit, false};
}

std::optional<address_v6> read_ipv6(Parser& p, Dialect dialect) {
  return p.atomically([&] -> std::optional<address_v6> {
    std::array<std::uint16_t, 8> head{};
    const auto [head_size, head_ipv4] = read_groups(p, dialect, head, head.size());
    std::array<std::uint16_t, 8> groups = head;
    if (head_size < head.size()) {
      if (head_ipv4 || !p.given(':') || !p.given(':')) {
        return std::nullopt;
      }
      // The standard library has `::` stand for at least one group, ipnet for none or more.
      const std::size_t limit =
          dialect == Dialect::Std ? head.size() - (head_size + 1) : head.size() - head_size;
      std::array<std::uint16_t, 8> tail{};
      const auto tail_size = read_groups(p, dialect, tail, limit).first;
      groups = {};
      for (std::size_t i = 0; i < head_size; ++i) {
        groups.at(i) = head.at(i);
      }
      for (std::size_t i = 0; i < tail_size; ++i) {
        groups.at(groups.size() - tail_size + i) = tail.at(i);
      }
    }
    address_v6::bytes_type bytes{};
    for (std::size_t i = 0; i < groups.size(); ++i) {
      bytes.at(2 * i) = static_cast<unsigned char>(groups.at(i) >> 8U);
      bytes.at((2 * i) + 1) = static_cast<unsigned char>(groups.at(i) & 0xFFU);
    }
    return address_v6{bytes};
  });
}

address make_v4(const std::array<std::uint8_t, 4>& octets) {
  return address_v4{address_v4::bytes_type{octets[0], octets[1], octets[2], octets[3]}};
}

// Whether `a` and `b` agree on the first `prefix_len` bits.
template <std::size_t N>
bool same_prefix(const std::array<unsigned char, N>& a, const std::array<unsigned char, N>& b,
                 std::uint8_t prefix_len) {
  std::size_t bits = prefix_len;
  for (std::size_t i = 0; i < N && bits > 0; ++i) {
    const unsigned mask = bits >= 8 ? 0xFFU : (0xFFU << (8U - bits)) & 0xFFU;
    if ((a.at(i) & mask) != (b.at(i) & mask)) {
      return false;
    }
    bits = bits >= 8 ? bits - 8 : 0;
  }
  return true;
}

bool eq_ignore_ascii_case(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  const auto lower = [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  };
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) {
      return false;
    }
  }
  return true;
}

// `DomainMatcher::contains`.
bool domain_matches(const std::vector<std::string>& domains, std::string_view domain) {
  return std::ranges::any_of(domains, [domain](std::string_view d) {
    if (eq_ignore_ascii_case(d, domain) ||
        (d.starts_with('.') && eq_ignore_ascii_case(d.substr(1), domain))) {
      return true;
    }
    const std::size_t start = domain.size() > d.size() ? domain.size() - d.size() : 0;
    if (eq_ignore_ascii_case(domain.substr(start), d)) {
      return d.starts_with('.') || (start > 0 && domain[start - 1] == '.');
    }
    return d == "*";
  });
}

// `std::env::var(name).ok()`: none when unset or not UTF-8.
std::optional<std::string> env_var(const char* name) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the environment is read once, when a client is built.
  const char* value = std::getenv(name);
  if (value == nullptr || !core::is_valid_utf8(value)) {
    return std::nullopt;
  }
  return std::string{value};
}

// `get_first_env`: the first of the names that is set, else empty.
std::string first_env(const char* upper, const char* lower) {
  if (auto value = env_var(upper)) {
    return std::move(*value);
  }
  return env_var(lower).value_or("");
}

// `parse_env_uri`: the proxy a variable names, none when it names none usable.
std::optional<Intercept> parse_env_uri(std::string_view value) {
  const auto uri = parse_uri(value);
  if (!uri) {
    return std::nullopt;
  }
  bool httpish = false;
  std::string scheme = uri->scheme;
  if (scheme.empty()) {
    httpish = true;
    scheme = "http";
  } else if (scheme == "http" || scheme == "https") {
    httpish = true;
  } else if (scheme != "socks4" && scheme != "socks4a" && scheme != "socks5" &&
             scheme != "socks5h") {
    return std::nullopt;
  }
  if (uri->authority.empty()) {
    return std::nullopt;
  }
  Intercept intercept{.uri = Uri(), .basic_auth = std::nullopt};
  std::string_view host_port = uri->authority;
  if (const std::size_t at = host_port.find('@'); at != std::string_view::npos) {
    const std::string_view userinfo = host_port.substr(0, at);
    host_port = host_port.substr(at + 1);
    const std::size_t colon = userinfo.find(':');
    const std::string user = core::from_utf8_lossy(percent_decode(userinfo.substr(0, colon)));
    std::string credentials = user + ":";
    if (colon != std::string_view::npos) {
      credentials += core::from_utf8_lossy(percent_decode(userinfo.substr(colon + 1)));
    }
    if (httpish) {
      intercept.basic_auth = "Basic " + core::base64::encode(credentials, core::base64::STANDARD);
    }
    if (!authority_accepted(host_port)) {
      return std::nullopt;
    }
  }
  intercept.uri =
      Uri{.scheme = std::move(scheme), .authority = std::string{host_port}, .path_and_query = "/"};
  return intercept;
}

} // namespace

std::optional<address> parse_ip_addr(std::string_view text) {
  Parser p{text};
  std::optional<address> ip;
  if (const auto v4 = read_ipv4(p, Dialect::Std)) {
    ip = make_v4(*v4);
  } else if (const auto v6 = read_ipv6(p, Dialect::Std)) {
    ip = address{*v6};
  }
  if (!p.at_end()) {
    return std::nullopt;
  }
  return ip;
}

bool IpNet::contains(const boost::asio::ip::address& ip) const {
  if (address.is_v4() && ip.is_v4()) {
    return same_prefix(address.to_v4().to_bytes(), ip.to_v4().to_bytes(), prefix_len);
  }
  if (address.is_v6() && ip.is_v6()) {
    return same_prefix(address.to_v6().to_bytes(), ip.to_v6().to_bytes(), prefix_len);
  }
  return false;
}

std::optional<IpNet> parse_ip_net(std::string_view text) {
  Parser p{text};
  // `read_or` of the two `read_seq_3`s, then `read_till_eof` over the one that matched.
  auto net = p.atomically([&] -> std::optional<IpNet> {
    const auto v4 = read_ipv4(p, Dialect::IpNet);
    if (!v4 || !p.given('/')) {
      return std::nullopt;
    }
    const auto prefix = read_number(p, Dialect::IpNet, 10, 2, 33, true);
    if (!prefix) {
      return std::nullopt;
    }
    return IpNet{.address = make_v4(*v4), .prefix_len = static_cast<std::uint8_t>(*prefix)};
  });
  if (!net) {
    net = p.atomically([&] -> std::optional<IpNet> {
      const auto v6 = read_ipv6(p, Dialect::IpNet);
      if (!v6 || !p.given('/')) {
        return std::nullopt;
      }
      const auto prefix = read_number(p, Dialect::IpNet, 10, 3, 129, true);
      if (!prefix) {
        return std::nullopt;
      }
      return IpNet{.address = address{*v6}, .prefix_len = static_cast<std::uint8_t>(*prefix)};
    });
  }
  if (!net || !p.at_end()) {
    return std::nullopt;
  }
  return net;
}

NoProxy NoProxy::from_string(std::string_view list) {
  NoProxy no;
  std::size_t start = 0;
  while (true) {
    const std::size_t comma = list.find(',', start);
    const std::string_view part = core::trim(list.substr(start, comma - start));
    if (auto net = parse_ip_net(part)) {
      no.ips_.emplace_back(*net);
    } else if (auto ip = parse_ip_addr(part)) {
      no.ips_.emplace_back(*ip);
    } else if (!part.empty()) {
      no.domains_.emplace_back(part);
    }
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  return no;
}

bool NoProxy::contains(std::string_view host) const {
  if (host.starts_with('[')) {
    while (!host.empty() && (host.front() == '[' || host.front() == ']')) {
      host.remove_prefix(1);
    }
    while (!host.empty() && (host.back() == '[' || host.back() == ']')) {
      host.remove_suffix(1);
    }
  }
  if (const auto ip = parse_ip_addr(host)) {
    for (const auto& entry : ips_) {
      const bool hit = std::visit(
          [&](const auto& item) {
            if constexpr (std::is_same_v<std::decay_t<decltype(item)>, IpNet>) {
              return item.contains(*ip);
            } else {
              return item == *ip;
            }
          },
          entry);
      if (hit) {
        return true;
      }
    }
    return false;
  }
  return domain_matches(domains_, host);
}

ProxyEnv ProxyEnv::from_env() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, when a client is built.
  const bool is_cgi = std::getenv("REQUEST_METHOD") != nullptr;
  return ProxyEnv{
      .is_cgi = is_cgi,
      .all = first_env("ALL_PROXY", "all_proxy"),
      .http = first_env("HTTP_PROXY", "http_proxy"),
      .https = first_env("HTTPS_PROXY", "https_proxy"),
      .no = first_env("NO_PROXY", "no_proxy"),
  };
}

ProxyMatcher::ProxyMatcher(const ProxyEnv& env) {
  if (env.is_cgi) {
    return;
  }
  const auto all = parse_env_uri(env.all);
  http_ = parse_env_uri(env.http);
  if (!http_) {
    http_ = all;
  }
  https_ = parse_env_uri(env.https);
  if (!https_) {
    https_ = all;
  }
  no_ = NoProxy::from_string(env.no);
}

std::optional<Intercept> ProxyMatcher::intercept(const Uri& dst) const {
  const auto host = dst.host();
  if (!host || no_.contains(*host)) {
    return std::nullopt;
  }
  if (dst.scheme == "http") {
    return http_;
  }
  if (dst.scheme == "https") {
    return https_;
  }
  return std::nullopt;
}

} // namespace eros::llm::http::detail
