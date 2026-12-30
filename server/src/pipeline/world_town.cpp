// SPDX-License-Identifier: MIT
#include "pipeline/world_town.hpp"

#include "app_state.hpp"
#include "config/env.hpp"
#include "dto.hpp"
#include "log.hpp"
#include "pipeline/interval.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/world.hpp"
#include "pipeline/world_call.hpp"
#include "task.hpp"

#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/story.hpp"
#include "eros/store/repo/world.hpp"
#include "eros/store/repo/world_town.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eros::server::pipeline::world_town {

namespace asio = boost::asio;

namespace {

namespace repo = store::repo::world_town;
using core::json::JsonReader;
using llm::model_config::ResolvedWorldComment;
using llm::model_config::ResolvedWorldReply;
using store::repo::world::RosterEntry;
using world::named;

constexpr std::string_view kTarget = "eros_engine_cpp::pipeline::world_town";

// Finer than the director's tick: a post is published, and a comment answered, to this precision.
constexpr std::chrono::seconds TOWN_TICK{30};
// Posts a comment round reads, newest first.
constexpr std::int64_t TOWN_ROUND_POSTS_CAP = 10;
// Reply candidates per tick.
constexpr std::int64_t TOWN_REPLY_BATCH = 10;

constexpr std::string_view WORLD_COMMENT_RULES =
    "规则：1) 只使用给出的 post_id 和 instance_id；发帖者不评论自己的贴子。"
    "2) 评论要符合 seed 里的角色关系；贴子下有用户（user）留言时，角色可以自然回应它。"
    "3) 输出 0 到 N 条评论；没有值得评论的就输出空数组。每条评论一两句话，口语化。";
// Rule 4 of a comment round, in one of `worldview_sentence`'s wordings.
constexpr std::string_view WORLD_COMMENT_WORLDVIEW_RULE =
    "4) 评论的语气与内容必须符合 worldview 描述的世界观，不得出现与其冲突的时代或科技元素。";
constexpr std::string_view WORLD_COMMENT_WORLDVIEW_CLAUSE =
    "；角色自带的 world 是她出身的世界，与 worldview 冲突时以 worldview 为准。";
constexpr std::string_view WORLD_COMMENT_CARD_WORLD_RULE =
    "4) 每个角色评论的语气与内容必须符合她自己的 world，没有 world 的角色生活在现代，"
    "不得出现与其冲突的时代或科技元素。";
// The reply's sentence on its world, in the same three wordings.
constexpr std::string_view WORLD_REPLY_WORLDVIEW_CLAUSE =
    "语气与内容须符合 worldview 描述的世界观。";
constexpr std::string_view WORLD_REPLY_WORLD_CLAUSE =
    "；post.world 是你出身的世界，与 worldview 冲突时以 worldview 为准。";
constexpr std::string_view WORLD_REPLY_CARD_WORLD_CLAUSE =
    "语气与内容须符合 post.world 描述的世界，没有 post.world 就按现代。";

std::vector<core::Value> read_comment_round_output(JsonReader& reader) {
  static constexpr std::array<std::string_view, 1> kFields{"comments"};
  static constexpr std::array kDefaults{false};
  std::optional<std::vector<core::Value>> comments;
  dto::read_struct(reader, "struct CommentRoundOutput", kFields, kDefaults, false,
                   [&](std::size_t) {
                     comments.emplace();
                     reader.begin_array("a sequence");
                     while (reader.next_element()) {
                       comments->push_back(reader.read_value());
                     }
                   });
  if (!comments) {
    reader.missing_field("comments");
  }
  return std::move(*comments);
}

struct RoundComment {
  core::Uuid post_id;
  core::Uuid author_instance_id;
  std::string content;
};

RoundComment read_round_comment(JsonReader& reader) {
  static constexpr std::array<std::string_view, 3> kFields{
      "post_id",
      "author_instance_id",
      "content",
  };
  static constexpr std::array kDefaults{false, false, false};
  std::optional<core::Uuid> post_id;
  std::optional<core::Uuid> author_instance_id;
  std::optional<std::string> content;
  dto::read_struct(reader, "struct RoundComment", kFields, kDefaults, false, [&](std::size_t i) {
    if (i == 2) {
      content = reader.read_string();
    } else {
      (i == 0 ? post_id : author_instance_id) = core::json::read_uuid(reader);
    }
  });
  if (!post_id) {
    reader.missing_field("post_id");
  }
  if (!author_instance_id) {
    reader.missing_field("author_instance_id");
  }
  if (!content) {
    reader.missing_field("content");
  }
  return {
      .post_id = *post_id,
      .author_instance_id = *author_instance_id,
      .content = std::move(*content),
  };
}

// One line of a thread; the user has no name.
core::Value comment_value(const repo::FeedComment& comment) {
  core::Value out = core::Value::object();
  out["author"] = comment.author_name.value_or("user");
  out["content"] = comment.content;
  return out;
}

// The owner's seed, `{}` for a world without one.
asio::awaitable<std::expected<core::Value, std::string>> load_seed(store::Pool pool,
                                                                   core::Uuid owner) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto seed = named("seed load failed", co_await store::repo::world::load_seed(pool, owner));
  if (!seed) {
    co_return std::unexpected(std::move(seed.error()));
  }
  if (!*seed) {
    co_return core::Value::object();
  }
  co_return std::move(**seed);
}

