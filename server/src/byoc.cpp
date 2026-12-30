// SPDX-License-Identifier: MIT
#include "byoc.hpp"

#include "byok.hpp"

#include <format>
#include <string>
#include <string_view>

namespace eros::server::byoc {

std::expected<std::string_view, AppError> admit(std::span<const std::string_view> keys,
                                                const boost::beast::http::request_header<>& head) {
  if (keys.empty()) {
    return std::unexpected(
        byok::pre_error(403, "byoc_forbidden", "byoc is not enabled on this deployment"));
  }
  const auto found = head.find(CALLER_SECRET_HEADER);
  std::string_view sent;
  if (found != head.end()) {
    sent = found->value();
  }
  const auto key = byok::admitted_key(keys, sent);
  if (!key) {
    return std::unexpected(
        byok::pre_error(403, "byoc_forbidden", "byoc caller secret missing or wrong"));
  }
  return *key;
}

AppError unsupported(std::string_view route) {
  return byok::pre_error(400, "byoc_unsupported",
                         std::format("{} does not serve a BYOC instance", route));
}

} // namespace eros::server::byoc
