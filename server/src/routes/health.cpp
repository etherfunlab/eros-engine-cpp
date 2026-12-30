// SPDX-License-Identifier: MIT
#include "routes/health.hpp"

#include "eros/core/json_struct_write.hpp"
#include "eros/core/time.hpp"
#include "eros/server/build_info.hpp"
#include "http/response.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/verb.hpp>

#include <string>
#include <utility>

namespace eros::server::routes {

namespace {

boost::asio::awaitable<http::Response> healthz(http::Request /*request*/) {
  co_return http::json_response(200, health_body(core::utc_now()));
}

} // namespace

std::string health_body(core::Timestamp now) {
  // chrono's `to_rfc3339` writes the UTC offset as `+00:00` where `format_rfc3339` writes `Z`.
  std::string timestamp = core::format_rfc3339(now);
  timestamp.replace(timestamp.size() - 1, 1, "+00:00");
  core::json::StructWriter writer;
  writer.begin_object()
      .field("status")
      .value("ok")
      .field("service")
      .value("eros-engine-cpp")
      .field("version")
      .value(build_info::kVersion)
      .field("timestamp")
      .value(timestamp)
      .end_object();
  return std::move(writer).text();
}

void health(http::Router& router) {
  router.add(boost::beast::http::verb::get, "/healthz", healthz);
}

} // namespace eros::server::routes