// Writes the entries of a round's answer that hold up; the number written.
asio::awaitable<std::expected<std::size_t, std::string>>
insert_comments(store::Pool pool, core::Uuid owner, std::vector<core::Value> entries) {
  entries.resize(std::min(entries.size(), TOWN_ROUND_COMMENTS_CAP));
  std::size_t inserted = 0;
  for (const core::Value& entry : entries) {
    const auto comment = world::from_value(entry, read_round_comment);
    if (!comment) {
      log::warn(kTarget, std::format("world_town: malformed round comment dropped owner={}",
                                     owner.to_string()));
      continue;
    }
    std::string content(core::trim(comment->content));
    if (content.empty()) {
      continue;
    }
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    const auto written =
        named("round comment insert failed",
              co_await repo::insert_round_comment(pool, owner, comment->post_id,
                                                  comment->author_instance_id, std::move(content)));
    if (!written) {
      co_return std::unexpected(written.error());
    }
    if (*written) {
      ++inserted;
    } else {
      log::warn(kTarget,
                std::format("world_town: invalid round comment dropped owner={} post={} author={}",
                            owner.to_string(), comment->post_id.to_string(),
                            comment->author_instance_id.to_string()));
    }
  }
  co_return inserted;
}

// The comment rounds that are due.
asio::awaitable<void> run_comment_rounds(AppState state, ResolvedWorldComment resolved) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto owners = co_await repo::list_round_candidates(
      state.pool, std::chrono::duration<double>(static_cast<double>(resolved.round_secs)));
  if (!owners) {
    log::warn(kTarget, std::format("world_town: round candidate scan failed: {}",
                                   store::to_string(owners.error())));
    co_return;
  }
  for (const core::Uuid owner : *owners) {
    const auto done = co_await run_comment_round(state, resolved, owner);
    if (!done) {
      log::warn(kTarget, std::format("world_town: comment round failed: {} owner={}", done.error(),
                                     owner.to_string()));
    }
  }
}

// The user's comments that wait for an answer.
asio::awaitable<void> run_replies(AppState state, ResolvedWorldReply resolved) {
  using Seconds = std::chrono::duration<double>;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto candidates = co_await repo::list_reply_candidates(
      state.pool, Seconds(static_cast<double>(resolved.reply_window_secs)),
      Seconds(static_cast<double>(resolved.debounce_secs)),
      Seconds(static_cast<double>(resolved.thread_cooldown_secs)), TOWN_REPLY_BATCH);
  if (!candidates) {
    log::warn(kTarget, std::format("world_town: reply candidate scan failed: {}",
                                   store::to_string(candidates.error())));
    co_return;
  }
  for (const repo::ReplyCandidate& candidate : *candidates) {
    const auto done = co_await run_reply(state, resolved, candidate);
    if (!done) {
      log::warn(kTarget, std::format("world_town: reply failed: {} post={}", done.error(),
                                     candidate.post_id.to_string()));
    }
  }
}

