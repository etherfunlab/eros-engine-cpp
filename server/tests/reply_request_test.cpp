// SPDX-License-Identifier: MIT
// What a reply request is built from: upstream's tests of `pipeline/handlers.rs` for the functions
// a plain turn runs, translated, and the request itself over a migrated database and the fake
// provider.
#include "pipeline/reply_request.hpp"

#include "app_state.hpp"
#include "config/env.hpp"
#include "error.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/turn.hpp"
#include "prompt/prompt.hpp"
#include "prompt/repetition.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"
#include "timeout.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/json.hpp"
#include "eros/core/needs.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/time.hpp"
#include "eros/core/tone.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/human_insight.hpp"
#include "eros/store/repo/memory.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace chat = eros::store::repo::chat;
namespace core = eros::core;
namespace handlers = eros::server::pipeline::handlers;
namespace memory = eros::store::repo::memory;
namespace pipeline = eros::server::pipeline;
using core::Uuid;
using core::Value;
using eros::llm::testing::FakeProvider;
using eros::server::AppState;
using eros::server::repetition::Injected;
using eros::server::testing::provider_state;
using eros::server::testing::run_until_done;
using eros::store::Pool;
using eros::store::testing::id;
using eros::store::testing::must;
using eros::store::testing::run_script;
using eros::store::testing::scalar;
using eros::store::testing::seeded_pool;
using eros::store::testing::TestDatabase;
using handlers::model_facing_history;
using Texts = std::vector<std::string>;

chat::ChatMessage chat_row(std::string_view role, std::string_view content,
                           std::optional<std::string_view> metadata = std::nullopt) {
  chat::ChatMessage out;
  out.role = role;
  out.content = content;
  if (metadata) {
    out.metadata.emplace(Value::parse(*metadata));
  }
  return out;
}

chat::ChatMessage photo_row(std::string_view content, std::string_view caption) {
  return chat_row("assistant", content, std::format(R"({{"image":{{"caption":"{}"}}}})", caption));
}

Texts texts(const std::vector<Injected>& rows) {
  Texts out;
  out.reserve(rows.size());
  for (const Injected& row : rows) {
    out.push_back(row.text);
  }
  return out;
}

eros::store::repo::human_insight::HumanInsightsRow sample_human_row() {
  return {
      .user_id = Uuid{},
      .occupation = "设计师",
      .mbti_guess = "INFP",
      .love_values = "慢热",
      .emotional_needs = "被理解",
      .life_rhythm = "夜猫子",
      .interests = {"登山", "摄影"},
      .personality_traits = {"温柔"},
      .deal_breakers = {"抽烟"},
      .education = "美院",
      .education_level = "bachelor",
      .education_status = "enrolled",
      .family = "独生女，父母在杭州",
      .relationship_history = "单身两年",
      .social_pattern = "小圈子聚会",
      .future_plans = "想开工作室",
      .finance_status = "攒钱中",
      .kinks = {"束缚", "角色扮演"},
      .ideology = "偏自由派",
      .mental_health = "长期失眠",
      .updated_at = {},
  };
}

core::RecallGate gate(std::uint8_t bond, std::uint8_t chem) {
  return {.bond_tier = bond, .chem_tier = chem};
}

memory::MemoryRow memory_row(std::string_view content, std::optional<std::string> category,
                             std::optional<std::string_view> metadata = std::nullopt) {
  memory::MemoryRow out;
  out.content = content;
  out.category = std::move(category);
  if (metadata) {
    out.metadata.emplace(Value::parse(*metadata));
  }
  return out;
}

Texts profile_items(const handlers::ProfileGroups& groups) {
  Texts out;
  for (const auto& [label, items] : groups) {
    out.insert(out.end(), items.begin(), items.end());
  }
  std::ranges::sort(out);
  return out;
}

handlers::Recalled recalled(std::vector<memory::MemoryRow> grouped,
                            std::vector<memory::MemoryRow> raw, Texts relationship = {}) {
  return {
      .tier = handlers::TEXT_RECALL_TIER,
      .grouped = std::move(grouped),
      .raw = std::move(raw),
      .relationship = std::move(relationship),
  };
}

// `SEED`'s text session, its user and its persona instance.
Uuid session_id() { return id("00000000-0000-0000-0000-0000000000d1"); }
Uuid user_id() { return id("00000000-0000-0000-0000-0000000000c1"); }
Uuid instance_id() { return id("00000000-0000-0000-0000-0000000000b1"); }

core::ActionPlan plain_plan() {
  return {
      .action_type = core::ActionType::ReplyText,
      .reply_style = core::ReplyStyle::Neutral,
      .affinity_deltas = core::AffinityDeltas(),
      .energy_cost = 0.0,
      .context_hints = Texts(),
      .reply_mode = std::nullopt,
      .nudges = core::TurnNudges(),
      .clothing = std::nullopt,
      .image_caption = std::nullopt,
      .image_ref = core::ImageRef::Face,
      .aspect_ratio = std::nullopt,
      .action_response = std::nullopt,
      .refusal_free = false,
  };
}

