// SPDX-License-Identifier: MIT
#include "eros/store/repo/group.hpp"

#include "eros/core/group.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace group = eros::store::repo::group;
using eros::core::Uuid;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using group::MemberRefusal;

// What `operation` answers; its error fails the test.
template <class T>
asio::awaitable<T> ok(asio::awaitable<std::expected<T, eros::store::Error>> operation) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto answer = co_await std::move(operation);
  if (!answer) {
    FAIL(eros::store::to_string(answer.error()));
  }
  co_return std::move(*answer);
}

// Sessions `...001` to `...009` are text sessions of user `...c1`, each with an instance and a
// genome of its own, named `seed-<n>`; `...010` is a second session of the first one's instance,
// `...011` one of a BYOC instance, `...012` one without an instance, and `...020` another user's.
constexpr std::string_view SESSIONS = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt)
  SELECT format('00000000-0000-0000-0001-%s', lpad(n::text, 12, '0'))::uuid, 'seed-' || n, 'p'
    FROM generate_series(1, 9) n;
INSERT INTO engine.persona_instances (id, genome_id, owner_uid)
  SELECT format('00000000-0000-0000-0002-%s', lpad(n::text, 12, '0'))::uuid,
         format('00000000-0000-0000-0001-%s', lpad(n::text, 12, '0'))::uuid,
         '00000000-0000-0000-0000-0000000000c1'
    FROM generate_series(1, 9) n;
INSERT INTO engine.persona_instances (id, byoc_key, owner_uid) VALUES
  ('00000000-0000-0000-0002-000000000011', decode(repeat('ab', 32), 'hex'),
   '00000000-0000-0000-0000-0000000000c1');
INSERT INTO engine.chat_sessions (id, user_id, instance_id)
  SELECT format('00000000-0000-0000-0003-%s', lpad(n::text, 12, '0'))::uuid,
         '00000000-0000-0000-0000-0000000000c1',
         format('00000000-0000-0000-0002-%s', lpad(n::text, 12, '0'))::uuid
    FROM generate_series(1, 9) n;
INSERT INTO engine.chat_sessions (id, user_id, instance_id) VALUES
  ('00000000-0000-0000-0003-000000000010', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0002-000000000001'),
  ('00000000-0000-0000-0003-000000000011', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0002-000000000011'),
  ('00000000-0000-0000-0003-000000000012', '00000000-0000-0000-0000-0000000000c1', NULL),
  ('00000000-0000-0000-0003-000000000020', '00000000-0000-0000-0000-0000000000c2',
   '00000000-0000-0000-0000-0000000000b2');
)";

Uuid user() { return id("00000000-0000-0000-0000-0000000000c1"); }
Uuid stranger() { return id("00000000-0000-0000-0000-0000000000c2"); }
Uuid session(int n) { return id(std::format("00000000-0000-0000-0003-{:012}", n)); }
Uuid message(int n) { return id(std::format("00000000-0000-0000-0004-{:012}", n)); }

// Sessions `first` to `last`.
std::vector<Uuid> sessions(int first, int last) {
  std::vector<Uuid> out;
  for (int n = first; n <= last; ++n) {
    out.push_back(session(n));
  }
  return out;
}

std::vector<Uuid> pick(std::initializer_list<int> numbers) {
  std::vector<Uuid> out;
  out.reserve(numbers.size());
  for (const int n : numbers) {
    out.push_back(session(n));
  }
  return out;
}

std::vector<Uuid> member_sessions(const std::vector<group::GroupMember>& members) {
  std::vector<Uuid> out;
  out.reserve(members.size());
  for (const auto& member : members) {
    out.push_back(member.member_session_id);
  }
  return out;
}

asio::awaitable<Pool> group_pool(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await seeded_pool(std::move(url), std::string(SESSIONS));
}

asio::awaitable<group::Group> make(Pool pool, std::optional<std::string> title,
                                   std::vector<Uuid> members) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto made = co_await ok(group::create(pool, user(), std::move(title), std::move(members)));
  REQUIRE(made.has_value());
  co_return std::move(*made);
}