asio::awaitable<void> run_sweeper(AppState state, std::optional<ResolvedWorldComment> comment,
                                  std::optional<ResolvedWorldReply> reply) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  Interval tick(executor, TOWN_TICK);
  for (;;) {
    co_await tick.tick();
    co_await run_tick(state, comment, reply);
  }
}

} // namespace

std::optional<std::vector<core::Value>> parse_comment_output(std::string_view raw) {
  return parse_llm_json(raw, read_comment_round_output);
}

std::string comment_round_payload(const core::Value& seed, std::span<const RosterEntry> roster,
                                  std::span<const repo::FeedPost> posts,
                                  std::span<const repo::FeedComment> comments,
                                  const std::optional<std::string>& worldview) {
  bool carries_world = false;
  core::Value personas = core::Value::array();
  for (const RosterEntry& entry : roster) {
    core::Value persona = core::Value::object();
    persona["instance_id"] = entry.instance_id.to_string();
    persona["name"] = entry.name;
    persona["personality"] =
        entry.tip_personality ? core::Value(*entry.tip_personality) : core::Value(nullptr);
    if (const auto world = scene::world_line(entry.art_metadata)) {
      persona["world"] = *world;
      carries_world = true;
    }
    personas.push_back(std::move(persona));
  }
  core::Value threads = core::Value::array();
  for (const repo::FeedPost& post : posts) {
    core::Value thread = core::Value::array();
    for (const repo::FeedComment& comment : comments) {
      if (comment.post_id == post.post_id) {
        thread.push_back(comment_value(comment));
      }
    }
    core::Value out = core::Value::object();
    out["post_id"] = post.post_id.to_string();
    out["author_instance_id"] = post.instance_id.to_string();
    out["author"] = post.author_name;
    out["content"] = post.content;
    out["comments"] = std::move(thread);
    threads.push_back(std::move(out));
  }
  core::Value data = core::Value::object();
  data["seed"] = seed;
  data["personas"] = std::move(personas);
  data["posts"] = std::move(threads);
  if (worldview) {
    data["worldview"] = *worldview;
  }
  return std::format(
      "为这个世界的贴文串生成新一轮评论。\n\n{}\n\n{}{}", core::json::pretty_text(data),
      WORLD_COMMENT_RULES,
      world::worldview_sentence(worldview.has_value(), carries_world, WORLD_COMMENT_WORLDVIEW_RULE,
                                WORLD_COMMENT_WORLDVIEW_CLAUSE, WORLD_COMMENT_CARD_WORLD_RULE));
}

std::string reply_payload(const core::Value& seed, const repo::FeedPost& post,
                          std::span<const repo::FeedComment> thread,
                          const std::optional<std::string>& worldview,
                          const std::optional<std::string>& world) {
  core::Value own = core::Value::object();
  own["author"] = post.author_name;
  own["content"] = post.content;
  if (world) {
    own["world"] = *world;
  }
  core::Value lines = core::Value::array();
  for (const repo::FeedComment& comment : thread) {
    lines.push_back(comment_value(comment));
  }
  core::Value data = core::Value::object();
  data["seed"] = seed;
  data["post"] = std::move(own);
  data["thread"] = std::move(lines);
  if (worldview) {
    data["worldview"] = *worldview;
  }
  return std::format("你是贴文作者「{}」。用户（author 为 user 的留言）在你的贴文下留了言，"
                     "请以作者身份自然回应最近的用户留言。只输出评论正文，一两句话，口语化，"
                     "{}\n\n{}",
                     post.author_name,
                     world::worldview_sentence(
                         worldview.has_value(), world.has_value(), WORLD_REPLY_WORLDVIEW_CLAUSE,
                         WORLD_REPLY_WORLD_CLAUSE, WORLD_REPLY_CARD_WORLD_CLAUSE),
                     core::json::pretty_text(data));
}

