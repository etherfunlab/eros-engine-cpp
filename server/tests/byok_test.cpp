// SPDX-License-Identifier: MIT
// Turns on the user's own provider: what `prepare` builds, the hops of a reply chain, which calls
// go where, and that a credential is left nowhere.
#include "app_state.hpp"
#include "byok.hpp"
#include "config/env.hpp"
#include "log.hpp"
#include "pipeline/burst.hpp"
#include "pipeline/frames.hpp"
#include "routes/router.hpp"
#include "support/app_test.hpp"
#include "support/fake_provider.hpp"
#include "support/filter_turn.hpp"
#include "support/http_server.hpp"
#include "support/provider_app.hpp"
#include "support/repo_test.hpp"
#include "support/test_database.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/types.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter_types.hpp"
#include "eros/store/pool.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/system/error_code.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace {

namespace asio = boost::asio;
namespace byok = eros::server::byok;
namespace core = eros::core;
namespace pipeline = eros::server::pipeline;
using core::Value;
using eros::llm::testing::FakeProvider;
using eros::server::AppState;
using eros::server::config::Env;
using eros::server::testing::Client;
using eros::server::testing::dechunk;
using eros::server::testing::FilterTurn;
using eros::server::testing::kOneModel;
using eros::server::testing::run_until_done;
using eros::server::testing::script;
using eros::server::testing::streams;
using eros::server::testing::turn_message;
using eros::server::testing::turn_session;
using eros::server::testing::unwrap;
using eros::store::testing::id;
using eros::store::testing::must;
using pipeline::ProtocolFrame;
using Texts = std::vector<std::string>;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kOther = "00000000-0000-0000-0000-0000000000c2";
constexpr std::string_view kSecret = "byok-caller-secret-for-tests-0123456789";
constexpr std::string_view kKey = "sk-end-user-SECRET";
constexpr std::string_view kHeader = "acme-header-secret";
constexpr std::string_view kQuery = "URL-QUERY-SECRET";
// Where the user's provider answers, and where the platform's does.
constexpr std::string_view kOwnPath = "/v1/chat/completions";
constexpr std::string_view kPlatformPath = "/api/v1/chat/completions";

// A request on one provider, `mine`, at `chat`; `more` holds further fields.
byok::ByokRequest request(std::string chat, byok::ByokModel model) {
  return {
      .providers =
          {
              {
                  "mine",
                  {
                      .chat = std::move(chat),
                      .api_key = std::string(kKey),
                      .headers =
                          std::map<std::string, std::string>{{"x-org", std::string(kHeader)}},
                  },
              },
          },
      .model = std::move(model),
      .fallback = std::nullopt,
      .retry_depth = std::nullopt,
      .output_regex = std::nullopt,
      .fallback_to_platform = false,
  };
}

std::shared_ptr<const byok::ByokTurn>
prepared(const byok::ByokRequest& req, byok::ByokRuntime& runtime, std::string_view user = kUser) {
  auto turn = byok::prepare(req, runtime, id(user));
  INFO((turn ? std::string() : turn.error()));
  REQUIRE(turn.has_value());
  return *turn;
}

Texts audits(const std::vector<byok::ChatHop>& chain) {
  Texts out;
  out.reserve(chain.size());
  for (const byok::ChatHop& hop : chain) {
    out.push_back(hop.audit);
  }
  return out;
}

std::string file_text(const std::filesystem::path& path) {
  std::ifstream file(path);
  return {std::istreambuf_iterator<char>(file), {}};
}

// The events of a stream's `data:` lines.
std::vector<Value> events(const std::string& stream) {
  std::vector<Value> out;
  std::istringstream lines(stream);
  for (std::string line; std::getline(lines, line);) {
    if (line.starts_with("data: ")) {
      out.push_back(Value::parse(line.substr(6)));
    }
  }
  return out;
}

std::vector<Value> of_type(const std::vector<Value>& frames, std::string_view type) {
  std::vector<Value> out;
  for (const Value& frame : frames) {
    if (frame["type"] == std::string(type)) {
      out.push_back(frame);
    }
  }
  return out;
}