// The decision input of a user message on the seeded session, its affinity row created.
asio::awaitable<core::DecisionInput> input_of(Pool pool, core::Event::UserMessage message) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto persona =
      (co_await eros::store::repo::persona::load_companion(pool, instance_id())).value();
  auto affinity = co_await eros::store::repo::affinity::load_or_create(pool, session_id(),
                                                                       user_id(), instance_id());
  co_return core::DecisionInput{
      .event = core::Event{std::move(message)},
      .affinity = std::move(affinity).value(),
      .persona = must(persona),
      .signals = core::ConversationSignals(),
  };
}

asio::awaitable<pipeline::ReplyRequest> request_of(AppState state, core::Event::UserMessage message,
                                                   bool render_reactions = true,
                                                   core::ActionPlan plan = plain_plan(),
                                                   core::Tone tone = core::Tone::Default,
                                                   Uuid session = session_id()) {
  const Uuid driving = message.message_id;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto input = co_await input_of(state.pool, std::move(message));
  const eros::server::prompt::NowContext now{.now = core::utc_now()};
  pipeline::turn::TurnFacts facts;
  facts.needs = "想要人陪";
  auto built = std::expected<pipeline::ReplyRequest, eros::server::AppError>{};
  if (core::on_emotional_template(tone)) {
    built = co_await pipeline::build_emotional_reply_request(
        state, std::move(input), std::move(plan), session, user_id(), instance_id(), driving, now,
        std::move(facts), tone);
  } else {
    built = co_await pipeline::build_reply_request_with(
        state, std::move(input), std::move(plan), session, user_id(), instance_id(), driving, now,
        render_reactions, std::move(facts), true, tone);
  }
  if (!built) {
    throw std::runtime_error("the reply request failed");
  }
  co_return std::move(*built);
}

// Six exchanges, "唔。这是第{i}轮回复" then "第{i}轮用户消息", a second apart, the driving user row
// `...e5`; the fifth reply repeats the sixth.
std::string six_exchanges() {
  std::string sql;
  for (int i = 0; i < 6; ++i) {
    sql += std::format(
        "INSERT INTO engine.chat_messages (session_id, role, content, sent_at) VALUES "
        "('00000000-0000-0000-0000-0000000000d1', 'assistant', '唔。这是第{}轮回复，不会被吃空。', "
        "now() - interval '1 minute' + interval '{} seconds');\n",
        i == 4 ? 5 : i, 2 * i);
    sql += std::format(
        "INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at) VALUES "
        "('00000000-0000-0000-0000-0000000000e{}', '00000000-0000-0000-0000-0000000000d1', "
        "'user', '第{}轮用户消息', now() - interval '1 minute' + interval '{} seconds');\n",
        i, i, (2 * i) + 1);
  }
  return sql;
}

constexpr std::string_view kFullInsights = R"(
INSERT INTO engine.character_insights (instance_id, location, occupation, current_situation,
  desires, vulnerabilities, habits, personal_values, likes, dislikes, relationships)
VALUES ('00000000-0000-0000-0000-0000000000b1', '公司', '策展人', '连轴转了两周', '想去海边',
  '怕被丢下', '凌晨才睡', '看重守约', '{下雨天}', '{被当小孩哄}', '{妹妹在读高三}');
)";

Texts contents(const eros::llm::openrouter::ChatRequest& request) {
  Texts out;
  for (const auto& message : request.messages) {
    out.push_back(message.content);
  }
  return out;
}

} // namespace

TEST_CASE("handlers::filter_traits") {
  const std::vector<core::PromptTrait> traits{{.tag = "a", .text = "x"}, {.tag = "b", .text = "y"}};
  const auto all = handlers::filter_traits(traits, std::nullopt);
  CHECK(all.first == traits);
  CHECK(all.second.empty());
  const auto some = handlers::filter_traits(traits, Texts{"b", "c"});
  CHECK(some.first == std::vector{traits[1]});
  CHECK(some.second == Texts{"a"});
  const auto none = handlers::filter_traits(traits, Texts{});
  CHECK(none.first.empty());
  CHECK(none.second == Texts{"a", "b"});
}

