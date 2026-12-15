// SPDX-License-Identifier: MIT
#pragma once

// axum 0.8.9's `Router` as upstream composes it: paths matched as matchit 0.8.4 matches them, one
// method router per path, and layers that wrap a path's handlers and its 405 fallback alike.
//
// - A path no route matches is a bare 404, and no layer runs for it: the router's own fallback is
//   the last merged router's, which has no layer.
// - A matched path with no handler for the method goes to the path's fallback, a bare 405, inside
//   the path's layers. Whatever that answers carries `allow`: the path's methods in registration
//   order, each `GET` followed by `HEAD`.
// - `HEAD` runs the `GET` handler when the path has no `HEAD` of its own.

#include "http/response.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::http {

struct Request {
  boost::beast::http::request<boost::beast::http::string_body> message;
  // The route's parameters by name, each the path segment it matched, still percent-encoded.
  std::vector<std::pair<std::string, std::string>> params;
  // The body was longer than the 2 MiB axum's body extractors read (`DefaultBodyLimit`), so
  // `message.body()` holds only part of it; a body extractor answers `payload_too_large()`.
  bool body_over_limit = false;

  // The parameter `name`, if the route has one.
  [[nodiscard]] const std::string* param(std::string_view name) const;
};

// A handler or a layered stack of them. A handler's captures live in the router, which outlives
// every request.
using Handler = std::function<boost::asio::awaitable<Response>(Request)>;

// `middleware::from_fn`: the request, and the handler it wraps, to call or not.
using Layer = std::function<boost::asio::awaitable<Response>(Request, Handler)>;

// Outermost first: the first runs first. Upstream's `.layer(a).layer(b)` is `{b, a}`.
using Layers = std::vector<Layer>;

class Router {
public:
  // `Router::route(pattern, method(handler)).layer(...)`: `pattern` is `/`-separated segments, each
  // literal or a parameter `{name}`; `layers` wrap `handler`. The layers of a path's first
  // registration also wrap its 405 fallback: upstream layers whole sub-trees, so the methods of one
  // path share theirs. A method registered twice for one path throws `std::logic_error`, as axum
  // panics.
  void add(boost::beast::http::verb method, std::string_view pattern, Handler handler,
           const Layers& layers = {});

  struct Match {
    // Owned by the router.
    const Handler* handler = nullptr;
    std::vector<std::pair<std::string, std::string>> params;
    // The `allow` header the response gets unless it already has one: set for the 405 fallback.
    std::optional<std::string> allow;
  };

  // The handler for `method` on `path`, the request target without its query.
  [[nodiscard]] Match find(boost::beast::http::verb method, std::string_view path) const;

private:
  struct Segment {
    std::string text;
    bool parameter = false;
  };
  struct Route {
    std::vector<Segment> segments;
    std::vector<std::pair<boost::beast::http::verb, Handler>> endpoints;
    Handler fallback;
    std::string allow;
  };

  std::vector<Route> routes_;
};

} // namespace eros::server::http