// The requests of `provider` for `path`, its query left out.
std::vector<Value> requests_to(const FakeProvider& provider, std::string_view path) {
  std::vector<Value> out;
  for (const Value& request : provider.requests()) {
    const std::string target = request["path"].get<std::string>();
    if (target.substr(0, target.find('?')) == path) {
      out.push_back(request);
    }
  }
  return out;
}

std::vector<Value> streamed(const std::vector<Value>& requests) {
  std::vector<Value> out;
  for (const Value& request : requests) {
    if (request["body"].contains("stream") && request["body"]["stream"] == true) {
      out.push_back(request);
    }
  }
  return out;
}

// The stream route over a seeded database, with a provider of the platform's and one of the
// user's. Everything the server logs is kept, and each prompt is written to a directory.
class ByokServer {
public:
  explicit ByokServer(const Value& own_rules, std::string_view chat_task = kOneModel,
                      bool allow_private_network = true,
                      const Value& platform_rules = Value::parse(R"({"rules":[]})"))
      : own_(own_rules), platform_(platform_rules), server_([&](asio::io_context& io) {
          eros::server::log::init(
              [](std::string_view name) {
                return name == "RUST_LOG" ? std::optional<std::string>{"trace"} : std::nullopt;
              },
              log_, log_);
          auto env = std::make_shared<Env>();
          env->byok_caller_secret = std::string(kSecret);
          env->byok_allow_private_network = allow_private_network;
          env->prompt_log_dir = prompts_.string();
          // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads
          // as uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
          auto pool = run_until_done(io, eros::store::testing::seeded_pool(database_.url(), ""));
          return eros::server::routes::router(eros::server::testing::provider_state(
              std::move(pool), platform_, chat_task, std::move(env)));
        }),
        pool_(
            run_until_done(io_, eros::store::build(io_.get_executor(), database_.url())).value()) {}
  ByokServer(const ByokServer&) = delete;
  ByokServer& operator=(const ByokServer&) = delete;
  ByokServer(ByokServer&&) = delete;
  ByokServer& operator=(ByokServer&&) = delete;
  ~ByokServer() {
    std::error_code ignored;
    std::filesystem::remove_all(prompts_, ignored);
  }

  // The URL of the user's provider, with a credential in its query.
  [[nodiscard]] std::string chat_url() const {
    return std::format("{}{}?key={}", own_.base_url(), kOwnPath, kQuery);
  }

  // The `byok` field of a turn on `gpt-x`.
  [[nodiscard]] Value block() const { return block(chat_url()); }
  [[nodiscard]] static Value block(const std::string& chat) {
    Value out;
    out["providers"]["mine"]["chat"] = chat;
    out["providers"]["mine"]["api_key"] = std::string(kKey);
    out["providers"]["mine"]["headers"]["x-org"] = std::string(kHeader);
    out["model"] = "gpt-x@mine";
    return out;
  }

  // The whole answer to a send with `byok`, under the caller secret unless `secret` is false.
  std::string send(const Value& byok, int n = 1, bool secret = true) {
    Value body;
    body["content"] = "hello there";
    body["client_msg_id"] = std::format("client-message-{:011}", n);
    if (!byok.is_null()) {
      body["byok"] = byok;
    }
    std::string headers = "authorization: Bearer " + eros::server::testing::bearer(id(kUser)) +
                          "\r\ncontent-type: application/json\r\nconnection: close\r\n";
    if (secret) {
      headers += std::format("X-Byok-Caller-Secret: {}\r\n", kSecret);
    }
    Client client(server_.port());
    client.send(eros::server::testing::post(
        "/comp/chat/00000000-0000-0000-0000-0000000000d1/message/stream", headers, body.dump()));
    head_ = client.read_head();
    return head_.contains("transfer-encoding: chunked") ? dechunk(client.read_chunked())
                                                        : client.read_to_end();
  }
  [[nodiscard]] const std::string& head() const { return head_; }

  std::string text(std::string sql) {
    return run_until_done(io_, eros::store::testing::scalar<std::string>(pool_, std::move(sql)));
  }