asio::awaitable<group::Group> fetch(Pool pool, Uuid group_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto found = co_await ok(group::get(pool, group_id, user()));
  co_return must(found);
}

// Why `member` was refused; none when it joined.
asio::awaitable<std::optional<MemberRefusal>> refusal(Pool pool, Uuid group_id, int member) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto added = co_await ok(group::add_member(pool, group_id, user(), session(member)));
  co_return added ? std::nullopt : std::optional<MemberRefusal>(added.error());
}

asio::awaitable<void> archive_session(Pool pool, int n) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE id = '" +
                                session(n).to_string() + "'");
}

asio::awaitable<std::int64_t> group_count(Pool pool) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await scalar<std::int64_t>(
      pool, "SELECT count(*) FROM engine.chat_sessions WHERE channel = 'group'");
}

asio::awaitable<void> life_of_a_group(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  const auto made = co_await make(pool, "周末爬山", pick({2, 1}));
  CHECK(made.user_id == user());
  CHECK(made.title == std::optional<std::string>("周末爬山"));
  // In the order given, not the ids'.
  CHECK(member_sessions(made.members) == std::vector<Uuid>{session(2), session(1)});
  CHECK(made.members.at(0).instance_id == id("00000000-0000-0000-0002-000000000002"));
  CHECK(made.members.at(0).joined_at < made.members.at(1).joined_at);
  CHECK(made.last_message == std::nullopt);
  CHECK(made.unread_count == 0);

  const auto not_owned = co_await ok(group::get(pool, made.id, stranger()));
  CHECK_FALSE(not_owned.has_value());
  const auto not_a_group = co_await ok(group::get(pool, session(1), user()));
  CHECK_FALSE(not_a_group.has_value());

  const bool not_theirs = co_await ok(group::rename(pool, made.id, stranger(), "x"));
  CHECK_FALSE(not_theirs);
  const bool renamed = co_await ok(group::rename(pool, made.id, user(), "新名字"));
  CHECK(renamed);
  const auto named = co_await fetch(pool, made.id);
  CHECK(named.title == std::optional<std::string>("新名字"));
  const bool cleared = co_await ok(group::rename(pool, made.id, user(), std::nullopt));
  CHECK(cleared);
  const auto untitled = co_await fetch(pool, made.id);
  CHECK(untitled.title == std::nullopt);

  // The last active first.
  const auto newer = co_await make(pool, std::nullopt, std::vector<Uuid>{});
  co_await run_script(pool, "UPDATE engine.chat_sessions SET last_active_at = now() + interval "
                            "'1 hour' WHERE id = '" +
                                made.id.to_string() + "'");
  const auto listed = co_await ok(group::list(pool, user()));
  REQUIRE(listed.size() == 2);
  CHECK(listed.at(0).id == made.id);
  CHECK(listed.at(0).members == made.members);
  CHECK(listed.at(1).id == newer.id);
  CHECK(listed.at(1).members.empty());
  const auto theirs = co_await ok(group::list(pool, stranger()));
  CHECK(theirs.empty());

  const bool not_archived = co_await ok(group::archive(pool, made.id, stranger()));
  CHECK_FALSE(not_archived);
  const bool archived = co_await ok(group::archive(pool, made.id, user()));
  CHECK(archived);
  const bool again = co_await ok(group::archive(pool, made.id, user()));
  CHECK_FALSE(again);
  const auto gone = co_await ok(group::get(pool, made.id, user()));
  CHECK_FALSE(gone.has_value());
  const auto left = co_await ok(group::list(pool, user()));
  CHECK(left.size() == 1);
  const auto closed = co_await refusal(pool, made.id, 3);
  CHECK(closed == MemberRefusal::NotFound);
}

