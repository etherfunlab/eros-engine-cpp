// SPDX-License-Identifier: MIT
#pragma once

// The crate-private items of the BYOK transport: the address guard's resolver, the byte caps of a
// BYOK hop and the redaction of its credentials. Only the library's sources and tests include it.

#include "eros/llm/http_client.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/openrouter_types.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::llm::byok {

// Bytes of a non-2xx response body a BYOK hop reads (spec §7.3).
inline constexpr std::size_t ERROR_BODY_MAX = std::size_t{64} * 1024;

// A BYOK hop's streamed body may carry `max(1 MiB, max_tokens × 1 KiB)` bytes (spec §7.3). The
// bound also caps everything derived from the body: the accumulated reply, the regex scrubber's
// held text, the persisted row. Past it the stream ends with one error,
// `byok: response exceeded <limit> bytes`, naming the bound only.
std::uint64_t stream_byte_limit(std::uint32_t max_tokens);

// The byte bound of a BYOK hop's streamed body, a step per item of the body: its bytes, or the
// text of a failed read. Passes the items through until more than `limit` bytes have arrived;
// then the item is the error `byok: response exceeded <limit> bytes`, and the item after it ends
// the stream (nothing). Only bytes count; an error passes through as it is. The error names the
// bound only, never the URL or the key.
class ByteCapped {
public:
  explicit ByteCapped(std::uint64_t limit) : limit_(limit) {}

  [[nodiscard]] std::optional<std::expected<std::string, std::string>>
  step(std::expected<std::string, std::string> item);

private:
  std::uint64_t limit_;
  std::uint64_t total_ = 0;
  bool tripped_ = false;
};

// At most `cap` bytes of `response`'s body, decoded as lossy UTF-8; a failed read ends it.
boost::asio::awaitable<std::string> read_capped(http::Response response, std::size_t cap);

// Every credential of one BYOK hop as it may appear in provider text (spec §8.2): the key, each
// header value, the URL, and each value in the URL's query string, raw and decoded. Longest first,
// so a URL is replaced whole before a value inside it. Values shorter than four bytes are left
// alone, the key excepted.
class Redactor {
public:
  Redactor(std::string_view api_key, const http::HeaderMap* headers, std::string_view url);

  // `text` with every credential replaced by `<redacted>`.
  [[nodiscard]] std::string apply(std::string_view text) const;

  // A parsed error body with every credential replaced, in each field. Run after parsing as well
  // as before it: a JSON-escaped credential (`sk\/x`) only reads verbatim once the envelope is
  // decoded.
  [[nodiscard]] openrouter::ParsedErrorBody apply_body(openrouter::ParsedErrorBody body) const;

private:
  std::vector<std::string> secrets_;
};

namespace detail {

// The address guard: resolves through `inner` (the system resolver when null), then drops every
// refused address; an answer with nothing left fails the lookup with
// `byok: destination address not allowed`. The client connects only to what this returns, so a
// rebinding answer cannot redirect the connection.
class GuardedResolver : public http::Resolver {
public:
  explicit GuardedResolver(std::shared_ptr<http::Resolver> inner = nullptr)
      : inner_(std::move(inner)) {}

  boost::asio::awaitable<std::expected<std::vector<boost::asio::ip::tcp::endpoint>, std::string>>
  resolve(std::string host, std::uint16_t port) override;

private:
  std::shared_ptr<http::Resolver> inner_;
};

} // namespace detail

} // namespace eros::llm::byok