  // The status of the turn's queue row once it is settled, or after ten seconds.
  std::string settled() {
    std::string status;
    for (int i = 0; i < 400; ++i) {
      status = text("SELECT COALESCE(string_agg(status, ',' ORDER BY created_at), '') FROM "
                    "engine.chat_turn_queue");
      if (!status.contains("claimed")) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return status;
  }

  // Everything the turn left behind: every table, the log, the prompt files, and what the
  // platform's provider was sent.
  std::string left_behind() {
    std::string out =
        text("SELECT string_agg(query_to_xml(format('SELECT * FROM %I.%I', schemaname, "
             "tablename), true, false, '')::text, '') FROM pg_tables WHERE schemaname = 'engine'");
    out += log_text() + prompt_text();
    for (const Value& request : platform_.requests()) {
      out += request.dump();
    }
    return out;
  }

  [[nodiscard]] std::string log_text() const { return log_.str(); }

  // The prompt files of the turns, once there is one, or after ten seconds.
  [[nodiscard]] std::string prompt_text() const {
    std::string out;
    for (int i = 0; i < 400 && !out.ends_with("\n\n"); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
      out.clear();
      std::error_code missing;
      for (const auto& entry : std::filesystem::directory_iterator(prompts_, missing)) {
        out += file_text(entry.path());
      }
    }
    return out;
  }

  // No part of the user's provider is in `where`.
  void clean(const std::string& where) const {
    for (const std::string_view needle : {kKey, kHeader, kQuery, std::string_view{"sk-dead"}}) {
      INFO(needle);
      CHECK(!where.contains(needle));
    }
    CHECK(!where.contains(std::format("127.0.0.1:{}", own_.port())));
  }

  [[nodiscard]] const FakeProvider& own() const { return own_; }
  [[nodiscard]] const FakeProvider& platform() const { return platform_; }

private:
  eros::store::testing::TestDatabase database_;
  FakeProvider own_;
  FakeProvider platform_;
  std::filesystem::path prompts_ =
      std::filesystem::temp_directory_path() /
      std::format("eros-byok-{}", pipeline::ulid_string(pipeline::new_ulid()));
  std::string head_;
  // The process's log for as long as the server runs.
  std::ostringstream log_;
  eros::server::testing::TestServer server_;
  asio::io_context io_;
  eros::store::Pool pool_;
};

// The user's provider refuses `model` once, and repeats every credential it was sent.
Value refuses(std::string_view model) {
  Value rule;
  rule["match"]["model"] = std::string(model);
  rule["respond"]["status"] = 401;
  rule["respond"]["body_text"] =
      std::format(R"({{"error":{{"message":"key {0} of {1} is refused at {{{{url}}}}",)"
                  R"("code":"{0}"}}}})",
                  kKey, kHeader);
  return rule;
}

// The user's provider sends a few words, and then an error that repeats the key.
Value breaks(std::string_view model) {
  Value rule;
  rule["match"]["model"] = std::string(model);
  rule["respond"]["chunks"] = Value::array();
  for (const std::string& frame : {
           std::string(R"({"choices":[{"delta":{"content":"I was "}}]})"),
           std::format(R"({{"error":{{"code":500,"message":"lost {} at {{{{url}}}}"}}}})", kKey),
       }) {
    Value chunk;
    chunk["data"] = "data: " + frame + "\n\n";
    rule["respond"]["chunks"].push_back(std::move(chunk));
  }
  return rule;
}

// A socket that listens on the loopback address, for a turn that must not reach it.
class Listener {
public:
  Listener() : acceptor_(io_, {asio::ip::make_address("127.0.0.1"), 0}) {
    acceptor_.non_blocking(true);
  }

  [[nodiscard]] std::uint16_t port() const { return acceptor_.local_endpoint().port(); }

  // Whether anyone has connected.
  [[nodiscard]] bool reached() {
    boost::system::error_code error;
    asio::ip::tcp::socket socket(io_);
    // NOLINTNEXTLINE(bugprone-unused-return-value): the error says it all.
    acceptor_.accept(socket, error);
    return !error;
  }

private:
  asio::io_context io_;
  asio::ip::tcp::acceptor acceptor_;
};

// A burst's frames and outcome.
struct Burst {
  std::vector<ProtocolFrame> frames;
  std::optional<pipeline::BurstOutcome> outcome;