asio::awaitable<void> refusals(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  const auto made = co_await make(pool, std::nullopt, sessions(1, 1));

  const auto not_theirs = co_await ok(group::add_member(pool, made.id, stranger(), session(20)));
  REQUIRE_FALSE(not_theirs.has_value());
  CHECK(not_theirs.error() == MemberRefusal::NotFound);
  const auto unknown = co_await refusal(pool, made.id, 99);
  CHECK(unknown == MemberRefusal::NotFound);
  const auto foreign = co_await refusal(pool, made.id, 20);
  CHECK(foreign == MemberRefusal::NotFound);
  const auto no_instance = co_await refusal(pool, made.id, 12);
  CHECK(no_instance == MemberRefusal::NotFound);
  const auto voice = co_await ok(
      group::add_member(pool, made.id, user(), id("00000000-0000-0000-0000-0000000000d2")));
  REQUIRE_FALSE(voice.has_value());
  CHECK(voice.error() == MemberRefusal::WrongChannel);
  const auto itself = co_await ok(group::add_member(pool, made.id, user(), made.id));
  REQUIRE_FALSE(itself.has_value());
  CHECK(itself.error() == MemberRefusal::WrongChannel);
  const auto byoc = co_await refusal(pool, made.id, 11);
  CHECK(byoc == MemberRefusal::Byoc);
  // Archived is asked before BYOC, the channel before archived.
  co_await archive_session(pool, 11);
  const auto archived = co_await refusal(pool, made.id, 11);
  CHECK(archived == MemberRefusal::Archived);
  co_await run_script(pool, "UPDATE engine.chat_sessions SET archived = true WHERE channel = "
                            "'voice'");
  const auto archived_voice = co_await ok(
      group::add_member(pool, made.id, user(), id("00000000-0000-0000-0000-0000000000d2")));
  REQUIRE_FALSE(archived_voice.has_value());
  CHECK(archived_voice.error() == MemberRefusal::WrongChannel);
  const auto twin = co_await refusal(pool, made.id, 10);
  CHECK(twin == MemberRefusal::InstanceAlreadyMember);
  const auto present = co_await refusal(pool, made.id, 1);
  CHECK(present == MemberRefusal::InstanceAlreadyMember);

  // Seven join; the eighth does not, and a seated instance is told so before the cap.
  for (int n = 2; std::cmp_less_equal(n, eros::core::MAX_GROUP_MEMBERS); ++n) {
    const auto joined = co_await refusal(pool, made.id, n);
    CHECK(joined == std::nullopt);
  }
  const auto eighth = co_await refusal(pool, made.id, 8);
  CHECK(eighth == MemberRefusal::GroupFull);
  const auto seated = co_await refusal(pool, made.id, 10);
  CHECK(seated == MemberRefusal::InstanceAlreadyMember);
  const auto members = co_await ok(group::active_members(pool, made.id));
  CHECK(member_sessions(members) == sessions(1, 7));

  // An archived member's seat is free, for the same persona and under the cap.
  co_await archive_session(pool, 1);
  const auto fresh = co_await refusal(pool, made.id, 10);
  CHECK(fresh == std::nullopt);
  const auto full_again = co_await refusal(pool, made.id, 8);
  CHECK(full_again == MemberRefusal::GroupFull);
  const auto active = co_await ok(group::active_members(pool, made.id));
  auto expected = sessions(2, 7);
  expected.push_back(session(10));
  CHECK(member_sessions(active) == expected);

  const bool not_the_owner =
      co_await ok(group::remove_member(pool, made.id, stranger(), session(2)));
  CHECK_FALSE(not_the_owner);
  const bool removed = co_await ok(group::remove_member(pool, made.id, user(), session(2)));
  CHECK(removed);
  const bool removed_again = co_await ok(group::remove_member(pool, made.id, user(), session(2)));
  CHECK_FALSE(removed_again);
  const auto takes_the_seat = co_await refusal(pool, made.id, 8);
  CHECK(takes_the_seat == std::nullopt);
}

