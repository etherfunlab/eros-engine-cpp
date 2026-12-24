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

#include "http/rejection.hpp"
#include "http/response.hpp"

#include "eros/core/uuid.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/verb.hpp>

#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::http {

struct Request {
  boost::beast::http::request_header<> head;
  // The route's parameters by name, each the path segment it matched, still percent-encoded.
  std::vector<std::pair<std::string, std::string>> params;
  // axum's `Bytes` extractor under its 2 MiB `DefaultBodyLimit`: the whole body, read off the
  // connection now, after `HTTP/1.1 100 Continue` if the client waits for one. The rejection is
  // `payload_too_large()` once more than 2 MiB has come, whatever the length declared, and
  // `body_read_failed()` for a body that ends early or is not well framed. A request's body is read
  // once; a second call gives it empty. The body of a request no handler reads is never asked for.
  std::function<boost::asio::awaitable<std::expected<std::string, Rejection>>()> read_body;
  // Upstream's `Extension<AuthUser>`: the user id `require_auth` verified, on the authenticated
  // tree.
  std::optional<core::Uuid> user;

  // The parameter `name`, if the route has one.
  [[nodiscard]] const std::string* param(std::string_view name) const;
};

// A handler or a layered stack of them. A handler's captures live in the `std::function` that calls
// it: the router's own for an unlayered route, else the copy a layer is given as `next`.
using Handler = std::function<boost::asio::awaitable<Response>(Request)>;

// `middleware::from_fn`: the request, and the handler it wraps, to call or not. A layer must
// `co_await next(...)` inside its own coroutine frame: `next` dies with that frame, and the
// handler's captures with it.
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