  template <class T> [[nodiscard]] std::vector<T> all() const {
    std::vector<T> out;
    for (const ProtocolFrame& frame : frames) {
      if (const auto* found = std::get_if<T>(&frame.value)) {
        out.push_back(*found);
      }
    }
    return out;
  }
  [[nodiscard]] std::string text() const {
    std::string out;
    for (const auto& delta : all<ProtocolFrame::Delta>()) {
      out += delta.content;
    }
    return out;
  }
};

// The burst of a turn on `byok`, with the filter the configuration sets, if any.
Burst drive(FilterTurn& turn, const std::shared_ptr<const byok::ByokTurn>& byok) {
  eros::llm::openrouter::ChatRequest req;
  req.model = "chat/m";
  req.messages = {{.role = "user", .content = "hello"}};
  req.task = "chat_companion";
  auto chain = byok::reply_chain(req, byok);
  Burst out;
  out.outcome = turn.run(pipeline::drive_chat_burst_for(
      {
          .state = turn.state(),
          .session_id = turn_session(),
          .user_message_id = turn_message(),
          .plan_action = core::ActionType::ReplyText,
          .req = std::move(req),
          .chain = std::move(chain),
          .display_override = turn.state().model_config->display_override("chat_companion"),
          .trait_tags = {},
          .tier = std::nullopt,
          .memory_scope = core::MemoryScope_default(),
          .affinity_scope = core::AffinityScope(),
          .filter = turn.state().model_config->resolve_output_filter(std::nullopt),
      },
      [&out](ProtocolFrame frame) { out.frames.push_back(std::move(frame)); }));
  return out;
}

constexpr std::string_view kShownAs = R"toml(
[tasks.chat_companion]
model = "chat/m"
model_name_display_override = "Aria"

[[tasks.chat_companion.output_regex]]
models = ["gpt-x", "chat/m"]
pattern = "\\([^)]*\\)"
replacement = ""
)toml";

constexpr std::string_view kFiltered = R"(
[tasks.chat_companion]
model = "chat/m"
output_filter = true

[tasks.chat_output_filter]
model = "filter/one"
filter_prompt = "REWRITE"
)";

constexpr std::string_view kRewrite =
    "The rain had stopped by the time she put the kettle on, and the street below was full of "
    "people folding their umbrellas and laughing at nothing much.";

} // namespace

TEST_CASE("byok::the_chain_of_a_reply") {
  byok::ByokRuntime runtime(false);
  const std::string chat = "https://llm.example/v1/chat/completions";
  eros::llm::openrouter::ChatRequest req;
  req.model = "platform/a";
  req.fallback_model = {"", "platform/b@venice"};

  CHECK(audits(byok::reply_chain(req, nullptr)) == Texts{"platform/a", "platform/b@venice"});

  auto body = request(chat, {.value = std::string("a@mine")});
  CHECK(audits(byok::reply_chain(req, prepared(body, runtime))) == Texts{"a@byok"});

  // The primary is taken out of the fallbacks before they are cut, to two unless the turn says.
  body.fallback =
      byok::ByokFallback{.value = Texts{"a@mine", "b@mine", "a@mine", "c@mine", "d@mine"}};
  CHECK(prepared(body, runtime)->select_slugs() == Texts{"a@mine", "b@mine", "c@mine"});
  body.retry_depth = 1;
  CHECK(prepared(body, runtime)->select_slugs() == Texts{"a@mine", "b@mine"});
  body.retry_depth = 0;
  CHECK(prepared(body, runtime)->select_slugs() == Texts{"a@mine"});
  body.retry_depth = 4'294'967'295;
  body.fallback_to_platform = true;
  const auto turn = prepared(body, runtime);
  const auto chain = byok::reply_chain(req, turn);
  CHECK(audits(chain) ==
        Texts{"a@byok", "b@byok", "c@byok", "d@byok", "platform/a", "platform/b@venice"});

  // Each hop has its own client and rules.
  AppState state = eros::server::testing::test_state({});
  state.openrouter =
      std::make_shared<const eros::llm::openrouter::OpenRouterClient>("platform-key");
  CHECK(chain[0].slug == "a@mine");
  CHECK(&chain[0].client(state) == &turn->client);
  CHECK(&chain[0].rules(state) == &turn->rules);
  CHECK(&chain[4].client(state) == state.openrouter.get());
  CHECK(&chain[4].rules(state) == state.output_regex.get());
}

