// SPDX-License-Identifier: MIT
#include "eros/llm/byok.hpp"

#include "byok_internal.hpp"
#include "eros/core/text.hpp"
#include "eros/llm/provider.hpp"
#include "eros/llm/regex.hpp"
#include "openrouter_internal.hpp"
#include "url.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::llm::byok {

namespace {

// What a redacted credential reads as in provider text.
constexpr std::string_view REDACTED = "<redacted>";

// Header and query values shorter than this are left alone: replacing a two-letter value would
// mangle ordinary text. The key is replaced at any length.
constexpr std::size_t MIN_REDACT_LEN = 4;

// Floor of a BYOK hop's streamed-body bound (spec §7.3).
constexpr std::uint64_t STREAM_BYTES_FLOOR = std::uint64_t{1} << 20U;

bool v4_allowed(const boost::asio::ip::address_v4::bytes_type& octets) {
  const unsigned a = octets[0];
  const unsigned b = octets[1];
  const unsigned c = octets[2];
  const bool refused = a == 0 || a == 10 || a == 127 || (a == 100 && (b & 0xc0U) == 64) ||
                       (a == 169 && b == 254) || (a == 172 && (b & 0xf0U) == 16) ||
                       (a == 192 && b == 0 && c == 0) || (a == 192 && b == 168) ||
                       (a == 198 && (b & 0xfeU) == 18) || a >= 224;
  return !refused;
}

} // namespace

std::string audit_slug(std::string_view slug) {
  return provider::escape_model_id(provider::bare_model_id(slug)) + "@" + std::string{AUDIT_LABEL};
}

bool address_allowed(const boost::asio::ip::address& ip) {
  if (ip.is_v4()) {
    return v4_allowed(ip.to_v4().to_bytes());
  }
  const auto v6 = ip.to_v6();
  const auto o = v6.to_bytes();
  const auto segment = [&o](std::size_t i) {
    return (unsigned{o[2 * i]} << 8U) | unsigned{o[(2 * i) + 1]};
  };
  const auto inner_v4 = [&o] {
    return boost::asio::ip::address_v4::bytes_type{o[12], o[13], o[14], o[15]};
  };
  // `Ipv6Addr::to_ipv4_mapped`: `::ffff:a.b.c.d`.
  if (v6.is_v4_mapped()) {
    return v4_allowed(inner_v4());
  }
  if (segment(0) == 0x64 && segment(1) == 0xff9b && segment(2) == 0 && segment(3) == 0 &&
      segment(4) == 0 && segment(5) == 0) {
    return v4_allowed(inner_v4());
  }
  const unsigned first = segment(0);
  const bool refused = v6.is_unspecified() || v6.is_loopback() ||
                       (first & 0xfe00U) == 0xfc00 || // fc00::/7 unique local
                       (first & 0xffc0U) == 0xfe80 || // fe80::/10 link-local
                       (first & 0xffc0U) == 0xfec0 || // fec0::/10 site-local
                       (first & 0xff00U) == 0xff00;   // ff00::/8 multicast
  return !refused;
}

http::Client build_http(bool allow_private_network) {
  http::ClientOptions options;
  options.connect_timeout = openrouter::CONNECT_TIMEOUT;
  options.pool_idle_timeout = openrouter::POOL_IDLE_TIMEOUT;
  options.redirects = http::Redirects::None;
  options.proxies_from_env = false;
  if (!allow_private_network) {
    options.https_only = true;
    options.resolver = std::make_shared<detail::GuardedResolver>();
  }
  return http::Client{std::move(options)};
}

boost::asio::awaitable<std::expected<std::vector<boost::asio::ip::tcp::endpoint>, std::string>>
detail::GuardedResolver::resolve(std::string host, std::uint16_t port) {
  std::expected<std::vector<boost::asio::ip::tcp::endpoint>, std::string> found;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  if (inner_) {
    found = co_await inner_->resolve(std::move(host), port);
  } else {
    found = co_await http::lookup_host(std::move(host), port);
  }
  if (!found) {
    co_return std::unexpected(std::move(found.error()));
  }
  std::erase_if(*found, [](const auto& endpoint) { return !address_allowed(endpoint.address()); });
  if (found->empty()) {
    co_return std::unexpected(std::string{"byok: destination address not allowed"});
  }
  co_return std::move(*found);
}

