// SPDX-License-Identifier: MIT
#include "http/router.hpp"

#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::http {

namespace asio = boost::asio;
using boost::beast::http::verb;

namespace {

asio::awaitable<Response> not_found(Request /*request*/) { co_return empty_response(404); }

// `MethodRouter::new()`'s fallback.
asio::awaitable<Response> method_not_allowed(Request /*request*/) { co_return empty_response(405); }

// One layer around the handler it wraps.
struct Layered {
  Layer layer;
  Handler next;

  asio::awaitable<Response> operator()(Request request) const {
    return layer(std::move(request), next);
  }
};

// `handler` inside `layers`, the first outermost.
Handler layered(Handler handler, const Layers& layers) {
  for (const Layer& layer : std::views::reverse(layers)) {
    handler = Layered{.layer = layer, .next = std::move(handler)};
  }
  return handler;
}

// `append_allow_header`: a method the text already holds, even within another name, is not added
// again.
void append_allow(std::string& allow, std::string_view method) {
  if (allow.empty()) {
    allow = method;
  } else if (!allow.contains(method)) {
    allow += ',';
    allow += method;
  }
}

std::vector<std::string_view> split_path(std::string_view path) {
  std::vector<std::string_view> segments;
  for (const auto segment : std::views::split(path.substr(1), '/')) {
    segments.emplace_back(segment.begin(), segment.end());
  }
  return segments;
}

} // namespace

const std::string* Request::param(std::string_view name) const {
  const auto found = std::ranges::find(params, name, &std::pair<std::string, std::string>::first);
  return found == params.end() ? nullptr : &found->second;
}

void Router::add(verb method, std::string_view pattern, Handler handler, const Layers& layers) {
  if (!pattern.starts_with('/')) {
    throw std::logic_error("Paths must start with a `/`");
  }
  std::vector<Segment> segments;
  for (const std::string_view text : split_path(pattern)) {
    const bool parameter = text.starts_with('{') && text.ends_with('}');
    segments.push_back({
        .text = std::string{parameter ? text.substr(1, text.size() - 2) : text},
        .parameter = parameter,
    });
  }
  const auto same_path = [&segments](const Route& route) {
    return std::ranges::equal(route.segments, segments, [](const Segment& a, const Segment& b) {
      return a.parameter == b.parameter && (a.parameter || a.text == b.text);
    });
  };
  auto route = std::ranges::find_if(routes_, same_path);
  if (route == routes_.end()) {
    route = routes_.insert(routes_.end(), {
                                              .segments = std::move(segments),
                                              .endpoints = {},
                                              .fallback = layered(method_not_allowed, layers),
                                              .allow = {},
                                          });
  }
  if (std::ranges::contains(route->endpoints, method, &std::pair<verb, Handler>::first)) {
    throw std::logic_error(
        std::format("Overlapping method route. Cannot add two method routes that both handle `{}`",
                    std::string_view{to_string(method)}));
  }
  route->endpoints.emplace_back(method, layered(std::move(handler), layers));
  append_allow(route->allow, to_string(method));
  if (method == verb::get) {
    append_allow(route->allow, "HEAD");
  }
}

Router::Match Router::find(verb method, std::string_view path) const {
  static const Handler kNotFound = not_found;
  // `*` and the authority form name no path.
  if (!path.starts_with('/')) {
    return {.handler = &kNotFound, .params = {}, .allow = std::nullopt};
  }
  const std::vector<std::string_view> segments = split_path(path);

  // matchit tries a literal before a parameter at each segment, and goes back to the parameter
  // when the literal leads nowhere: of the routes that match, the one whose first parameter comes
  // latest, and so on. A parameter takes an empty segment, except the last.
  const Route* best = nullptr;
  for (const Route& route : routes_) {
    if (route.segments.size() != segments.size()) {
      continue;
    }
    bool matches = true;
    for (std::size_t i = 0; i < segments.size() && matches; ++i) {
      const Segment& segment = route.segments[i];
      matches = segment.parameter ? !segments[i].empty() || i + 1 < segments.size()
                                  : segment.text == segments[i];
    }
    if (!matches) {
      continue;
    }
    const auto kinds = [](const Route& candidate) {
      return candidate.segments | std::views::transform(&Segment::parameter);
    };
    if (best == nullptr || std::ranges::lexicographical_compare(kinds(route), kinds(*best))) {
      best = &route;
    }
  }
  if (best == nullptr) {
    return {.handler = &kNotFound, .params = {}, .allow = std::nullopt};
  }

  Match match{.handler = nullptr, .params = {}, .allow = std::nullopt};
  for (std::size_t i = 0; i < segments.size(); ++i) {
    if (best->segments[i].parameter) {
      match.params.emplace_back(best->segments[i].text, segments[i]);
    }
  }
  const auto endpoint = [best](verb wanted) -> const Handler* {
    const auto found = std::ranges::find(best->endpoints, wanted, &std::pair<verb, Handler>::first);
    return found == best->endpoints.end() ? nullptr : &found->second;
  };
  match.handler = endpoint(method);
  if (match.handler == nullptr && method == verb::head) {
    match.handler = endpoint(verb::get);
  }
  if (match.handler == nullptr) {
    match.handler = &best->fallback;
    match.allow = best->allow;
  }
  return match;
}

} // namespace eros::server::http