core::Value world_comment_response_format() {
  return core::json::parse_value(R"({
    "type": "json_schema",
    "json_schema": {
      "name": "world_comment_round",
      "strict": false,
      "schema": {
        "type": "object",
        "required": ["comments"],
        "properties": {
          "comments": {
            "type": "array",
            "items": {
              "type": "object",
              "required": ["post_id", "author_instance_id", "content"],
              "properties": {
                "post_id": { "type": "string" },
                "author_instance_id": { "type": "string" },
                "content": { "type": "string" }
              }
            }
          }
        }
      }
    }
  })")
      .value();
}

asio::awaitable<std::expected<void, std::string>>
run_comment_round(AppState state, ResolvedWorldComment resolved, core::Uuid owner) {
  const store::Pool pool = state.pool;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto claimed = named(
      "round CAS failed",
      co_await repo::claim_comment_round(
          pool, owner, std::chrono::duration<double>(static_cast<double>(resolved.round_secs))));
  if (!claimed) {
    co_return std::unexpected(claimed.error());
  }
  if (!*claimed) {
    // Taken by another worker, or no longer due.
    co_return std::expected<void, std::string>{};
  }
  const auto active = named("activity check failed",
                            co_await repo::has_town_activity_since(pool, owner, **claimed));
  if (!active) {
    co_return std::unexpected(active.error());
  }
  if (!*active) {
    co_return std::expected<void, std::string>{};
  }

  const auto worldview =
      named("worldview load failed", co_await store::repo::world::worldview_state(pool, owner));
  if (!worldview) {
    co_return std::unexpected(worldview.error());
  }
  const auto seed = co_await load_seed(pool, owner);
  if (!seed) {
    co_return std::unexpected(seed.error());
  }
  const auto roster =
      named("roster load failed", co_await store::repo::world::list_active_roster(
                                      pool, owner, std::numeric_limits<std::uint8_t>::max()));
  if (!roster) {
    co_return std::unexpected(roster.error());
  }
  if (roster->empty()) {
    co_return std::expected<void, std::string>{};
  }
  const auto posts =
      named("posts load failed", co_await repo::round_posts(pool, owner, TOWN_ROUND_POSTS_CAP));
  if (!posts) {
    co_return std::unexpected(posts.error());
  }
  if (posts->empty()) {
    co_return std::expected<void, std::string>{};
  }
  std::vector<core::Uuid> post_ids;
  for (const repo::FeedPost& post : *posts) {
    post_ids.push_back(post.post_id);
  }
  const auto comments = named("threads load failed",
                              co_await repo::list_comments_for_posts(pool, std::move(post_ids)));
  if (!comments) {
    co_return std::unexpected(comments.error());
  }

  auto request = world::world_request(
      resolved, resolved.comment_prompt, "world_comment", world::WORLD_AUDIT_USER,
      comment_round_payload(*seed, *roster, *posts, *comments, worldview->custom));
  if (resolved.structured_output) {
    request.response_format = world_comment_response_format();
  }
  const auto reply = co_await world::complete(state, std::move(request));
  if (!reply) {
    co_return std::unexpected(reply.error());
  }
  auto entries = parse_comment_output(*reply);
  if (!entries) {
    co_return std::unexpected("world_comment output did not parse");
  }
  const auto inserted = co_await insert_comments(pool, owner, std::move(*entries));
  if (!inserted) {
    co_return std::unexpected(inserted.error());
  }
  if (*inserted > 0) {
    log::info(kTarget, std::format("world_town: comment round persisted owner={} inserted={}",
                                   owner.to_string(), *inserted));
  }
  co_return std::expected<void, std::string>{};
}