TEST_CASE("byok::the_primary_takes_its_turn_per_user") {
  byok::ByokRuntime runtime(false);
  const auto body = request("https://llm.example/", {.value = Texts{"a@mine", "b@mine", "c@mine"}});
  Texts picked;
  for (int i = 0; i < 4; ++i) {
    picked.push_back(prepared(body, runtime)->select_slugs().front());
  }
  picked.push_back(prepared(body, runtime, kOther)->select_slugs().front());
  CHECK(picked == Texts{"a@mine", "b@mine", "c@mine", "a@mine", "a@mine"});

  const auto weighted =
      request("https://llm.example/",
              {.value = std::map<std::string, double>{{"a@mine", 3}, {"b@mine", 1}}});
  std::set<std::string> seen;
  for (int i = 0; i < 200; ++i) {
    const Texts slugs = prepared(weighted, runtime)->select_slugs();
    REQUIRE(slugs.size() == 1);
    seen.insert(slugs.front());
  }
  CHECK(seen == std::set<std::string>{"a@mine", "b@mine"});
}

TEST_CASE("byok::a_rule_without_models_is_for_the_whole_chain") {
  byok::ByokRuntime runtime(false);
  auto body = request("https://llm.example/", {.value = Texts{"b@mine", "a@mine"}});
  body.fallback = byok::ByokFallback{.value = std::string("b@mine")};
  body.output_regex = std::vector<byok::ByokRegexRule>{
      {.pattern = "x+", .replacement = std::nullopt, .models = std::nullopt},
      {.pattern = "y", .replacement = "z", .models = Texts{"other"}},
  };
  const auto turn = prepared(body, runtime);
  REQUIRE(turn->rules.size() == 2);
  CHECK(turn->rules[0].models == Texts{"a", "b"});
  CHECK(turn->rules[0].replacement.empty());
  CHECK(turn->rules[1].models == Texts{"other"});
  CHECK(turn->rules[1].replacement == "z");
}

TEST_CASE("byok::a_turn_is_served_by_the_users_provider", "[db]") {
  ByokServer server(Value::parse(R"({"rules":[]})"));
  const std::string sent = server.send(server.block());
  const auto frames = events(sent);

  // The model is shown though the deployment shows none, and the turn ends well.
  CHECK(of_type(frames, "meta").at(0)["model"] == "gpt-x");
  CHECK(of_type(frames, "final").size() == 1);
  REQUIRE(server.settled() == "done");
  const auto calls = server.own().requests();
  REQUIRE(calls.size() == 1);
  CHECK(calls[0]["body"]["model"] == "gpt-x");
  CHECK(calls[0]["headers"]["authorization"] == std::format("Bearer {}", kKey));
  CHECK(calls[0]["headers"]["x-org"] == std::string(kHeader));

  // The platform answers what goes on around the reply, but not the reply.
  CHECK(streamed(server.platform().requests()).empty());
  CHECK(server.text("SELECT string_agg(model, ',') FROM engine.llm_generations WHERE task = "
                    "'chat_companion' AND generation_id LIKE 'byok-%'") == "gpt-x@byok");
  CHECK(server.text("SELECT (params->'byok')::text FROM engine.chat_turn_queue") ==
        R"({"fallback_to_platform": false})");
  CHECK(server.prompt_text().contains("# model:    gpt-x@byok\n"));

  // It replays as it was sent, without a call.
  const std::string replayed = server.send(server.block());
  const auto again = events(replayed);
  CHECK(of_type(again, "meta") == of_type(frames, "meta"));
  CHECK(server.own().requests().size() == 1);
  server.clean(sent + replayed + server.left_behind());
}

TEST_CASE("byok::the_platform_pays_for_the_judge", "[db]") {
  const std::string judged = std::string(kOneModel) +
                             "[tasks.pde_decision]\nmodel = \"fake/judge\"\n"
                             "filter_prompt = \"DECIDE\"\n";
  ByokServer server(Value::parse(R"({"rules":[]})"), judged, true,
                    script({streams("fake/judge", {{.text = R"({"action":"reply_text"})"}})}));
  const std::string sent = server.send(server.block());
  CHECK(of_type(events(sent), "final").size() == 1);
  REQUIRE(server.settled() == "done");
  const auto own = server.own().requests();
  REQUIRE(own.size() == 1);
  CHECK(own[0]["body"]["model"] == "gpt-x");
  CHECK(own[0]["headers"]["authorization"] == std::format("Bearer {}", kKey));
  const auto platform = streamed(server.platform().requests());
  REQUIRE(platform.size() == 1);
  CHECK(platform[0]["body"]["model"] == "fake/judge");
  CHECK(platform[0]["headers"]["authorization"] == "Bearer test-key");
  server.clean(sent + server.left_behind());
}