TEST_CASE("handlers::user_row_text") {
  chat::ChatMessage row = chat_row("user", "原文");
  CHECK(handlers::effective_user_text(row) == "原文");
  row.pre_filter_content = "  ";
  CHECK(handlers::effective_user_text(row) == "原文");
  row.pre_filter_content = "改写";
  CHECK(handlers::effective_user_text(row) == "改写");
  CHECK(handlers::model_facing_user_text(row, false) == "改写");
  CHECK(handlers::recall_query_text(row) == "改写");

  constexpr std::string_view described =
      R"({"image_url":"u","vision":{"description":"一只猫","scene":"客厅","ocr_text":" "}})";
  CHECK(handlers::model_facing_user_text(chat_row("user", "看", described), false) ==
        "[用户发送了一张图片]\n画面：一只猫\n场景：客厅\n\n看");
  CHECK(handlers::recall_query_text(chat_row("user", "", described)) == "一只猫");
  CHECK(handlers::recall_query_text(chat_row("user", "看", described)) == "看");
  CHECK(handlers::recall_query_text(chat_row("user", " ")).empty());

  // An action's marker goes before the text and after the picture's preamble; a stored `fkk` is
  // worded by the turn's pair.
  CHECK(handlers::model_facing_user_text(
            chat_row("user", "", R"({"action":{"type":"hug"},"vision":{"description":"一只猫"}})"),
            false) == "[用户发送了一张图片]\n画面：一只猫\n\n（想抱你）");
  const chat::ChatMessage jog = chat_row(
      "user", "跑吧", R"({"action":{"type":"jog_together","fkk":true,"response":"accept"}})");
  CHECK(handlers::model_facing_user_text(jog, false) == "（想和你一起慢跑）跑吧");
  CHECK(handlers::model_facing_user_text(jog, true) != "（想和你一起慢跑）跑吧");
}

TEST_CASE("handlers::model_facing_history") {
  SECTION("an assistant row loses its leading sentence, then its action blocks") {
    CHECK(
        texts(model_facing_history({chat_row("user", "在吗？"),
                                    chat_row("assistant", "好呀。我等你（凑近你耳边）别迟到哦。")},
                                   true, false)) == Texts{"在吗？", "我等你别迟到哦。"});
  }
  SECTION("a row that strips to nothing is left out, a blank user row is not") {
    CHECK(texts(model_facing_history({chat_row("user", "在吗"), chat_row("assistant", "唔。"),
                                      chat_row("assistant", "嗯。（转身离开）"),
                                      chat_row("assistant", "  "), chat_row("user", "怎么了")},
                                     true, false)) == Texts{"在吗", "怎么了"});
  }
  SECTION("without the strip every row stays whole") {
    CHECK(texts(model_facing_history({chat_row("user", "在吗"), chat_row("assistant", "唔。")},
                                     false, false)) == Texts{"在吗", "唔。"});
  }
  SECTION("the strip never touches a picture's marker") {
    CHECK(texts(model_facing_history(
              {photo_row("", "海边的黄昏"), photo_row("", "好美啊！夕阳（自拍）"),
               photo_row("唔。你看这个。", "海边"), photo_row("给你看~", "海边"),
               chat_row("assistant", "", R"({"image":{}})")},
              true, false)) == Texts{"[你的照片：海边的黄昏]", "[你的照片：好美啊！夕阳（自拍）]",
                                     "你看这个。\n\n[你的照片：海边]", "[你的照片：海边]",
                                     "[你的照片]"});
  }
  SECTION("rows of a channel and of an unknown role are left out") {
    chat::ChatMessage qa = chat_row("user", "这个产品是什么");
    qa.channel = "product_qa";
    CHECK(texts(model_facing_history(
              {qa, chat_row("gift_user", "礼物"), chat_row("user", "普通消息")}, true, false)) ==
          Texts{"普通消息"});
  }
}

TEST_CASE("handlers::reaction_quote_source") {
  CHECK(handlers::reaction_quote_source("唔。我在呢（笑）。", true) == "我在呢。");
  CHECK(handlers::reaction_quote_source("唔。我在呢（笑）。", false) == "唔。我在呢（笑）。");
  CHECK(handlers::reaction_quote_source("唔。", true) == "唔。");
}

TEST_CASE("handlers::apply_echo_cancellation") {
  const Uuid a = id("00000000-0000-0000-0000-000000000001");
  const Uuid b = id("00000000-0000-0000-0000-000000000002");
  const std::vector<Injected> rows{
      {.id = a, .role = "assistant", .text = "同一句话"},
      {.id = b, .role = "assistant", .text = "同一句话"},
  };
  CHECK(handlers::apply_echo_cancellation(rows, b, true, session_id()) == rows);
  CHECK(handlers::apply_echo_cancellation(rows, b, false, session_id()) == std::vector{rows[1]});
}