asio::awaitable<void> create_rolls_back(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  const auto full = co_await ok(group::create(pool, user(), std::nullopt, sessions(1, 8)));
  REQUIRE_FALSE(full.has_value());
  CHECK(full.error() == MemberRefusal::GroupFull);
  const auto byoc = co_await ok(group::create(pool, user(), std::nullopt, pick({1, 11})));
  REQUIRE_FALSE(byoc.has_value());
  CHECK(byoc.error() == MemberRefusal::Byoc);
  const auto none = co_await group_count(pool);
  CHECK(none == 0);
  const auto seven = co_await make(pool, std::nullopt, sessions(1, 7));
  CHECK(member_sessions(seven.members) == sessions(1, 7));
}

asio::awaitable<void> racing_adds(std::string url) {
  using asio::experimental::awaitable_operators::operator&&;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  const auto made = co_await make(pool, std::nullopt, sessions(1, 6));
  const auto [one, two] = co_await (refusal(pool, made.id, 7) && refusal(pool, made.id, 8));
  // One of the two takes the last seat; the other waits for the group row and is refused.
  CHECK((one == std::nullopt) != (two == std::nullopt));
  CHECK((one == MemberRefusal::GroupFull || two == MemberRefusal::GroupFull));
  const auto members = co_await ok(group::active_members(pool, made.id));
  CHECK(members.size() == eros::core::MAX_GROUP_MEMBERS);
}

asio::awaitable<void> names(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  co_await archive_session(pool, 2);
  const auto found = co_await ok(group::speaker_names(pool, pick({1, 2, 11, 99})));
  CHECK(found == std::map<Uuid, std::string>{{session(1), "seed-1"}, {session(2), "seed-2"}});
  const auto none = co_await ok(group::speaker_names(pool, std::vector<Uuid>{}));
  CHECK(none.empty());
}

// Inserts the row `values` (role, content, speaker, channel, metadata, in SQL) into the group,
// sent `minutes` ago.
asio::awaitable<void> say(Pool pool, Uuid group_id, std::string values, int minutes) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await run_script(
      pool, std::format("INSERT INTO engine.chat_messages (session_id, role, content, "
                        "speaker_session_id, channel, metadata, sent_at) VALUES ('{}', {}, now() - "
                        "make_interval(mins => {}))",
                        group_id.to_string(), values, minutes));
}

asio::awaitable<void> last_message(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  const std::string speaker = "'" + session(1).to_string() + "'";
  const auto pictures = co_await make(pool, "图", sessions(1, 1));
  co_await say(pool, pictures.id, "'user', '嗨', NULL, NULL, '{}'", 40);
  co_await say(pool, pictures.id, "'assistant', '', " + speaker + ", NULL, '{\"image\": {}}'", 20);
  co_await say(pool, pictures.id, "'assistant', '', " + speaker + ", NULL, '{}'", 10);
  const auto picture = co_await fetch(pool, pictures.id);
  CHECK(must(picture.last_message).role == "assistant");
  CHECK(must(picture.last_message).speaker_session_id == std::optional<Uuid>(session(1)));
  CHECK(must(picture.last_message).preview.empty());
  CHECK(must(picture.last_message).is_image);

  // 120 characters, not bytes; a product answer is not shown.
  const auto lengthy = co_await make(pool, "长", sessions(2, 2));
  co_await say(pool, lengthy.id, "'user', repeat('字', 130), NULL, NULL, NULL", 20);
  co_await say(pool, lengthy.id, "'assistant', 'product', NULL, 'product_qa', '{}'", 10);
  const auto text = co_await fetch(pool, lengthy.id);
  std::string preview;
  for (int n = 0; n < 120; ++n) {
    preview += "字";
  }
  CHECK(must(text.last_message).role == "user");
  CHECK(must(text.last_message).speaker_session_id == std::nullopt);
  CHECK(must(text.last_message).preview == preview);
  CHECK_FALSE(must(text.last_message).is_image);

  // Newlines and vertical tabs are blank; a literal `v` is not.
  const auto blanks = co_await make(pool, "空白", sessions(3, 3));
  co_await say(pool, blanks.id, R"('user', E'\n  v嗨v  \n', NULL, NULL, '{}')", 30);
  co_await say(pool, blanks.id, R"('assistant', E'\n\t\n', NULL, NULL, '{}')", 20);
  co_await say(pool, blanks.id, R"('assistant', E'\013', NULL, NULL, '{}')", 10);
  const auto blank = co_await fetch(pool, blanks.id);
  CHECK(must(blank.last_message).preview == "v嗨v");

  const auto listed = co_await ok(group::list(pool, user()));
  REQUIRE(listed.size() == 3);
  for (const auto& entry : listed) {
    const auto single = co_await fetch(pool, entry.id);
    CHECK(entry.last_message == single.last_message);
    CHECK(entry.unread_count == single.unread_count);
  }
}