TEST_CASE("byok::a_failing_turn_leaves_no_credential", "[db]") {
  ByokServer server(script({refuses("gpt-x"), breaks("gpt-y")}));
  Value body = server.block();
  body["providers"]["dead"]["chat"] =
      std::format("{}/v1/chat?key={}", eros::llm::testing::dead_base_url(), kQuery);
  body["providers"]["dead"]["api_key"] = "sk-dead-SECRET";
  body["fallback"] = Texts{"gpt-y@mine", "gpt-z@dead"};
  const std::string sent = server.send(body);
  const auto frames = events(sent);

  const auto metas = of_type(frames, "meta");
  REQUIRE(metas.size() == 3);
  CHECK(metas[0]["model"] == "gpt-x");
  CHECK(metas[1]["model"] == "gpt-y");
  CHECK(metas[2]["model"] == "gpt-z");
  // An error, not the fallback phrase the migrations store.
  REQUIRE(frames.back()["type"] == "error");
  CHECK(frames.back()["message"] == "all fallback models truncated");
  CHECK_FALSE(frames.back().contains("upstream_status"));
  REQUIRE(server.settled() == "done");
  CHECK(server.text("SELECT count(*)::text FROM engine.chat_messages WHERE role = 'assistant' "
                    "AND NOT truncated") == "0");

  // The provider saw the key each time, and the log tells of each failure without it.
  CHECK(server.own().requests().size() == 2);
  const std::string left = server.left_behind();
  CHECK(left.contains("stream: upstream open err: "));
  CHECK(left.contains("stream: upstream chunk err: "));
  CHECK(left.contains("<redacted>"));
  CHECK(left.contains("# model:    gpt-x@byok   fallbacks: gpt-y@byok, gpt-z@byok\n"));
  server.clean(sent + left);
  // No model of the platform was asked for anything.
  CHECK(requests_to(server.platform(), kPlatformPath).empty());
}

TEST_CASE("byok::the_platform_goes_on_when_the_turn_lets_it", "[db]") {
  ByokServer server(script({refuses("gpt-x"), refuses("gpt-y")}));
  Value body = server.block();
  body["fallback"] = "gpt-y@mine";
  body["fallback_to_platform"] = true;
  const std::string sent = server.send(body);
  const auto frames = events(sent);

  const auto metas = of_type(frames, "meta");
  REQUIRE(metas.size() == 3);
  CHECK(metas[1]["model"] == "gpt-y");
  // The deployment shows no model of its own.
  CHECK_FALSE(metas[2].contains("model"));
  CHECK(metas[2]["continues_from"] == metas[1]["message_id"]);
  const Value last = of_type(frames, "final").at(0);
  CHECK(last["retries_chat"] == 2);
  REQUIRE(last["llm_attempts"].size() == 2);
  CHECK(last["llm_attempts"][0]["model"] == "gpt-x@byok");
  CHECK(last["llm_attempts"][1]["model"] == "gpt-y@byok");
  REQUIRE(server.settled() == "done");
  CHECK(server.text("SELECT (params->'byok')::text FROM engine.chat_turn_queue") ==
        R"({"fallback_to_platform": true})");
  CHECK(
      server.text("SELECT concat_ws('|', content, jsonb_array_length(llm_attempts), "
                  "llm_attempts->0->>'message') FROM engine.chat_messages WHERE role = "
                  "'assistant' AND NOT truncated") ==
      R"(echo: hello there|2|code="<redacted>": key <redacted> of <redacted> is refused at <redacted>)");

  const auto platform = streamed(requests_to(server.platform(), kPlatformPath));
  REQUIRE(platform.size() == 1);
  CHECK(platform[0]["body"]["model"] == "fake/primary");
  CHECK(platform[0]["headers"]["authorization"] == "Bearer test-key");
  CHECK_FALSE(platform[0]["headers"].contains("x-org"));
  CHECK(server.prompt_text().contains(
      "# model:    gpt-x@byok   fallbacks: gpt-y@byok, fake/primary\n"));
  server.clean(sent + server.left_behind());
}