TEST_CASE("handlers::human_insights_to_bullets") {
  const auto row = sample_human_row();
  const Texts full{
      "职业：设计师",         "教育：美院",
      "学历：本科·在读",      "MBTI：INFP",
      "意识形态：偏自由派",   "感情观：慢热",
      "感情经历：单身两年",   "兴趣：登山、摄影",
      "情感需求：被理解",     "家庭：独生女，父母在杭州",
      "经济状况：攒钱中",     "性癖：束缚、角色扮演",
      "心理健康：长期失眠",   "作息：夜猫子",
      "社交模式：小圈子聚会", "性格特质：温柔",
      "未来计划：想开工作室",
  };
  const Texts neutral{
      "职业：设计师",         "教育：美院",         "学历：本科·在读",
      "MBTI：INFP",           "意识形态：偏自由派", "作息：夜猫子",
      "社交模式：小圈子聚会", "性格特质：温柔",     "未来计划：想开工作室",
  };
  CHECK(handlers::human_insights_to_bullets(row, core::InsightMode::Full) == full);
  CHECK(handlers::human_insights_to_bullets(row, core::InsightMode::Neutral) == neutral);

  const auto kept = [&full](core::RecallGate g) {
    Texts out;
    std::ranges::copy_if(full, std::back_inserter(out),
                         [g](const auto& b) { return handlers::insight_bullet_allowed(b, g); });
    return out;
  };
  CHECK(kept(core::RecallGate::STRANGER) == neutral);
  CHECK(kept(gate(5, 5)) == full);
  // The leading label alone decides.
  CHECK(handlers::insight_bullet_allowed("职业：性癖研究员", core::RecallGate::STRANGER));
  CHECK(handlers::insight_bullet_allowed("感情观：慢热", gate(1, 2)));
  CHECK_FALSE(handlers::insight_bullet_allowed("感情经历：单身两年", gate(1, 2)));

  const auto education = [](std::optional<std::string> level, std::optional<std::string> status) {
    eros::store::repo::human_insight::HumanInsightsRow only;
    only.education_level = std::move(level);
    only.education_status = std::move(status);
    return handlers::human_insights_to_bullets(only, core::InsightMode::Neutral);
  };
  CHECK(education("secondary_or_below", std::nullopt) == Texts{"学历：中学及以下"});
  CHECK(education("master", "graduated") == Texts{"学历：硕士·已毕业"});
  CHECK(education("master", "bogus") == Texts{"学历：硕士"});
  CHECK(education("phd", "enrolled").empty());
  CHECK(education(std::nullopt, "enrolled").empty());
}

TEST_CASE("handlers::render_recalled") {
  SECTION("a profile row is routed by its domain") {
    const auto rows = [] {
      return recalled(
          {
              memory_row("S", "preference", R"({"domain":"sexuality"})"),
              memory_row("R", "preference", R"({"domain":"romance"})"),
              memory_row("N", "fact", R"({"domain":["sexuality"]})"),
          },
          {});
    };
    CHECK(profile_items(rows().render(gate(1, 3)).first) == Texts{"N", "R"});
    CHECK(profile_items(rows().render(gate(1, 4)).first) == Texts{"N", "R", "S"});
  }
  SECTION("the rows per category grow with the higher tier") {
    const auto count = [](core::RecallGate g) {
      return profile_items(
                 recalled({memory_row("a", "fact"), memory_row("b", "fact")}, {}).render(g).first)
          .size();
    };
    CHECK(count(gate(1, 1)) == 0);
    CHECK(count(gate(2, 1)) == 1);
    CHECK(count(gate(3, 1)) == 2);
  }
  SECTION("raw rows stand in only when no categorised row was fetched") {
    const auto raw = [] {
      return std::vector{
          memory_row("r1", {}),
          memory_row("r2", {}),
          memory_row("r3", {}),
          memory_row("r4", {}),
      };
    };
    const auto groups = recalled({}, raw()).render(gate(1, 2)).first;
    CHECK(groups == handlers::ProfileGroups{{"近况", {"r1", "r2"}}});
    CHECK(recalled({}, raw()).render(gate(3, 3)).first.front().second.size() == 4);
    CHECK(recalled({memory_row("S", "preference", R"({"domain":"sexuality"})")}, raw())
              .render(gate(5, 3))
              .first.empty());
  }
  SECTION("the relationship rows are capped by the higher tier") {
    const auto count = [](core::RecallGate g) {
      return recalled({}, {}, {"a", "b", "c"}).render(g).second.size();
    };
    CHECK(count(gate(1, 1)) == 1);
    CHECK(count(gate(2, 1)) == 2);
    CHECK(count(gate(5, 5)) == 3);
  }
}

TEST_CASE("timeout::bounds_a_task") {
  using eros::server::timeout;
  using std::chrono::milliseconds;
  asio::io_context io;
  const auto after = [](milliseconds wait) -> asio::awaitable<int> {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    asio::steady_timer timer(co_await asio::this_coro::executor, wait);
    co_await timer.async_wait(asio::use_awaitable);
    co_return 7;
  };
  const auto throwing = [] -> asio::awaitable<int> {
    throw std::logic_error("task");
    co_return 0;
  };
  CHECK(run_until_done(io, timeout(std::chrono::seconds(5), after(milliseconds(1)))) == 7);
  CHECK(run_until_done(io, timeout(milliseconds(5), after(std::chrono::seconds(30)))) ==
        std::nullopt);
  CHECK_THROWS_AS(run_until_done(io, timeout(std::chrono::seconds(5), throwing())),
                  std::logic_error);
}

