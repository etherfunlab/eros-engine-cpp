// SPDX-License-Identifier: MIT
#include "auth/middleware.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_write.hpp"
#include "eros/core/time.hpp"
#include "http/response.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/field.hpp>

#include <algorithm>
#include <string>
#include <utility>

namespace eros::server::auth {

namespace {

namespace asio = boost::asio;

// `HeaderValue::to_str`: tabs and the printable ASCII characters only.
bool is_visible_ascii(std::string_view value) {
  return std::ranges::all_of(value, [](char c) { return c == '\t' || (c >= ' ' && c < '\x7f'); });
}

asio::awaitable<http::Response> authenticate(std::shared_ptr<const Verifier> verifier,
                                             http::Request request, http::Handler next) {
  const auto field = request.head.find(boost::beast::http::field::authorization);
  if (field == request.head.end()) {
    co_return http::empty_response(401);
  }
  constexpr std::string_view kBearer = "Bearer ";
  const std::string_view value = field->value();
  if (!is_visible_ascii(value) || !value.starts_with(kBearer)) {
    co_return http::empty_response(401);
  }
  const auto user = verifier->verify(value.substr(kBearer.size()), core::utc_now());
  if (!user) {
    co_return http::empty_response(401);
  }
  request.user = *user;
  co_return co_await next(std::move(request));
}

// `constant_time_eq`: a length check, then every byte compared.
bool constant_time_eq(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  unsigned char difference = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    difference |= static_cast<unsigned char>(static_cast<unsigned char>(a[i]) ^
                                             static_cast<unsigned char>(b[i]));
  }
  return difference == 0;
}

asio::awaitable<http::Response> gate(std::shared_ptr<const config::Env> config,
                                     http::Request request, http::Handler next) {
  const auto keys = config->keys(config::Gate::Caller);
  if (keys.empty()) {
    co_return co_await next(std::move(request));
  }
  const auto field = request.head.find(kCallerSecretHeader);
  const std::string_view sent = field == request.head.end() ? "" : field->value();
  // `admitted_key`: every key is compared, with no early exit on a match.
  bool admitted = false;
  for (const std::string_view key : keys) {
    const bool equal = constant_time_eq(sent, key);
    admitted = admitted || equal;
  }
  if (!admitted) {
    // `pre_error(StatusCode::FORBIDDEN, "caller_forbidden", ...)`, its keys in byte order.
    const core::Value body = {
        {"code", "caller_forbidden"},
        {"message", "caller secret missing or wrong"},
        {"user_message", "请求无效"},
    };
    co_return http::json_response(403, core::json::value_text(body));
  }
  co_return co_await next(std::move(request));
}

} // namespace

http::Layer require_auth(std::shared_ptr<const Verifier> verifier) {
  return [verifier = std::move(verifier)](http::Request request, http::Handler next) {
    return authenticate(verifier, std::move(request), std::move(next));
  };
}

http::Layer require_caller_secret(std::shared_ptr<const config::Env> config) {
  return [config = std::move(config)](http::Request request, http::Handler next) {
    return gate(config, std::move(request), std::move(next));
  };
}

} // namespace eros::server::auth