asio::awaitable<std::expected<void, std::string>>
run_reply(AppState state, ResolvedWorldReply resolved, repo::ReplyCandidate candidate) {
  const store::Pool pool = state.pool;
  // Two workers may each read the last free reply of the day: the cap is not exact.
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto spent = named("daily cap count failed",
                           co_await repo::count_replies_today(pool, candidate.owner_uid));
  if (!spent) {
    co_return std::unexpected(spent.error());
  }
  if (*spent >= std::int64_t{resolved.daily_cap}) {
    co_return std::expected<void, std::string>{};
  }
  const auto worldview =
      named("worldview load failed",
            co_await store::repo::world::worldview_state(pool, candidate.owner_uid));
  if (!worldview) {
    co_return std::unexpected(worldview.error());
  }
  const auto claimed =
      named("cooldown CAS failed",
            co_await repo::claim_reply_cooldown(
                pool, candidate.post_id,
                std::chrono::duration<double>(static_cast<double>(resolved.thread_cooldown_secs))));
  if (!claimed) {
    co_return std::unexpected(claimed.error());
  }
  if (!*claimed) {
    // Cooling down, or another worker's.
    co_return std::expected<void, std::string>{};
  }

  const auto seed = co_await load_seed(pool, candidate.owner_uid);
  if (!seed) {
    co_return std::unexpected(seed.error());
  }
  const auto post = named("post load failed", co_await repo::get_post(pool, candidate.post_id));
  if (!post) {
    co_return std::unexpected(post.error());
  }
  if (!*post) {
    co_return std::expected<void, std::string>{};
  }
  std::vector<core::Uuid> post_ids(1, candidate.post_id);
  const auto thread = named("thread load failed",
                            co_await repo::list_comments_for_posts(pool, std::move(post_ids)));
  if (!thread) {
    co_return std::unexpected(thread.error());
  }
  const auto author =
      named("author load failed",
            co_await store::repo::story::instance_persona(pool, candidate.author_instance_id));
  if (!author) {
    co_return std::unexpected(author.error());
  }
  const auto world = *author ? scene::world_line((*author)->art_metadata) : std::nullopt;

  auto request =
      world::world_request(resolved, resolved.reply_prompt, "world_reply", world::WORLD_AUDIT_USER,
                           reply_payload(*seed, **post, *thread, worldview->custom, world));
  const auto reply = co_await world::complete(state, std::move(request));
  if (!reply) {
    co_return std::unexpected(reply.error());
  }
  std::string content(core::trim(*reply));
  if (content.empty()) {
    co_return std::unexpected("world_reply returned empty content");
  }
  const auto inserted =
      named("reply insert failed",
            co_await repo::insert_reply_comment(pool, candidate.post_id,
                                                candidate.author_instance_id, std::move(content)));
  if (!inserted) {
    co_return std::unexpected(inserted.error());
  }
  if (!*inserted) {
    log::warn(kTarget,
              std::format("world_town: reply dropped — worldview era changed mid-flight post={}",
                          candidate.post_id.to_string()));
  }
  co_return std::expected<void, std::string>{};
}

asio::awaitable<void> run_tick(AppState state, std::optional<ResolvedWorldComment> comment,
                               std::optional<ResolvedWorldReply> reply) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto published = co_await repo::publish_due(state.pool);
  if (!published) {
    log::warn(kTarget, std::format("world_town: publish scan failed: {}",
                                   store::to_string(published.error())));
  } else if (*published > 0) {
    log::info(kTarget, std::format("world_town: posts published published={}", *published));
  }
  if (comment) {
    co_await run_comment_rounds(state, std::move(*comment));
  }
  if (reply) {
    co_await run_replies(std::move(state), std::move(*reply));
  }
}

void start_sweeper(const asio::any_io_executor& executor, AppState state) {
  const config::WorldConfig& world = state.config->world;
  if (world.disabled) {
    log::info(kTarget, "world_town sweeper disabled (WORLD_DISABLED)");
    return;
  }
  if (world.town_disabled) {
    log::info(kTarget, "world_town sweeper disabled (WORLD_TOWN_DISABLED)");
    return;
  }
  // Only the director writes posts.
  if (!state.model_config->resolve_world_director()) {
    log::info(kTarget, "world_director not configured — world_town sweeper inert");
    return;
  }
  if (world.tick.count() == 0) {
    log::info(kTarget, "world sweeper disabled (WORLD_TICK_SECS=0) — world_town sweeper inert");
    return;
  }
  auto comment = state.model_config->resolve_world_comment();
  auto reply = state.model_config->resolve_world_reply();
  log::info(kTarget, std::format("world_town sweeper starting comment_round={} reply_responder={}",
                                 comment.has_value(), reply.has_value()));
  spawn(executor, run_sweeper(std::move(state), std::move(comment), std::move(reply)));
}

} // namespace eros::server::pipeline::world_town