TEST_CASE("signals::compute_signals_for_session", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const Pool pool = run_until_done(io, seeded_pool(database.url(), six_exchanges()));
  core::Affinity affinity = run_until_done(io, eros::store::repo::affinity::load_or_create(
                                                   pool, session_id(), user_id(), instance_id()))
                                .value();
  affinity.ghost_streak = 2;
  const auto before = run_until_done(
      io, pipeline::compute_signals_for_session(pool, session_id(), affinity,
                                                id("00000000-0000-0000-0000-0000000000e5")));
  CHECK(before.message_count == 5);
  CHECK(before.ghost_streak == 2);
  CHECK(before.hours_since_last_message == 0.0);
  CHECK(before.hours_since_last_ghost == std::nullopt);

  affinity.last_ghost_at = core::utc_now() - core::Duration::minutes(90);
  const auto all = run_until_done(
      io, pipeline::compute_signals_for_session(pool, session_id(), affinity, std::nullopt));
  CHECK(all.message_count == 6);
  CHECK(all.hours_since_last_ghost == 1.5);
}

TEST_CASE("signals::record_generation", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const Pool pool = run_until_done(io, seeded_pool(database.url(), ""));
  const auto record = [&](std::optional<std::string> generation, std::optional<Uuid> session) {
    return run_until_done(
        io, pipeline::record_generation(pool, {
                                                  .task = "chat_companion",
                                                  .session_id = session,
                                                  .generation_id = std::move(generation),
                                                  .model = "fake/primary",
                                                  .served_model = "fake/served",
                                                  .usage = Value::parse(R"({"total_tokens":3})"),
                                              }));
  };
  CHECK(record("gen-1", session_id()) == "gen-1");
  CHECK(run_until_done(io, scalar<std::string>(
                               pool, "SELECT task || '|' || model || '|' || served_model || '|' || "
                                     "(usage->>'total_tokens') FROM engine.llm_generations")) ==
        "chat_companion|fake/primary|fake/served|3");
  // No id, and a session no row has: nothing a child row could reference.
  CHECK(record(std::nullopt, session_id()) == std::nullopt);
  CHECK(record("gen-2", Uuid{}) == std::nullopt);
}

TEST_CASE("reply_request::window_and_parameters", "[db]") {
  const TestDatabase database;
  const FakeProvider provider(Value::parse(R"({"rules":[]})"));
  asio::io_context io;
  const Pool pool =
      run_until_done(io, seeded_pool(database.url(), six_exchanges() + std::string{kFullInsights}));
  const AppState state = provider_state(pool, provider, R"(
[tasks.chat_companion]
model = "fake/primary"
fallback = ["fake/second"]
temperature = 0.8
top_p = 0.9
max_tokens = 400
allow_traits = ["kept"]
)");
  core::Event::UserMessage message;
  message.content = "第5轮用户消息";
  message.message_id = id("00000000-0000-0000-0000-0000000000e5");
  message.memory_scope = core::MemoryScope::None;
  message.prompt_traits = {
      {.tag = "kept", .text = "保留这条"},
      {.tag = "gone", .text = "丢掉这条"},
  };
  message.audit = core::LlmAudit{.user = "u-1", .session_id = "s-1", .metadata = std::nullopt};

  const auto built = run_until_done(io, request_of(state, message));
  const auto& request = built.request;
  CHECK(request.model == "fake/primary");
  CHECK(request.fallback_model == Texts{"fake/second"});
  CHECK(request.temperature == 0.8F);
  CHECK(request.sampling.top_p == 0.9F);
  CHECK(request.max_tokens == 400);
  CHECK(request.user == "u-1");
  CHECK(request.session_id == "s-1");
  CHECK(request.task == "chat_companion");
  CHECK(built.injected_tags == Texts{"kept"});

  // Every insight field filled: the previous exchange and the driving row. The window is cut before
  // echoes are cancelled, so the reply's duplicate outside it takes nothing away.
  const Texts sent = contents(request);
  REQUIRE(sent.size() == 4);
  CHECK(request.messages[0].role == "system");
  CHECK(sent[0].contains("保留这条"));
  CHECK_FALSE(sent[0].contains("丢掉这条"));
  CHECK(sent[1] == "第4轮用户消息");
  CHECK(request.messages[2].role == "assistant");
  CHECK(sent[2] == "这是第5轮回复，不会被吃空。");
  CHECK(sent[3] == "第5轮用户消息");
  // The scope recalls nothing, so nothing was embedded.
  CHECK(provider.requests().empty());
}