asio::awaitable<void> unread_count(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  const std::string speaker = "'" + session(1).to_string() + "'";
  const auto made = co_await make(pool, "未读", sessions(1, 1));
  co_await say(pool, made.id, "'assistant', 'read', " + speaker + ", NULL, '{}'", 60);
  co_await run_script(pool, "UPDATE engine.chat_messages SET read_at = now()");
  // Four that count: text, an image, a voice reply, and a removed member's.
  co_await say(pool, made.id, "'assistant', '嗨', " + speaker + ", NULL, NULL", 55);
  co_await say(pool, made.id, "'assistant', '', " + speaker + ", NULL, '{\"image\": {}}'", 50);
  co_await say(pool, made.id, "'assistant', '语音', " + speaker + ", 'voice', '{}'", 45);
  co_await say(pool, made.id, "'assistant', '回你', NULL, NULL, '{}'", 40);
  // Five that do not: empty, whitespace, a product answer, an error, the user's own.
  co_await say(pool, made.id, "'assistant', '', " + speaker + ", NULL, '{}'", 35);
  co_await say(pool, made.id, "'assistant', E'\\n\\t ', " + speaker + ", NULL, '{}'", 30);
  co_await say(pool, made.id, "'assistant', 'product', NULL, 'product_qa', '{}'", 25);
  co_await say(pool, made.id, "'system_error', 'boom', NULL, NULL, '{}'", 20);
  co_await say(pool, made.id, "'user', '你好', NULL, NULL, '{}'", 15);
  const auto found = co_await fetch(pool, made.id);
  CHECK(found.unread_count == 4);
  CHECK(must(found.last_message).role == "user");
}

// A user row of the group, sent at `sent_at`.
asio::awaitable<void> user_row(Pool pool, int n, Uuid group_id, std::string_view content,
                               std::string_view sent_at) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await run_script(
      pool, std::format("INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) "
                        "VALUES ('{}', '{}', 'user', '{}', '{}')",
                        message(n).to_string(), group_id.to_string(), content, sent_at));
}

asio::awaitable<bool> react(Pool pool, Uuid group_id, int row, int member, std::string emoji) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_return co_await ok(
      group::add_reaction_if_live(pool, group_id, message(row), session(member), std::move(emoji)));
}

