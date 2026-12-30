// SPDX-License-Identifier: MIT
// A session's recent rows as the judge and the picture's composer read them.
#include "pipeline/transcript.hpp"
#include "prompt/prompt.hpp"
#include "support/app_test.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/chat.hpp"

#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::Value;
using eros::server::testing::run_until_done;
using eros::store::repo::chat::ChatMessage;
using eros::store::testing::id;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using pipeline::JudgeTranscript;

constexpr std::string_view kSession = "00000000-0000-0000-0000-0000000000d1";
constexpr std::string_view kCurrent = "00000000-0000-0000-0000-0000000000e1";

ChatMessage row(std::string_view role, std::string_view content, std::string_view metadata = "") {
  ChatMessage out{};
  out.role = role;
  out.content = content;
  if (!metadata.empty()) {
    out.metadata = Value::parse(metadata);
  }
  return out;
}

JudgeTranscript fold(const std::vector<ChatMessage>& rows, bool romance_compatible = false) {
  return pipeline::fold_transcript(rows, std::nullopt, romance_compatible);
}

// A row of the session sent `minutes` after the turn's own.
std::string stored(int minutes, std::string_view role, std::string_view content,
                   std::string_view metadata = "null", std::string_view channel = "") {
  return std::format("INSERT INTO engine.chat_messages (session_id, role, content, metadata, "
                     "channel, sent_at) VALUES ('{}', '{}', '{}', NULLIF('{}', 'null')::jsonb, "
                     "NULLIF('{}', ''), timestamptz '2026-12-01T12:00:00Z' + make_interval(mins => "
                     "{}));",
                     kSession, role, content, metadata, channel, minutes);
}

std::string current_row() {
  return std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) "
                     "VALUES ('{}', '{}', 'user', 'hi', '2026-12-01T12:00:00Z');",
                     kCurrent, kSession);
}

// The transcripts over the seeded session and `sql`.
class Session {
public:
  explicit Session(const std::string& sql)
      : pool_(run_until_done(io_, seeded_pool(database_.url(), current_row() + sql))) {}

  JudgeTranscript before() {
    return run_until_done(
        io_, pipeline::build_input_filter_transcript(pool_, id(kSession), id(kCurrent), false));
  }
  std::string text_before() {
    return run_until_done(io_,
                          pipeline::transcript_before(pool_, id(kSession), id(kCurrent), false));
  }
  std::string scene() {
    return run_until_done(io_, pipeline::recent_scene(pool_, id(kSession), false));
  }

private:
  TestDatabase database_;
  asio::io_context io_;
  eros::store::Pool pool_;
};

} // namespace

TEST_CASE("transcript::the_fold_gives_the_scene_without_captions") {
  const JudgeTranscript t = fold({
      row("user", "发张照片"),
      row("assistant", "",
          R"({"image":{"prompt":"p","caption":" 在沙滩看（日落）\n第二行 ","aspect_ratio":"3:4"}})"),
      row("assistant", "好看吗"),
      row("assistant", "", R"({"image":{"prompt":"p"}})"),
  });
  CHECK(t.transcript == "用户: 发张照片\nAI: （发送了一张图片：在沙滩看（日落）\n第二行，画幅 "
                        "3:4）\nAI: 好看吗\nAI: （发送了一张图片）");
  CHECK(t.scene == "用户: 发张照片\nAI: （发送了一张图片）\nAI: 好看吗\nAI: （发送了一张图片）");
  CHECK(t.images_in_window == 2);
  CHECK(t.last_assistant_is_image);
}

TEST_CASE("transcript::a_picture_without_all_of_its_words") {
  CHECK(fold({row("assistant", "", R"({"image":{"caption":"在天台"}})")}).transcript ==
        "AI: （发送了一张图片：在天台）");
  // The aspect ratio alone says nothing of the picture.
  CHECK(fold({row("assistant", "", R"({"image":{"caption":"  ","aspect_ratio":"1:1"}})")})
            .transcript == "AI: （发送了一张图片）");
  // A picture is the key, whatever it holds.
  const JudgeTranscript null = fold({row("assistant", "x", R"({"image":null})")});
  CHECK(null.transcript == "AI: （发送了一张图片）");
  CHECK(null.images_in_window == 1);
}