std::uint64_t stream_byte_limit(std::uint32_t max_tokens) {
  return std::max(std::uint64_t{max_tokens} * 1024U, STREAM_BYTES_FLOOR);
}

std::optional<std::expected<std::string, std::string>>
ByteCapped::step(std::expected<std::string, std::string> item) {
  if (tripped_) {
    return std::nullopt;
  }
  if (item) {
    total_ += item->size();
  }
  if (total_ > limit_) {
    tripped_ = true;
    return std::unexpected("byok: response exceeded " + std::to_string(limit_) + " bytes");
  }
  return item;
}

boost::asio::awaitable<std::string> read_capped(http::Response response, std::size_t cap) {
  std::string bytes;
  while (bytes.size() < cap) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto chunk = co_await response.chunk();
    if (!chunk || !chunk->has_value()) {
      break;
    }
    const std::string& got = **chunk;
    bytes.append(got, 0, std::min(got.size(), cap - bytes.size()));
  }
  co_return core::from_utf8_lossy(bytes);
}

Redactor::Redactor(std::string_view api_key, const http::HeaderMap* headers, std::string_view url) {
  std::vector<std::string> found{std::string{api_key}, std::string{url}};
  if (headers != nullptr) {
    for (const auto& [name, value] : headers->entries()) {
      if (core::is_valid_utf8(value)) {
        found.push_back(value);
      }
    }
  }
  if (const auto parsed = llm::detail::CrateUrl::parse(url)) {
    found.push_back(parsed->as_str());
    // `str::split('&')` of the query: every piece, the empty ones included.
    const std::string query = parsed->query();
    std::string_view rest = query;
    while (true) {
      const std::size_t amp = rest.find('&');
      const std::string_view pair = rest.substr(0, amp);
      const std::size_t equals = pair.find('=');
      found.emplace_back(equals == std::string_view::npos ? pair : pair.substr(equals + 1));
      if (amp == std::string_view::npos) {
        break;
      }
      rest.remove_prefix(amp + 1);
    }
    for (const auto& pair : parsed->query_pairs()) {
      found.push_back(pair.second);
    }
  }
  std::erase_if(found, [](const std::string& s) { return s.size() < MIN_REDACT_LEN; });
  if (!api_key.empty()) {
    found.emplace_back(api_key);
  }
  std::ranges::sort(found, [](const std::string& a, const std::string& b) {
    // The analyzer loses track of the elements the sort moves and reads a compared one as
    // moved-from. NOLINTNEXTLINE(clang-analyzer-cplusplus.Move)
    return a.size() != b.size() ? a.size() > b.size() : a < b;
  });
  const auto [first, last] = std::ranges::unique(found);
  found.erase(first, last);
  secrets_ = std::move(found);
}

std::string Redactor::apply(std::string_view text) const {
  std::string out{text};
  for (const std::string& secret : secrets_) {
    if (!out.contains(secret)) {
      continue;
    }
    // `str::replace`: every non-overlapping match, left to right.
    std::string replaced;
    std::size_t from = 0;
    for (std::size_t at = out.find(secret); at != std::string::npos; at = out.find(secret, from)) {
      replaced.append(out, from, at - from);
      replaced += REDACTED;
      from = at + secret.size();
    }
    replaced.append(out, from);
    out = std::move(replaced);
  }
  return out;
}

openrouter::ParsedErrorBody Redactor::apply_body(openrouter::ParsedErrorBody body) const {
  const auto apply_optional = [this](std::optional<std::string> s) -> std::optional<std::string> {
    if (!s) {
      return std::nullopt;
    }
    return apply(*s);
  };
  return openrouter::ParsedErrorBody{
      .code = apply_optional(std::move(body.code)),
      .error_type = apply_optional(std::move(body.error_type)),
      .provider_code = apply_optional(std::move(body.provider_code)),
      .message = apply(body.message),
  };
}

std::expected<regex::Regex, regex::Error> compile_pattern(std::string_view pattern) {
  return regex::Regex::compile(pattern, REGEX_SIZE_LIMIT);
}

bool replacement_is_non_growing(std::string_view pattern, std::string_view replacement) {
  if (replacement.contains('$')) {
    return false;
  }
  const auto hir = regex::parse(pattern);
  if (!hir) {
    return false;
  }
  const auto shortest = hir->properties().minimum_len;
  return !shortest || replacement.size() <= *shortest;
}

} // namespace eros::llm::byok