asio::awaitable<void> reactions(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  const auto made = co_await make(pool, "庆祝", sessions(1, 4));
  co_await user_row(pool, 1, made.id, "我升职了", "2026-10-01T10:00:00Z");
  co_await user_row(pool, 2, made.id, "二", "2026-10-01T10:05:00Z");
  co_await user_row(pool, 3, session(1), "单聊里的话", "2026-10-01T10:00:00Z");
  co_await run_script(pool, "INSERT INTO engine.chat_messages (id, session_id, role, content) "
                            "VALUES ('" +
                                message(4).to_string() + "', '" + made.id.to_string() +
                                "', 'assistant', '她的话')");

  // One reaction per member and message; the first stays.
  const bool on_second = co_await react(pool, made.id, 2, 1, "🔥");
  CHECK(on_second);
  const bool first = co_await react(pool, made.id, 1, 1, "🎉");
  CHECK(first);
  const bool repeated = co_await react(pool, made.id, 1, 1, "❤️");
  CHECK_FALSE(repeated);
  const bool another = co_await react(pool, made.id, 1, 2, "❤️");
  CHECK(another);

  // Not a user row of the group, or an unknown row or member: nothing, and no error.
  const bool elsewhere = co_await react(pool, made.id, 3, 1, "🎉");
  CHECK_FALSE(elsewhere);
  const bool on_assistant = co_await react(pool, made.id, 4, 1, "🎉");
  CHECK_FALSE(on_assistant);
  const bool on_unknown = co_await react(pool, made.id, 99, 1, "🎉");
  CHECK_FALSE(on_unknown);
  const bool by_unknown = co_await react(pool, made.id, 1, 99, "🎉");
  CHECK_FALSE(by_unknown);

  // An archived member, an erased owner, an archived group.
  co_await archive_session(pool, 3);
  const bool by_archived = co_await react(pool, made.id, 1, 3, "🎉");
  CHECK_FALSE(by_archived);
  co_await run_script(pool, "INSERT INTO engine.user_erasures (user_id, erased_at) VALUES "
                            "('00000000-0000-0000-0000-0000000000c1', now())");
  const bool erased = co_await react(pool, made.id, 1, 4, "🎉");
  CHECK_FALSE(erased);
  co_await run_script(pool, "DELETE FROM engine.user_erasures");
  const bool archived = co_await ok(group::archive(pool, made.id, user()));
  CHECK(archived);
  const bool on_archived = co_await react(pool, made.id, 1, 4, "🎉");
  CHECK_FALSE(on_archived);

  // Grouped by message, the oldest first; a member whose session is gone reads as none.
  co_await run_script(pool, "DELETE FROM engine.chat_sessions WHERE id = '" +
                                session(1).to_string() + "'");
  const std::vector<Uuid> asked{message(2), message(1), message(4)};
  const auto all = co_await ok(group::reactions_for(pool, asked));
  REQUIRE(all.size() == 3);
  CHECK(all.at(0).message_id == message(1));
  CHECK(all.at(0).member_session_id == std::nullopt);
  CHECK(all.at(0).emoji == "🎉");
  CHECK(all.at(1).message_id == message(1));
  CHECK(all.at(1).member_session_id == std::optional<Uuid>(session(2)));
  CHECK(all.at(1).emoji == "❤️");
  CHECK(all.at(0).reacted_at <= all.at(1).reacted_at);
  CHECK(all.at(2).message_id == message(2));
  CHECK(all.at(2).emoji == "🔥");
  const auto none = co_await ok(group::reactions_for(pool, std::vector<Uuid>{}));
  CHECK(none.empty());
}

asio::awaitable<void> react_at(Pool pool, int row, int member, std::string_view emoji,
                               std::string_view when) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  co_await run_script(
      pool, std::format("INSERT INTO engine.chat_message_reactions (message_id, member_session_id, "
                        "emoji, reacted_at) VALUES ('{}', '{}', '{}', '{}')",
                        message(row).to_string(), session(member).to_string(), emoji, when));
}

// The emoji of the reactions the turn of `row` reads.
asio::awaitable<std::string> window(Pool pool, Uuid group_id, int row) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto seen =
      co_await ok(group::reactions_since_previous_user_row(pool, group_id, message(row)));
  std::string out;
  for (const auto& reaction : seen) {
    out += reaction.emoji;
  }
  co_return out;
}