TEST_CASE("byok::a_redirect_is_not_followed", "[db]") {
  const FakeProvider elsewhere(Value::parse(R"({"rules":[]})"));
  Value rule;
  rule["match"]["model"] = "gpt-x";
  rule["respond"]["status"] = 307;
  rule["respond"]["headers"]["location"] =
      std::format("{}{}?key={}", elsewhere.base_url(), kOwnPath, kQuery);
  ByokServer server(script({rule}));
  const std::string sent = server.send(server.block());
  CHECK(events(sent).back()["type"] == "error");
  CHECK(events(sent).back()["upstream_status"] == 307);
  REQUIRE(server.settled() == "done");
  CHECK(server.own().requests().size() == 1);
  CHECK(elsewhere.requests().empty());
  server.clean(sent + server.left_behind());
}

TEST_CASE("byok::framing_headers_of_one_turn_leave_the_next_alone", "[db]") {
  Value refuses_framed;
  refuses_framed["match"]["path"] = "/v1/framed";
  refuses_framed["times"] = 2;
  refuses_framed["respond"]["status"] = 401;
  ByokServer server(script({refuses_framed}));
  int turn = 0;
  // The first is shorter than any body.
  for (const auto& [name, value] :
       {std::pair{"Content-Length", "40"}, std::pair{"Transfer-Encoding", "gzip"}}) {
    INFO(name);
    Value framed = ByokServer::block(server.own().base_url() + "/v1/framed");
    framed["providers"]["mine"]["headers"][name] = value;
    const auto refused = events(server.send(framed, ++turn));
    CHECK(refused.back()["upstream_status"] == 401);
    CHECK(of_type(events(server.send(server.block(), ++turn)), "final").size() == 1);
  }
  const auto calls = server.own().requests();
  REQUIRE(calls.size() == 4);
  CHECK(calls[0]["body"]["$text"].get<std::string>().size() == 40);
  CHECK(calls[2]["body"]["model"] == "gpt-x");
  for (const Value& next : {calls[1], calls[3]}) {
    CHECK(next["path"] == std::format("{}?key={}", kOwnPath, kQuery));
    CHECK(next["headers"]["authorization"] == std::format("Bearer {}", kKey));
    CHECK(next["body"]["model"] == "gpt-x");
  }
}

TEST_CASE("byok::a_name_of_this_host_is_not_reached", "[db]") {
  Listener listener;
  ByokServer server(Value::parse(R"({"rules":[]})"), kOneModel, false);
  const std::string origin = std::format("localhost:{}", listener.port());
  const std::string sent = server.send(ByokServer::block("https://" + origin + "/v1/chat"));
  const Value last = events(sent).back();
  CHECK(last["type"] == "error");
  CHECK_FALSE(last.contains("upstream_status"));
  CHECK(last["message"] == "all fallback models truncated");
  REQUIRE(server.settled() == "done");
  CHECK_FALSE(listener.reached());
  const std::string left = server.left_behind();
  CHECK_FALSE(left.contains(origin));
  server.clean(sent + left);
}

TEST_CASE("byok::without_the_secret_or_with_a_private_address_nothing_is_written", "[db]") {
  ByokServer server(Value::parse(R"({"rules":[]})"), kOneModel, false);
  const std::string forbidden = server.send(server.block(), 1, false);
  CHECK(server.head().starts_with("HTTP/1.1 403 "));
  CHECK(forbidden.contains("byok caller secret missing or wrong"));
  const std::string invalid = server.send(ByokServer::block("https://169.254.169.254/latest"));
  CHECK(server.head().starts_with("HTTP/1.1 400 "));
  CHECK(invalid.contains("byok.providers.mine.chat: destination address not allowed"));
  CHECK(server.text("SELECT ((SELECT count(*) FROM engine.chat_messages) + (SELECT count(*) FROM "
                    "engine.chat_turn_queue))::text") == "0");
  CHECK(server.own().requests().empty());
}