TEST_CASE("transcript::counts_images_and_the_newest_row") {
  const auto image = row("assistant", "", R"({"image":{"prompt":"a"}})");
  const auto text = row("assistant", "just text");
  const JudgeTranscript last = fold({image, text, image, row("user", "ok")});
  CHECK(last.images_in_window == 2);
  CHECK(last.last_assistant_is_image);
  const JudgeTranscript not_last = fold({image, text});
  CHECK(not_last.images_in_window == 1);
  CHECK_FALSE(not_last.last_assistant_is_image);
  CHECK(fold({}) == JudgeTranscript{});
}

TEST_CASE("transcript::a_stored_fkk_is_worded_for_the_pair") {
  const std::vector<ChatMessage> rows{
      row("user", "", R"({"action":{"type":"jog_together","fkk":true}})"),
      row("user", "", R"({"action":{"type":"walk_together","fkk":true}})"),
  };
  const std::string want = std::format("用户: （想和你一起慢跑）\n用户: （想和你一起散步{}）",
                                       eros::server::prompt::FKK_NAKED);
  CHECK(fold(rows, true).transcript == want);
  CHECK(fold(rows, false).transcript == want);
}

TEST_CASE("transcript::skips_a_row_a_channel_and_other_roles") {
  std::vector<ChatMessage> rows{row("user", "own"), row("assistant", "voice"),
                                row("system", "system"), row("user", "kept")};
  rows[0].id = id(kCurrent);
  rows[1].channel = "voice";
  CHECK(pipeline::fold_transcript(rows, id(kCurrent), false).transcript == "用户: kept");
}

// The turn's own row takes the newest slot of the read, and the window is still eight.
TEST_CASE("transcript::the_window_covers_eight_rows", "[db]") {
  std::string sql = stored(-9, "user", "beyond");
  sql += stored(-8, "assistant", "", R"({"image":{"prompt":"x","caption":"在沙滩"}})");
  for (int i = 7; i > 0; --i) {
    sql += stored(-i, i % 2 == 1 ? "user" : "assistant", "文字");
  }
  Session session(sql);
  const JudgeTranscript t = session.before();
  CHECK(t.images_in_window == 1);
  CHECK_FALSE(t.last_assistant_is_image);
  CHECK(std::ranges::count(t.transcript, '\n') == 7);
  CHECK_FALSE(t.transcript.contains("hi"));
  CHECK_FALSE(t.transcript.contains("beyond"));
}

// A burst that landed after the turn's row is its future: none of it is read.
TEST_CASE("transcript::is_anchored_at_the_turns_row", "[db]") {
  std::string sql = stored(-5, "user", "早前的用户消息") +
                    stored(-4, "assistant", "", R"({"image":{"prompt":"x","caption":"在沙滩"}})") +
                    stored(-3, "assistant", "语音旁路", R"({"image":{"prompt":"v"}})", "voice");
  for (int i = 1; i <= 9; ++i) {
    sql += stored(i, i % 2 == 0 ? "assistant" : "user", "burst");
  }
  Session session(sql);
  const JudgeTranscript t = session.before();
  CHECK(t.transcript == "用户: 早前的用户消息\nAI: （发送了一张图片：在沙滩）");
  CHECK(t.images_in_window == 1);
  CHECK(t.last_assistant_is_image);
  CHECK(session.text_before() == t.transcript);
}

TEST_CASE("transcript::the_recent_scene_is_the_newest_rows", "[db]") {
  Session session(stored(-1, "assistant", "", R"({"image":{"prompt":"x","caption":"在沙滩"}})") +
                  stored(1, "assistant", "later"));
  CHECK(session.scene() == "AI: （发送了一张图片）\n用户: hi\nAI: later");
}