TEST_CASE("reply_request::noise_cancellation_off", "[db]") {
  const TestDatabase database;
  const FakeProvider provider(Value::parse(R"({"rules":[]})"));
  asio::io_context io;
  const Pool pool =
      run_until_done(io, seeded_pool(database.url(), six_exchanges() + std::string{kFullInsights}));
  auto env = std::make_shared<eros::server::config::Env>();
  env->chat_noise_cancellation_disabled = true;
  env->chat_echo_cancellation_disabled = true;
  const AppState state =
      provider_state(pool, provider, eros::server::testing::kOneModel, std::move(env));
  core::Event::UserMessage message;
  message.content = "第3轮用户消息";
  // An earlier row than the newest: the window ends at the driving one.
  message.message_id = id("00000000-0000-0000-0000-0000000000e3");
  message.memory_scope = core::MemoryScope::None;
  const Texts sent = contents(run_until_done(io, request_of(state, message)).request);
  REQUIRE(sent.size() == 9);
  CHECK(sent[1] == "唔。这是第0轮回复，不会被吃空。");
  CHECK(sent[8] == "第3轮用户消息");
  CHECK_FALSE(sent[0].contains("策展人"));
}

TEST_CASE("reply_request::recall_and_reactions", "[db]") {
  const TestDatabase database;
  const FakeProvider provider(Value::parse(R"({"rules":[]})"));
  asio::io_context io;
  const Pool pool = run_until_done(io, seeded_pool(database.url(), six_exchanges() + R"(
INSERT INTO engine.companion_memories (session_id, user_id, instance_id, content, embedding)
SELECT '00000000-0000-0000-0000-0000000000d1',
       '00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1',
       '一起看过海', array_fill(0.1::real, ARRAY[512])::vector;
UPDATE engine.chat_messages SET reaction = '❤️', reacted_at = now() - interval '50 seconds'
WHERE role = 'assistant' AND content LIKE '唔。这是第5轮%';
INSERT INTO engine.human_insights (user_id, occupation, love_values)
VALUES ('00000000-0000-0000-0000-0000000000c1', '设计师', '慢热');
)"));
  const AppState state = provider_state(pool, provider);
  core::Event::UserMessage message;
  message.content = "第5轮用户消息";
  message.message_id = id("00000000-0000-0000-0000-0000000000e5");

  const std::string system =
      contents(run_until_done(io, request_of(state, message)).request).front();
  CAPTURE(system);
  CHECK(system.contains("一起看过海"));
  CHECK(system.contains("职业：设计师"));
  CHECK_FALSE(system.contains("慢热"));
  CHECK(system.contains("❤️"));
  // One embedding of the driving row's text.
  const auto requests = provider.requests();
  REQUIRE(requests.size() == 1);
  CHECK(requests[0].at("path") == "/v1/embeddings");
  CHECK(requests[0].at("body").at("input") == Value::parse(R"(["第5轮用户消息"])"));

  const std::string bare =
      contents(run_until_done(io, request_of(state, message, false)).request).front();
  CHECK_FALSE(bare.contains("❤️"));
}

TEST_CASE("reply_request::world_and_stories", "[db]") {
  const TestDatabase database;
  const FakeProvider provider(Value::parse(R"({"rules":[]})"));
  asio::io_context io;
  const Pool pool = run_until_done(io, seeded_pool(database.url(), six_exchanges() + R"(
INSERT INTO engine.world_enrollments (owner_uid, stories_enabled)
VALUES ('00000000-0000-0000-0000-0000000000c1', true);
INSERT INTO engine.world_states (owner_uid, seed, digests) VALUES
  ('00000000-0000-0000-0000-0000000000c1', '{}',
   '{"00000000-0000-0000-0000-0000000000b1": "镇上在修桥"}');
INSERT INTO engine.world_memories (owner_uid, instance_id, content, embedding, script_date)
VALUES ('00000000-0000-0000-0000-0000000000c1', '00000000-0000-0000-0000-0000000000b1',
        '桥头的灯坏了', array_fill(0.1::real, ARRAY[512])::vector, current_date);
INSERT INTO engine.persona_story_insights (instance_id, owner_uid, digest)
VALUES ('00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000c1',
        '她在准备展览');
)"));
  auto env = std::make_shared<eros::server::config::Env>();
  core::Event::UserMessage message;
  message.content = "第5轮用户消息";
  message.message_id = id("00000000-0000-0000-0000-0000000000e5");
  const auto system = [&](const AppState& state, core::Tone tone = core::Tone::Default) {
    return contents(
               run_until_done(io, request_of(state, message, true, plain_plan(), tone)).request)
        .front();
  };

  AppState state = provider_state(pool, provider, eros::server::testing::kOneModel, env);
  CHECK_FALSE(system(state).contains("镇上在修桥"));
  state.stories_configured = true;
  // Stories stand on World memories.
  CHECK_FALSE(system(state).contains("她在准备展览"));
  state.world_configured = true;
  const std::string both = system(state);
  CHECK(both.contains("镇上在修桥"));
  CHECK(both.contains("桥头的灯坏了"));
  CHECK(both.contains("她在准备展览"));
  // The emotional template embeds nothing, so it reads the digests alone.
  const std::string emotional = system(state, core::Tone::Emotional);
  CHECK(emotional.contains("镇上在修桥"));
  CHECK_FALSE(emotional.contains("桥头的灯坏了"));
  CHECK(emotional.contains("她在准备展览"));

  env->world.stories_prompt_disabled = true;
  CHECK_FALSE(system(state).contains("她在准备展览"));
  env->world.prompt_disabled = true;
  CHECK_FALSE(system(state).contains("镇上在修桥"));

  // A failed read leaves the reply without its part.
  *env = eros::server::config::Env{};
  run_until_done(io, run_script(pool, "DROP TABLE engine.world_memories CASCADE; "
                                      "DROP TABLE engine.persona_story_insights CASCADE;"));
  const std::string degraded = system(state);
  CHECK(degraded.contains("镇上在修桥"));
  CHECK_FALSE(degraded.contains("她在准备展览"));
}

TEST_CASE("reply_request::tones", "[db]") {
  const TestDatabase database;
  const FakeProvider provider(Value::parse(R"({"rules":[]})"));
  asio::io_context io;
  const Pool pool =
      run_until_done(io, seeded_pool(database.url(), six_exchanges() + std::string{kFullInsights}));
  const AppState state = provider_state(pool, provider);
  core::Event::UserMessage message;
  message.content = "第5轮用户消息";
  message.message_id = id("00000000-0000-0000-0000-0000000000e5");
  message.memory_scope = core::MemoryScope::None;
  const auto sent = [&](core::Tone tone) {
    return contents(
        run_until_done(io, request_of(state, message, true, plain_plan(), tone)).request);
  };
  using enum core::Tone;
  const Texts plain = sent(Default);
  for (const core::Tone tone : {Focused, Mean}) {
    const Texts got = sent(tone);
    CHECK(got.size() == plain.size());
    CHECK(got.front() != plain.front());
    CHECK(got.front().contains("想要人陪"));
  }
  CHECK(sent(Focused).front() != sent(Mean).front());
  // The emotional template carries the driving line and nothing before it.
  for (const core::Tone tone : {Emotional, Erotic, Drowsy}) {
    const Texts got = sent(tone);
    REQUIRE(got.size() == 2);
    CHECK(got[1] == "第5轮用户消息");
    CHECK(got[0].contains("想要人陪"));
    CHECK(got[0].contains("策展人"));
  }
  CHECK(sent(Emotional).front() != sent(Erotic).front());
  CHECK(sent(Erotic).front() != sent(Drowsy).front());

  // A driving row of another session: the event's own words.
  message.content = "说过的话";
  message.message_id = id("00000000-0000-0000-0000-0000000000ff");
  message.action.emplace(core::UserAction::Hug{});
  const Texts absent = sent(Emotional);
  REQUIRE(absent.size() == 2);
  CHECK(absent[1] == "（想抱你）说过的话");
}

TEST_CASE("reply_request::her_place_is_the_directors", "[db]") {
  const TestDatabase database;
  const FakeProvider provider(Value::parse(R"({"rules":[]})"));
  asio::io_context io;
  const Pool pool =
      run_until_done(io, seeded_pool(database.url(), six_exchanges() + std::string{kFullInsights}));
  core::Event::UserMessage message;
  message.content = "第5轮用户消息";
  message.message_id = id("00000000-0000-0000-0000-0000000000e5");
  message.memory_scope = core::MemoryScope::None;
  const std::string directed = std::string{eros::server::testing::kOneModel} + R"(
[tasks.pde_scene]
model = "fake/director"
filter_prompt = "PLACE"
)";
  for (const core::Tone tone : {core::Tone::Default, core::Tone::Emotional}) {
    const auto request_with = [&](std::string_view config) {
      const AppState state = provider_state(pool, provider, config);
      return contents(
          run_until_done(io, request_of(state, message, true, plain_plan(), tone)).request);
    };
    const Texts own = request_with(eros::server::testing::kOneModel);
    const Texts placed = request_with(directed);
    CHECK(own.front().contains("连轴转了两周"));
    CHECK_FALSE(placed.front().contains("连轴转了两周"));
    CHECK(placed.front().contains("策展人"));
    // The history window still counts the whole row.
    CHECK(placed.size() == own.size());
  }
}

TEST_CASE("reply_request::action_turn", "[db]") {
  const TestDatabase database;
  const FakeProvider provider(Value::parse(R"({"rules":[]})"));
  asio::io_context io;
  const Pool pool = run_until_done(io, seeded_pool(database.url(), six_exchanges() + R"(
UPDATE engine.chat_messages SET metadata = '{"action":{"type":"kiss"}}'
WHERE id = '00000000-0000-0000-0000-0000000000e5';
)"));
  const AppState state = provider_state(pool, provider);
  core::Event::UserMessage message;
  message.content = "第5轮用户消息";
  message.message_id = id("00000000-0000-0000-0000-0000000000e5");
  message.memory_scope = core::MemoryScope::None;
  message.action.emplace(core::UserAction::Kiss{});
  for (const core::Tone tone : {core::Tone::Default, core::Tone::Emotional}) {
    core::ActionPlan plan = plain_plan();
    plan.action_response = core::ActionResponse::Refuse;
    const Texts sent =
        contents(run_until_done(io, request_of(state, message, true, plan, tone)).request);
    CHECK(sent.front().contains("对方凑过来想亲你"));
    CHECK(sent.back() == "（凑过来想亲你）第5轮用户消息");
    // Nothing is said of an action nothing was decided about.
    const Texts undecided =
        contents(run_until_done(io, request_of(state, message, true, plain_plan(), tone)).request);
    CHECK_FALSE(undecided.front().contains("[user_action]"));
  }
}

TEST_CASE("reply_request::date_history", "[db]") {
  const TestDatabase database;
  const FakeProvider provider(Value::parse(R"({"rules":[]})"));
  asio::io_context io;
  const Pool pool = run_until_done(io, seeded_pool(database.url(), six_exchanges() + R"(
INSERT INTO engine.chat_sessions (id, user_id, instance_id, channel) VALUES
  ('00000000-0000-0000-0000-0000000000d9', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1', 'activity');
INSERT INTO engine.activities (session_id, sub_session_id, duration, place, content, created_at)
VALUES ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000d9', 'short',
        '海边', '看日落', now() - interval '1 minute' + interval '9 seconds');
INSERT INTO engine.chat_messages (id, session_id, role, content) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d9', 'user',
   '到了吗');
)"));
  const AppState state = provider_state(pool, provider);
  core::Event::UserMessage message;
  message.content = "到了吗";
  message.message_id = id("00000000-0000-0000-0000-0000000000f1");
  message.memory_scope = core::MemoryScope::None;
  const Texts sent = contents(
      run_until_done(io, request_of(state, message, true, plain_plan(), core::Tone::Default,
                                    id("00000000-0000-0000-0000-0000000000d9")))
          .request);
  // The parent's rows up to the start of the date, then the date's own.
  REQUIRE(sent.size() > 2);
  CHECK(sent.back() == "到了吗");
  CHECK(sent[sent.size() - 2] == "第4轮用户消息");
}

TEST_CASE("handlers::load_needs", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const Pool pool = run_until_done(io, seeded_pool(database.url(), R"(
INSERT INTO engine.chat_messages (id, session_id, role, content, sent_at, metadata) VALUES
  ('00000000-0000-0000-0000-0000000000f1', '00000000-0000-0000-0000-0000000000d1', 'user', '一',
   '2026-12-01T00:00:00Z',
   '{"needs":{"social":"high","emotional":"low","outing":"high","indulgence":"low"}}'),
  ('00000000-0000-0000-0000-0000000000f2', '00000000-0000-0000-0000-0000000000d1', 'user', '二',
   '2026-12-01T00:30:00Z', NULL);
)"));
  const core::Needs rated{.social = core::NeedLevel::High,
                          .emotional = core::NeedLevel::Low,
                          .outing = core::NeedLevel::High,
                          .indulgence = core::NeedLevel::Low};
  const auto now = core::parse_rfc3339_strict("2026-12-31T12:00:00Z").value();
  const auto needs = [&](std::optional<Uuid> before) {
    return run_until_done(io, handlers::load_needs(pool, instance_id(), before, now, {})).value();
  };
  // Carried to the row it is read before, or to the moment asked.
  CHECK(needs(id("00000000-0000-0000-0000-0000000000f2")) == core::carried(rated, 0.5, {}));
  CHECK(needs(std::nullopt) == core::carried(rated, (30.0 * 24) + 12, {}));
  CHECK_FALSE(needs(id("00000000-0000-0000-0000-0000000000f1")).has_value());
}

TEST_CASE("activity::admit_send_on_plain_sessions", "[db]") {
  const TestDatabase database;
  asio::io_context io;
  const Pool pool = run_until_done(io, seeded_pool(database.url(), ""));
  const AppState state = eros::server::testing::test_state(pool);
  const auto found = run_until_done(io, chat::get_session(pool, session_id())).value();
  const auto& session = must(found);
  const auto admit = [&](const chat::ChatSession& to) {
    return run_until_done(io, pipeline::activity::admit_send(state, to, instance_id(), "c-1",
                                                             std::nullopt, false, core::utc_now()))
        .has_value();
  };
  CHECK(admit(session));
  const auto turn =
      run_until_done(io, pipeline::activity::turn_session(pool, session_id())).value();
  CHECK(turn.relationship == session_id());
  CHECK_FALSE(turn.activity.has_value());
  // A date's session without a date has ended.
  chat::ChatSession orphan = session;
  orphan.channel = "activity";
  CHECK_FALSE(admit(orphan));
}