asio::awaitable<void> reaction_window(std::string url) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const Pool pool = co_await group_pool(std::move(url));
  const auto made = co_await make(pool, "窗口", sessions(1, 4));
  const auto other = co_await make(pool, "别的群", sessions(1, 1));
  co_await user_row(pool, 1, made.id, "原话", "2026-10-01T10:00:00Z");
  co_await run_script(pool, "UPDATE engine.chat_messages SET pre_filter_content = '我升职了', "
                            "metadata = '{\"action\": {\"type\": \"hug\"}, \"image_url\": "
                            "\"https://x/y.png\"}'");
  co_await user_row(pool, 2, made.id, "这一条", "2026-10-01T11:00:00Z");
  co_await user_row(pool, 3, made.id, "下一条", "2026-10-01T12:00:00Z");
  co_await user_row(pool, 4, other.id, "那里", "2026-10-01T11:00:00Z");
  co_await run_script(pool,
                      "UPDATE engine.chat_messages SET pre_filter_content = '  ' WHERE id = '" +
                          message(2).to_string() + "'");
  // An assistant row between the first two is no bound.
  co_await run_script(pool, "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) "
                            "VALUES ('" +
                                made.id.to_string() +
                                "', 'assistant', '她的话', '2026-10-01T10:45:00Z')");

  co_await react_at(pool, 1, 3, "c", "2026-10-01T09:59:00Z");
  co_await react_at(pool, 1, 4, "d", "2026-10-01T10:00:00Z");
  co_await react_at(pool, 1, 2, "b", "2026-10-01T10:30:00Z");
  co_await react_at(pool, 1, 1, "a", "2026-10-01T10:10:00Z");
  co_await react_at(pool, 2, 1, "e", "2026-10-01T11:00:00Z");
  co_await react_at(pool, 2, 2, "f", "2026-10-01T11:30:00Z");
  co_await react_at(pool, 4, 1, "x", "2026-10-01T10:30:00Z");

  // The previous row's bound is exclusive, the current row's inclusive; the oldest first.
  const auto second =
      co_await ok(group::reactions_since_previous_user_row(pool, made.id, message(2)));
  const auto reacted = [](std::string content, bool marked, int member, std::string emoji) {
    return group::GroupReactedMessage{
        .content = std::move(content),
        .is_action = marked,
        .has_image_url = marked,
        .member_session_id = session(member),
        .emoji = std::move(emoji),
    };
  };
  CHECK(second == std::vector<group::GroupReactedMessage>{reacted("我升职了", true, 1, "a"),
                                                          reacted("我升职了", true, 2, "b"),
                                                          reacted("这一条", false, 1, "e")});
  // Without a previous user row the group's start is the lower bound.
  const auto first = co_await window(pool, made.id, 1);
  CHECK(first == "cd");
  const auto third = co_await window(pool, made.id, 3);
  CHECK(third == "f");
  // A message of another group, or none.
  const auto theirs = co_await window(pool, made.id, 4);
  CHECK(theirs.empty());
  const auto unknown = co_await window(pool, made.id, 99);
  CHECK(unknown.empty());
}

} // namespace

TEST_CASE("repo_group::create_get_list_rename_archive", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, life_of_a_group(database.url()));
}

TEST_CASE("repo_group::add_member_refusals", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, refusals(database.url()));
}

TEST_CASE("repo_group::create_rolls_back_with_a_refusal", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, create_rolls_back(database.url()));
}

TEST_CASE("repo_group::concurrent_adds_respect_the_cap", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, racing_adds(database.url()));
}

TEST_CASE("repo_group::speaker_names", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, names(database.url()));
}

TEST_CASE("repo_group::last_message", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, last_message(database.url()));
}

TEST_CASE("repo_group::unread_count", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, unread_count(database.url()));
}

TEST_CASE("repo_group::add_reaction_and_reactions_for", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reactions(database.url()));
}

TEST_CASE("repo_group::reactions_since_previous_user_row", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  run(io, reaction_window(database.url()));
}