TEST_CASE("byok::the_turns_own_rules_strip_its_reply", "[db]") {
  FilterTurn turn(script({streams("gpt-x", {{.text = "hello [note: x]"}, {.text = " (aside)"}})}),
                  kShownAs);
  byok::ByokRuntime runtime(true);
  auto body = request(turn.provider().base_url() + std::string(kOwnPath),
                      {.value = std::string("gpt-x@mine")});
  body.output_regex = std::vector<byok::ByokRegexRule>{
      {.pattern = R"(\s*\[note:[^\]]*\])", .replacement = std::nullopt, .models = std::nullopt},
  };
  const Burst burst = drive(turn, prepared(body, runtime));
  // The deployment's rule for the same model does not run, nor does its display name show.
  CHECK(burst.text() == "hello (aside)");
  CHECK(burst.all<ProtocolFrame::Meta>().at(0).model == "gpt-x");
  CHECK(must(burst.outcome).filtered);
  const Value row = turn.json("SELECT to_jsonb(m)::text FROM engine.chat_messages m WHERE role = "
                              "'assistant'");
  CHECK(row["content"] == "hello (aside)");
  CHECK(row["filter_model"] == "<regex>");
}

TEST_CASE("byok::the_platform_hop_is_shown_and_connected_on_its_own", "[db]") {
  // Both hops go to one address, and share neither a connection nor a rule.
  FilterTurn turn(script({
                      eros::server::testing::fails("gpt-x", 500),
                      streams("chat/m", {{.text = "from the platform (aside)"}}),
                  }),
                  kShownAs);
  byok::ByokRuntime runtime(true);
  auto body = request(turn.provider().base_url() + std::string(kOwnPath),
                      {.value = std::string("gpt-x@mine")});
  body.fallback_to_platform = true;
  const Burst burst = drive(turn, prepared(body, runtime));
  CHECK(burst.text() == "from the platform ");
  const auto metas = burst.all<ProtocolFrame::Meta>();
  REQUIRE(metas.size() == 2);
  CHECK(metas[0].model == "gpt-x");
  CHECK(metas[1].model == "Aria");
  CHECK(must(burst.outcome).retries_chat == 1);
  const auto requests = turn.provider().requests();
  REQUIRE(requests.size() == 2);
  CHECK(requests[0]["conn"] != requests[1]["conn"]);
}

TEST_CASE("byok::the_platform_filters_the_users_reply", "[db]") {
  const auto turn_of = [](const FilterTurn& turn, byok::ByokRuntime& runtime) {
    return prepared(request(turn.provider().base_url() + std::string(kOwnPath),
                            {.value = std::string("gpt-x@mine")}),
                    runtime);
  };
  SECTION("when there is one") {
    FilterTurn turn(script({
                        streams("gpt-x", {{.text = "ORIGINAL"}}),
                        streams("filter/one", {{.text = std::string(kRewrite)}}),
                    }),
                    kFiltered);
    byok::ByokRuntime runtime(true);
    const Burst burst = drive(turn, turn_of(turn, runtime));
    CHECK(burst.text() == kRewrite);
    CHECK(burst.all<ProtocolFrame::Meta>().at(0).model == "gpt-x");
    const auto requests = turn.provider().requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[0]["path"] == std::string(kOwnPath));
    CHECK(requests[1]["path"] == std::string(kPlatformPath));
    CHECK(requests[1]["headers"]["authorization"] == "Bearer test-key");
    CHECK(turn.text("SELECT string_agg(task || ' ' || model, ';' ORDER BY task) FROM "
                    "engine.llm_generations") ==
          "chat_companion gpt-x@byok;chat_output_filter filter/one");
  }
  SECTION("and is not asked when there is none") {
    FilterTurn turn(script({eros::server::testing::fails("gpt-x", 429)}), kFiltered);
    byok::ByokRuntime runtime(true);
    const Burst burst = drive(turn, turn_of(turn, runtime));
    CHECK_FALSE(burst.outcome.has_value());
    REQUIRE(burst.frames.size() == 1);
    const auto errors = burst.all<ProtocolFrame::Error>();
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].code == pipeline::StreamErrorCode::RateLimited);
    CHECK(errors[0].upstream_status == 429);
    CHECK(requests_to(turn.provider(), kPlatformPath).empty());
    CHECK(turn.text("SELECT count(*)::text FROM engine.chat_messages WHERE role = 'assistant'") ==
          "0");
  }
}
