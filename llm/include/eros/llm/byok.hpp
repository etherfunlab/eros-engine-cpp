// SPDX-License-Identifier: MIT
#pragma once

// Bring-your-own-key transport (upstream's spec
// docs/superpowers/specs/2026-10-08-byok-chat-design.md §7–§8, in the eros-engine repository): the
// audit label, the address guard, the guarded HTTP client every BYOK hop posts through, and the
// analysis of an end user's regex rules.

#include "eros/llm/http_client.hpp"
#include "eros/llm/regex.hpp"

#include <boost/asio/ip/address.hpp>

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

namespace eros::llm::byok {

// The provider label every BYOK hop is recorded under, whatever name the end user gave their
// provider (spec §8.1).
inline constexpr std::string_view AUDIT_LABEL = "byok";

// `<id>@byok` for a BYOK slug `<id>@<name>`: the form every audit record and log line uses for a
// BYOK hop.
std::string audit_slug(std::string_view slug);

// False for every address a BYOK hop must not reach (spec §7.2): unspecified, loopback, private,
// shared, link-local, benchmarking, multicast and reserved ranges. IPv4-mapped and NAT64
// (`64:ff9b::/96`) IPv6 addresses are judged by the IPv4 address inside.
bool address_allowed(const boost::asio::ip::address& ip);

// The client every BYOK hop posts through: connect timeout 5 s, pool idle timeout 300 s, no
// redirects, no proxies (a proxy would resolve the host itself), and unless
// `allow_private_network` https only behind the address guard. The guard resolves a host name
// through the system resolver and keeps only the allowed addresses; with none left the connect
// fails, with `byok: destination address not allowed` as the error's `source`. An IP literal is
// connected to as it is.
http::Client build_http(bool allow_private_network);

// The compiled-size cap for an end user's `output_regex` pattern (spec §4.2).
inline constexpr std::size_t REGEX_SIZE_LIMIT = std::size_t{1} << 20U;

// Compiles an end user's `output_regex` pattern under `REGEX_SIZE_LIMIT`. A syntax error and a
// construct outside the regular-expression subset come back as `regex::parse` gives them; a
// pattern the regex crate might refuse as too big is `Refused` (see `Regex::compile`).
std::expected<regex::Regex, regex::Error> compile_pattern(std::string_view pattern);

// True when a strip rule `pattern` → `replacement` can never lengthen the text it rewrites (spec
// §4.2). Rules run in sequence on each other's output, so a growing rule would compound.
// `replacement` must hold no `$` (nothing expands per match) and be no longer in bytes than the
// shortest text `pattern` can match: a pattern that can match the empty string admits only the
// empty replacement, and one that can match nothing admits any. A pattern that does not parse, or
// lies outside the regular-expression subset, admits none.
bool replacement_is_non_growing(std::string_view pattern, std::string_view replacement);

} // namespace eros::llm::byok
