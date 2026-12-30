// SPDX-License-Identifier: MIT
#include "routes/world_town.hpp"

#include "app_state.hpp"
#include "cancelled.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/query.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "routes/router.hpp"

#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/repo/world_town.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/verb.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace repo = store::repo::world_town;

constexpr std::int64_t FEED_LIMIT_DEFAULT = 20;
constexpr std::int64_t FEED_LIMIT_MAX = 50;
constexpr std::size_t COMMENT_MAX_CHARS = 1000;

struct FeedQuery {
  std::optional<std::int64_t> limit;
  std::optional<std::string> cursor;
};

// `CreateCommentRequest`: its content.
std::string read_create_comment_request(core::json::JsonReader& reader) {
  static constexpr std::array<std::string_view, 1> kFields{"content"};
  static constexpr std::array kDefaults{false};
  std::optional<std::string> content;
  dto::read_struct(reader, "struct CreateCommentRequest", kFields, kDefaults, false,
                   [&](std::size_t) { content = reader.read_string(); });
  if (!content) {
    reader.missing_field("content");
  }
  return std::move(*content);
}

// The last post of a page: its `published_at` and id.
using Cursor = std::pair<core::Timestamp, core::Uuid>;

std::optional<Cursor> parse_cursor(std::string_view raw) {
  const std::size_t bar = raw.rfind('|');
  if (bar == std::string_view::npos) {
    return std::nullopt;
  }
  const auto at = core::parse_rfc3339_strict(raw.substr(0, bar));
  const auto id = core::Uuid::parse_str(raw.substr(bar + 1));
  if (!at || !id) {
    return std::nullopt;
  }
  return Cursor{*at, *id};
}

std::string cursor_text(const repo::FeedPost& post) {
  // chrono's `to_rfc3339` writes the UTC offset as `+00:00` where `format_rfc3339` writes `Z`.
  std::string at = core::format_rfc3339(post.published_at);
  at.replace(at.size() - 1, 1, "+00:00");
  return std::format("{}|{}", at, post.post_id.to_string());
}

// `FeedCommentDto`.
void write_comment(core::json::StructWriter& w, const repo::FeedComment& comment) {
  w.begin_object().field("comment_id").value(comment.comment_id.to_string());
  w.field("author_instance_id");
  w.value(comment.author_instance_id.transform(&core::Uuid::to_string));
  w.field("author_name")
      .value(comment.author_name)
      .field("content")
      .value(comment.content)
      .field("created_at")
      .value(core::format_rfc3339(comment.created_at))
      .end_object();
}

// `FeedResponse`: each post with its comments, and the next page's cursor when the page is full.
std::string feed_text(const core::Uuid& user_id, const std::vector<repo::FeedPost>& posts,
                      const std::vector<repo::FeedComment>& comments, bool full) {
  core::json::StructWriter w;
  w.begin_object().field("user_id").value(user_id.to_string()).field("posts").begin_array();
  for (const repo::FeedPost& post : posts) {
    w.begin_object()
        .field("post_id")
        .value(post.post_id.to_string())
        .field("instance_id")
        .value(post.instance_id.to_string())
        .field("author_name")
        .value(post.author_name)
        .field("content")
        .value(post.content)
        .field("published_at")
        .value(core::format_rfc3339(post.published_at))
        .field("comments")
        .begin_array();
    for (const repo::FeedComment& comment : comments) {
      if (comment.post_id == post.post_id) {
        write_comment(w, comment);
      }
    }
    w.end_array().end_object();
  }
  w.end_array().field("next_cursor");
  w.value(full ? std::optional{cursor_text(posts.back())} : std::nullopt);
  w.end_object();
  return std::move(w).text();
}

// `GET /world/town/{user_id}/feed`: empty for an owner without a town.
asio::awaitable<http::Response> get_feed(AppState state, http::Request request) {
  const auto user_id = http::path_uuid(request, "user_id");
  if (!user_id) {
    co_return http::rejection_response(user_id.error());
  }
  const auto query = http::read_query(request, http::query_field("limit", &FeedQuery::limit),
                                      http::query_field("cursor", &FeedQuery::cursor));
  if (!query) {
    co_return http::rejection_response(query.error());
  }
  if (*user_id != request.user) {
    co_return into_response(AppError::forbidden("not your data"));
  }
  const std::int64_t limit =
      std::clamp(query->limit.value_or(FEED_LIMIT_DEFAULT), std::int64_t{1}, FEED_LIMIT_MAX);
  std::optional<Cursor> cursor;
  if (query->cursor) {
    cursor = parse_cursor(*query->cursor);
    if (!cursor) {
      co_return into_response(AppError::bad_request("malformed cursor"));
    }
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto posts = co_await repo::feed_page(state.pool, *user_id, limit, cursor);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!posts) {
    co_return into_response(AppError::sqlx(posts.error()));
  }
  std::vector<core::Uuid> ids;
  for (const repo::FeedPost& post : *posts) {
    ids.push_back(post.post_id);
  }
  const auto comments = co_await repo::list_comments_for_posts(state.pool, std::move(ids));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!comments) {
    co_return into_response(AppError::sqlx(comments.error()));
  }
  const bool full = static_cast<std::int64_t>(posts->size()) == limit;
  co_return http::json_response(200, feed_text(*user_id, *posts, *comments, full));
}

// `POST /world/town/{user_id}/posts/{post_id}/comments`.
asio::awaitable<http::Response> create_comment(AppState state, http::Request request) {
  const auto user_id = http::path_uuid(request, "user_id");
  if (!user_id) {
    co_return http::rejection_response(user_id.error());
  }
  const auto post_id = http::path_uuid(request, "post_id");
  if (!post_id) {
    co_return http::rejection_response(post_id.error());
  }
  const auto caller = request.user;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto body = co_await http::json_body(std::move(request));
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  const auto comment = http::decode_json(*body, read_create_comment_request);
  if (!comment) {
    co_return http::rejection_response(comment.error());
  }
  if (*user_id != caller) {
    co_return into_response(AppError::forbidden("not your data"));
  }
  std::string content(core::trim(*comment));
  if (content.empty()) {
    co_return into_response(AppError::bad_request("content is empty"));
  }
  if (core::char_count(content) > COMMENT_MAX_CHARS) {
    co_return into_response(
        AppError::bad_request(std::format("content exceeds {} chars", COMMENT_MAX_CHARS)));
  }
  const auto created =
      co_await repo::insert_user_comment(state.pool, *user_id, *post_id, std::move(content));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!created) {
    co_return into_response(AppError::sqlx(created.error()));
  }
  if (!*created) {
    co_return into_response(AppError::not_found("post not found"));
  }
  core::json::StructWriter w;
  write_comment(w, **created);
  co_return http::json_response(200, std::move(w).text());
}

} // namespace

void world_town(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::get, "/world/town/{user_id}/feed",
      [state](http::Request request) { return get_feed(state, std::move(request)); },
      authenticated(state));
  router.add(
      boost::beast::http::verb::post, "/world/town/{user_id}/posts/{post_id}/comments",
      [state](http::Request request) { return create_comment(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
