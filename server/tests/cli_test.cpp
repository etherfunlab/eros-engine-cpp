// SPDX-License-Identifier: MIT
#include "cli.hpp"
#include "eros/server/build_info.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/options.hpp"
#include "eros/store/query.hpp"
#include "support/fake_provider.hpp"
#include "support/test_database.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

extern char** environ; // NOLINT(readability-redundant-declaration,misc-use-internal-linkage)

namespace {

namespace asio = boost::asio;
using eros::server::build_info::kUpstreamTag;
using eros::server::build_info::kVersion;
using eros::store::ConnectOptions;
using eros::store::EnvLookup;
using eros::store::testing::run_script;
using eros::store::testing::TestDatabase;

struct Outcome {
  int status;
  std::string out;
  std::string err;
};

using Variables = std::map<std::string, std::string, std::less<>>;

// An environment that holds exactly `values`.
EnvLookup variables(Variables values) {
  return [values = std::move(values)](std::string_view name) -> std::optional<std::string> {
    const auto found = values.find(name);
    if (found == values.end()) {
      return std::nullopt;
    }
    return found->second;
  };
}

Outcome call(std::initializer_list<std::string_view> words, const EnvLookup& env = variables({})) {
  const std::vector<std::string_view> args(words);
  std::ostringstream out;
  std::ostringstream err;
  const int status = eros::server::run(args, out, err, env);
  return {.status = status, .out = out.str(), .err = err.str()};
}

constexpr std::string_view kUsage =
    "usage: eros-engine-cpp [serve|migrate|seed-personas <dir>|print-openapi|backfill-dreaming "
    "[--dry-run] [--min-rows N] [--limit N] [--instance UUID]|--version]\n";

asio::awaitable<std::int64_t> count_rows(ConnectOptions options, std::string table) {
  auto connection = (co_await eros::store::Connection::connect(std::move(options))).value();
  co_return (co_await eros::store::query_scalar<std::int64_t>("SELECT count(*) FROM " + table)
                 .fetch_one(connection))
      .value();
}

// The rows of `_sqlx_migrations`.
std::int64_t bookkeeping_rows(const ConnectOptions& options) {
  asio::io_context io;
  return eros::store::testing::run(io, count_rows(options, "_sqlx_migrations"));
}

// `postgres://user:password@host:port/database` for the settings of a test database, with the host
// and the database replaced.
std::string url_for(const ConnectOptions& options, std::string_view host,
                    std::string_view database) {
  const auto encode = [](std::string_view text) {
    std::string encoded;
    for (const char c : text) {
      if (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '.' || c == '_' ||
          c == '~') {
        encoded += c;
      } else {
        encoded += std::format("%{:02X}", static_cast<unsigned char>(c));
      }
    }
    return encoded;
  };
  std::string url = "postgres://" + encode(options.username);
  if (options.password) {
    url += ":" + encode(*options.password);
  }
  return std::format("{}@{}:{}/{}", url, host, options.port, encode(database));
}

std::string url_with_host(const ConnectOptions& options, std::string_view host) {
  return url_for(options, host, options.database.value_or(options.username));
}

// How a test starts the executable, beyond the parent's environment.
struct Launch {
  // Set in the child's environment, over the parent's.
  Variables environment;
  // Signals the child starts with ignored, as a script's background job does. Every other signal
  // the executable handles starts at its default, whatever the test runner inherited.
  std::vector<int> ignored;
  // The child's stdout is a pipe whose reader has gone away, so a write to it raises SIGPIPE.
  bool closed_stdout = false;
  // Left out of the child's environment.
  std::vector<std::string> unset;
  // The child's working directory; the parent's when empty.
  std::filesystem::path directory;
};

// A process the test starts: `eros-engine-cpp` with the parent's environment, then the launch's.
class Child {
public:
  struct Exit {
    bool exited = false;
    int code = 0;
    bool signalled = false;
    int signal = 0;
    std::string err;
  };

  Child(std::string_view subcommand, const Launch& launch) {
    std::vector<std::string> entries;
    for (char** entry = environ; *entry != nullptr; ++entry) {
      const std::string_view text = *entry;
      const std::string name{text.substr(0, text.find('='))};
      if (!launch.environment.contains(name) &&
          std::ranges::find(launch.unset, name) == launch.unset.end()) {
        entries.emplace_back(text);
      }
    }
    for (const auto& [name, value] : launch.environment) {
      entries.push_back(std::format("{}={}", name, value));
    }
    std::vector<char*> envp;
    envp.reserve(entries.size() + 1);
    for (std::string& entry : entries) {
      envp.push_back(entry.data());
    }
    envp.push_back(nullptr);

    std::string program = EROS_ENGINE_CPP_EXE;
    std::string word{subcommand};
    std::vector<char*> argv{program.data(), word.data(), nullptr};

    std::array<int, 2> pipe_ends{};
    if (pipe(pipe_ends.data()) != 0) {
      throw std::runtime_error("pipe");
    }
    std::array<int, 2> stdout_ends{-1, -1};
    if (launch.closed_stdout) {
      // Nobody reads: the read end is closed here, before the child has the write end.
      if (pipe(stdout_ends.data()) != 0) {
        throw std::runtime_error("pipe");
      }
      close(stdout_ends.at(0));
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    if (launch.closed_stdout) {
      posix_spawn_file_actions_adddup2(&actions, stdout_ends.at(1), STDOUT_FILENO);
      posix_spawn_file_actions_addclose(&actions, stdout_ends.at(1));
    } else {
      posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    }
    posix_spawn_file_actions_adddup2(&actions, pipe_ends.at(1), STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, pipe_ends.at(0));
    posix_spawn_file_actions_addclose(&actions, pipe_ends.at(1));
    if (!launch.directory.empty()) {
      // macOS 26 deprecates the `_np` name for `posix_spawn_file_actions_addchdir`, which
      // macOS 15 and glibc 2.39 do not have yet.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
      posix_spawn_file_actions_addchdir_np(&actions, launch.directory.c_str());
#pragma GCC diagnostic pop
    }

    // The signals the executable handles start at their default, except those the launch ignores,
    // which the child inherits from this process for the length of the spawn.
    sigset_t defaults;
    sigemptyset(&defaults);
    for (const int number : {SIGINT, SIGTERM, SIGPIPE}) {
      if (std::ranges::find(launch.ignored, number) == launch.ignored.end()) {
        sigaddset(&defaults, number);
      }
    }
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setsigdefault(&attributes, &defaults);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGDEF);
    std::vector<struct sigaction> before(launch.ignored.size());
    struct sigaction ignore{};
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    for (std::size_t i = 0; i < launch.ignored.size(); ++i) {
      sigaction(launch.ignored[i], &ignore, &before[i]);
    }
    const int started =
        posix_spawn(&pid_, program.c_str(), &actions, &attributes, argv.data(), envp.data());
    for (std::size_t i = 0; i < launch.ignored.size(); ++i) {
      sigaction(launch.ignored[i], &before[i], nullptr);
    }
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    if (launch.closed_stdout) {
      close(stdout_ends.at(1));
    }
    close(pipe_ends.at(1));
    stderr_ = pipe_ends.at(0);
    if (started != 0) {
      close(stderr_);
      throw std::runtime_error("posix_spawn");
    }
  }
  Child(const Child&) = delete;
  Child& operator=(const Child&) = delete;
  ~Child() {
    if (!reaped_) {
      kill(pid_, SIGKILL);
      waitpid(pid_, nullptr, 0);
    }
    close(stderr_);
  }

  void send(int number) const { kill(pid_, number); }

  // Reads what the child wrote to stderr until it closes it, then reaps it.
  Exit wait() {
    Exit done;
    std::array<char, 4096> buffer{};
    while (true) {
      const ssize_t count = read(stderr_, buffer.data(), buffer.size());
      if (count <= 0) {
        break;
      }
      done.err.append(buffer.data(), static_cast<std::size_t>(count));
    }
    int status = 0;
    waitpid(pid_, &status, 0);
    reaped_ = true;
    done.exited = WIFEXITED(status);
    done.code = done.exited ? WEXITSTATUS(status) : 0;
    done.signalled = WIFSIGNALED(status);
    done.signal = done.signalled ? WTERMSIG(status) : 0;
    return done;
  }

private:
  pid_t pid_ = 0;
  int stderr_ = -1;
  bool reaped_ = false;
};

// A TCP port on the loopback that accepts connections and never answers.
class Silent {
public:
  Silent() : listener_(socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof address;
    if (listener_ < 0 || bind(listener_, reinterpret_cast<sockaddr*>(&address), length) != 0 ||
        listen(listener_, 1) != 0 ||
        getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
      throw std::runtime_error("loopback listener");
    }
    port_ = ntohs(address.sin_port);
  }
  Silent(const Silent&) = delete;
  Silent& operator=(const Silent&) = delete;
  ~Silent() {
    if (accepted_ >= 0) {
      close(accepted_);
    }
    close(listener_);
  }

  [[nodiscard]] std::uint16_t port() const { return port_; }

  // Waits up to `timeout` for one connection.
  bool accept_within(std::chrono::milliseconds timeout) {
    pollfd waiting{.fd = listener_, .events = POLLIN, .revents = 0};
    if (poll(&waiting, 1, static_cast<int>(timeout.count())) != 1) {
      return false;
    }
    accepted_ = accept(listener_, nullptr, nullptr);
    return accepted_ >= 0;
  }

private:
  int listener_;
  int accepted_ = -1;
  std::uint16_t port_ = 0;
};

// A TCP relay to the test server, on a thread of its own. Once the client has sent
// `pg_advisory_unlock`, the last statement of a migration run, a lone `Sync` from it (the ping that
// takes the connection back into the pool) is passed on and nothing the server sends reaches the
// client again: a network that blackholes once the migrations are applied.
class Blackhole {
public:
  Blackhole(const std::string& host, std::uint16_t port)
      : acceptor_(io_, {asio::ip::make_address("127.0.0.1"), 0}),
        server_(asio::ip::tcp::resolver(io_).resolve(host, std::to_string(port))),
        port_(acceptor_.local_endpoint().port()) {
    asio::co_spawn(io_, serve(), asio::detached);
    thread_ = std::thread([this] { io_.run(); });
  }
  Blackhole(const Blackhole&) = delete;
  Blackhole& operator=(const Blackhole&) = delete;
  Blackhole(Blackhole&&) = delete;
  Blackhole& operator=(Blackhole&&) = delete;
  // Only posting and joining can throw, and in a test that ends the run.
  // NOLINTNEXTLINE(bugprone-exception-escape)
  ~Blackhole() {
    close();
    thread_.join();
  }

  [[nodiscard]] std::uint16_t port() const { return port_; }

  // Ends every session and stops accepting.
  void close() {
    asio::post(io_, [this] {
      boost::system::error_code ignored;
      std::ignore = acceptor_.close(ignored);
      for (const auto& socket : sockets_) {
        std::ignore = socket->close(ignored);
      }
    });
  }

private:
  using Socket = std::shared_ptr<asio::ip::tcp::socket>;

  asio::awaitable<void> serve() {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await asio::this_coro::executor;
    while (true) {
      auto client = std::make_shared<asio::ip::tcp::socket>(io_);
      auto [accept_error] =
          co_await acceptor_.async_accept(*client, asio::as_tuple(asio::use_awaitable));
      if (accept_error) {
        co_return;
      }
      auto upstream = std::make_shared<asio::ip::tcp::socket>(io_);
      auto [connect_error, endpoint] =
          co_await asio::async_connect(*upstream, server_, asio::as_tuple(asio::use_awaitable));
      if (connect_error) {
        co_return;
      }
      sockets_.push_back(client);
      sockets_.push_back(upstream);
      asio::co_spawn(io_, pump(client, upstream, false), asio::detached);
      asio::co_spawn(io_, pump(upstream, client, true), asio::detached);
    }
  }

  asio::awaitable<void> pump(Socket from, Socket to, bool from_server) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_await asio::this_coro::executor;
    std::array<char, 8192> buffer{};
    boost::system::error_code ignored;
    while (true) {
      auto [read_error, size] =
          co_await from->async_read_some(asio::buffer(buffer), asio::as_tuple(asio::use_awaitable));
      if (read_error) {
        std::ignore = to->close(ignored);
        co_return;
      }
      const std::string_view chunk(buffer.data(), size);
      if (!from_server) {
        constexpr std::string_view lone_sync{"S\0\0\0\4", 5};
        if (chunk.contains("pg_advisory_unlock")) {
          unlocked_ = true;
        } else if (unlocked_ && chunk == lone_sync) {
          stalled_ = true;
        }
      } else if (stalled_) {
        continue;
      }
      auto [write_error, written] =
          co_await asio::async_write(*to, asio::buffer(chunk), asio::as_tuple(asio::use_awaitable));
      if (write_error) {
        std::ignore = from->close(ignored);
        co_return;
      }
    }
  }

  asio::io_context io_;
  asio::ip::tcp::acceptor acceptor_;
  asio::ip::tcp::resolver::results_type server_;
  std::uint16_t port_;
  std::vector<Socket> sockets_;
  bool unlocked_ = false;
  bool stalled_ = false;
  std::thread thread_;
};

// A directory of its own, which the child uses as its temporary directory.
class ScratchDirectory {
public:
  ScratchDirectory() {
    std::string pattern = (std::filesystem::temp_directory_path() / "eros-cli-XXXXXX").string();
    if (mkdtemp(pattern.data()) == nullptr) {
      throw std::runtime_error("mkdtemp");
    }
    path_ = pattern;
  }
  ScratchDirectory(const ScratchDirectory&) = delete;
  ScratchDirectory& operator=(const ScratchDirectory&) = delete;
  ~ScratchDirectory() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }
  [[nodiscard]] std::size_t entries() const {
    return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator(path_),
                                                  std::filesystem::directory_iterator{}));
  }

private:
  std::filesystem::path path_;
};

// A model configuration that passes every boot gate with no key in the process environment: its
// only task routes embeddings through OpenRouter, whose key `serve` reads from the environment it
// is given.
constexpr std::string_view kBootModelConfig =
    "[tasks.embedding]\nmodel = \"openai/text-embedding-3-small@openrouter\"\n";

// `kBootModelConfig` written into `directory`, and the variables `serve` needs to get past the
// model configuration: the OpenRouter key and the configuration's path.
Variables boot_variables(const ScratchDirectory& directory, Variables more) {
  const std::filesystem::path path = directory.path() / "model_config.toml";
  std::ofstream(path) << kBootModelConfig;
  more.emplace("OPENROUTER_API_KEY", "test-key");
  more.emplace("MODEL_CONFIG_PATH", path.string());
  return more;
}

} // namespace

TEST_CASE("build info carries a bare upstream tag") {
  REQUIRE(std::regex_match(std::string{kUpstreamTag}, std::regex{R"(v\d+\.\d+\.\d+)"}));
  // A release takes the version of the upstream tag it follows; a fix release or a pre-release
  // has a suffix after it.
  const std::string_view upstream_version = kUpstreamTag.substr(1);
  REQUIRE(kVersion.starts_with(upstream_version));
  REQUIRE(std::regex_match(std::string{kVersion.substr(upstream_version.size())},
                           std::regex{R"((-\d+|-dev\.\d+)?)"}));
}

TEST_CASE("the version flag prints name, version and upstream tag") {
  const auto got = call({"--version"});
  REQUIRE(got.status == 0);
  REQUIRE(got.out == std::format("eros-engine-cpp {} (eros-engine {})\n", kVersion, kUpstreamTag));
  REQUIRE(got.err.empty());
}

// Upstream's line word for word, with the program's own name and `--version`.
TEST_CASE("cli::usage_line_is_upstreams_with_identity") {
  const auto got = call({"frobnicate"});
  REQUIRE(got.err ==
          "unknown subcommand: frobnicate\nusage: eros-engine-cpp [serve|migrate|seed-personas "
          "<dir>|print-openapi|backfill-dreaming [--dry-run] [--min-rows N] [--limit N] "
          "[--instance UUID]|--version]\n");
}

TEST_CASE("cli::unknown_subcommand_exits_2") {
  // Upstream has no `--help`.
  for (const std::string_view name : {"frobnicate", "--help", ""}) {
    const auto got = call({name, "ignored"});
    INFO(name);
    REQUIRE(got.status == 2);
    REQUIRE(got.out.empty());
    REQUIRE(got.err == std::format("unknown subcommand: {}\n{}", name, kUsage));
  }
}

// No subcommand is `serve`, which reads its configuration before anything else and refuses boot
// with the first variable it cannot use.
TEST_CASE("cli::serve_boot_error_is_anyhow_text") {
  for (const auto& words : {
           std::initializer_list<std::string_view>{},
           std::initializer_list<std::string_view>{"serve"},
       }) {
    const auto got = call(words, variables({{"BYOK_CALLER_SECRET", "short"}}));
    REQUIRE(got.status == 1);
    REQUIRE(got.out.empty());
    REQUIRE(got.err == "Error: BYOK_CALLER_SECRET must be at least 32 bytes\n");
  }
}

// The carried document, with only `info.title`, `info.version` and `info.license` replaced: as
// upstream prints it, two-space pretty JSON and one new line, and nothing else on stdout.
TEST_CASE("cli::print_openapi_replaces_only_identity") {
  const auto got = call({"print-openapi"}, variables({{"BYOK_CALLER_SECRET", "short"}}));
  REQUIRE(got.status == 0);
  REQUIRE(got.err.empty());
  const auto carried_path = std::filesystem::path{EROS_REPO_ROOT} / "carried" / "crates" /
                            "eros-engine-server" / "openapi.json";
  std::ifstream in(carried_path, std::ios::binary);
  const std::string carried{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  REQUIRE(carried.starts_with("{\n  \"openapi\": \"3.1.0\",\n  \"info\": {\n"));

  // Line for line, the four lines of the identity differ and nothing else.
  const auto lines = [](std::string_view text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t end = text.find('\n'); end != std::string_view::npos;
         start = end + 1, end = text.find('\n', start)) {
      out.emplace_back(text.substr(start, end - start));
    }
    out.emplace_back(text.substr(start));
    return out;
  };
  const auto printed = lines(got.out);
  const auto upstream = lines(carried);
  REQUIRE(printed.size() == upstream.size());
  REQUIRE(upstream[3] == "    \"title\": \"eros-engine API\",");
  REQUIRE(upstream[6] == "      \"name\": \"AGPL-3.0-only\",");
  REQUIRE(upstream[7] == "      \"identifier\": \"AGPL-3.0-only\"");
  REQUIRE(upstream[9] == std::format("    \"version\": \"{}\"", kUpstreamTag.substr(1)));
  for (std::size_t i = 0; i < printed.size(); ++i) {
    INFO("line " << i + 1);
    if (i == 3) {
      CHECK(printed[i] == "    \"title\": \"eros-engine-cpp API\",");
    } else if (i == 6) {
      CHECK(printed[i] == "      \"name\": \"MIT\",");
    } else if (i == 7) {
      CHECK(printed[i] == "      \"identifier\": \"MIT\"");
    } else if (i == 9) {
      CHECK(printed[i] == std::format("    \"version\": \"{}\"", kVersion));
    } else {
      CHECK(printed[i] == upstream[i]);
    }
  }
  // Read as documents, everything outside the identity is equal.
  auto printed_document = nlohmann::ordered_json::parse(got.out);
  auto upstream_document = nlohmann::ordered_json::parse(carried);
  CHECK(printed_document["info"]["title"] == "eros-engine-cpp API");
  CHECK(printed_document["info"]["version"] == kVersion);
  CHECK(printed_document["info"]["license"] ==
        nlohmann::ordered_json({{"name", "MIT"}, {"identifier", "MIT"}}));
  for (auto* document : {&printed_document, &upstream_document}) {
    for (const char* key : {"title", "version", "license"}) {
      (*document)["info"].erase(key);
    }
  }
  CHECK(printed_document == upstream_document);
  CHECK(got.out.ends_with("}\n"));
}

TEST_CASE("the version flag takes no further arguments") {
  const auto got = call({"--version", "x"});
  REQUIRE(got.status == 2);
  REQUIRE(got.out.empty());
  REQUIRE(got.err == kUsage);
}

// anyhow's `{:?}` of `context("DATABASE_URL is required")` over `VarError::NotPresent`, which
// `main` prints after `Error: `.
TEST_CASE("cli::migrate_without_database_url") {
  const auto got = call({"migrate"});
  REQUIRE(got.status == 1);
  REQUIRE(got.out.empty());
  REQUIRE(got.err ==
          "Error: DATABASE_URL is required\n\nCaused by:\n    environment variable not found\n");
}

// The pool gives up on a port nobody listens on, and its message is fixed text.
TEST_CASE("cli::migrate_connect_failure_hides_password") {
  const auto got =
      call({"migrate"}, variables({{"DATABASE_URL", "postgres://u:s3cret@localhost:1/db"}}));
  REQUIRE(got.status == 1);
  REQUIRE(got.out.empty());
  REQUIRE(got.err.starts_with("Error: failed to connect to DATABASE_URL\n\nCaused by:\n"));
  REQUIRE_FALSE(got.err.contains("s3cret"));
}

// The failure carries what the server says, which the password must not enter: a server that
// accepts the login and has no such database. A server that checks passwords is given the real one,
// or it would refuse the login before it looked for the database.
TEST_CASE("cli::migrate_server_failure_hides_password", "[db]") {
  const TestDatabase database;
  ConnectOptions options = database.options();
  if (!options.password || options.password->empty()) {
    options.password = "s3cret";
  }
  const std::string secret = *options.password;
  const std::string missing = std::format("eros_no_such_db_{:08x}", std::random_device{}());
  const auto got =
      call({"migrate"}, variables({{"DATABASE_URL", url_for(options, options.host, missing)}}));
  INFO(got.err);
  REQUIRE(got.status == 1);
  REQUIRE(got.out.empty());
  REQUIRE(got.err.starts_with("Error: failed to connect to DATABASE_URL\n\nCaused by:\n"));
  REQUIRE(got.err.contains("does not exist"));
  REQUIRE_FALSE(got.err.contains(secret));
}

// A URL sqlx refuses fails inside `pool::build`, so it carries the same context; its two causes are
// numbered.
TEST_CASE("cli::migrate_unparsable_url") {
  const auto got = call({"migrate"}, variables({{"DATABASE_URL", "postgres://u@h:99999/db"}}));
  REQUIRE(got.status == 1);
  REQUIRE(got.out.empty());
  REQUIRE(got.err == "Error: failed to connect to DATABASE_URL\n\nCaused by:\n"
                     "    0: error with configuration: invalid port number\n"
                     "    1: invalid port number\n");
  // `PgSslMode::from_str` returns a `sqlx::Error`, which `Error::config` wraps again.
  const auto ssl =
      call({"migrate"}, variables({{"DATABASE_URL", "postgres://u@h/db?sslmode=bogus"}}));
  REQUIRE(ssl.status == 1);
  REQUIRE(ssl.out.empty());
  REQUIRE(ssl.err ==
          "Error: failed to connect to DATABASE_URL\n\nCaused by:\n"
          "    0: error with configuration: error with configuration: unknown value \"bogus\" for "
          "`ssl_mode`\n"
          "    1: error with configuration: unknown value \"bogus\" for `ssl_mode`\n"
          "    2: unknown value \"bogus\" for `ssl_mode`\n");
}

TEST_CASE("cli::migrate_fresh", "[db]") {
  const TestDatabase database;
  const auto got = call({"migrate"}, variables({{"DATABASE_URL", database.url()}}));
  REQUIRE(got.err.empty());
  REQUIRE(got.status == 0);
  // tracing-subscriber's default format: an RFC 3339 UTC time in microseconds, the level padded to
  // five, the target, and the message.
  const std::regex logged(
      R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{6}Z  INFO eros_engine_cpp: running migrations…\n)"
      R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{6}Z  INFO eros_engine_cpp: migrations applied\n)");
  REQUIRE(std::regex_match(got.out, logged));
  REQUIRE(bookkeeping_rows(database.options()) == 22);
  // A second run finds nothing to do.
  const auto again = call({"migrate"}, variables({{"DATABASE_URL", database.url()}}));
  REQUIRE(again.err.empty());
  REQUIRE(again.status == 0);
  REQUIRE(bookkeeping_rows(database.options()) == 22);
}

// Upstream's runtime drops the task that pings the released connection when `main` returns, so the
// command exits however long the ping would wait. The ping may not even have been sent by then.
TEST_CASE("cli::migrate_exits_without_waiting_for_the_release_ping", "[db]") {
  const TestDatabase database;
  if (database.options().host.starts_with('/')) {
    SKIP("DATABASE_URL names a socket directory");
  }
  Blackhole relay(database.options().host, database.options().port);
  ConnectOptions through = database.options();
  through.port = relay.port();
  const auto url = url_for(through, "127.0.0.1", database.name());
  auto migrating = std::async(
      std::launch::async, [&url] { return call({"migrate"}, variables({{"DATABASE_URL", url}})); });
  const bool exited = migrating.wait_for(std::chrono::seconds{10}) == std::future_status::ready;
  // Ends the ping, if the command still waits on it.
  relay.close();
  const auto got = migrating.get();
  INFO(got.err);
  CHECK(exited);
  CHECK(got.status == 0);
  CHECK(bookkeeping_rows(database.options()) == 22);
}

TEST_CASE("cli::migrate_dirty", "[db]") {
  const TestDatabase database;
  const auto env = variables({{"DATABASE_URL", database.url()}});
  REQUIRE(call({"migrate"}, env).status == 0);
  REQUIRE(run_script(database.options(),
                     "UPDATE _sqlx_migrations SET success = false WHERE version = 90"));
  const auto got = call({"migrate"}, env);
  REQUIRE(got.status == 1);
  REQUIRE(got.err ==
          "Error: migrate failed\n\nCaused by:\n    migration 90 is partially applied; fix and "
          "remove row from `_sqlx_migrations` table\n");
}

// libpq reads `PGHOSTADDR` and then connects to that address whatever the URL names; sqlx uses it
// only where the URL names no host. 192.0.2.1 is reserved for documentation: nothing answers.
TEST_CASE("cli::executable_ignores_pghostaddr_for_a_url_host", "[db]") {
  const TestDatabase database;
  if (database.options().host.starts_with('/')) {
    SKIP("DATABASE_URL names a socket directory");
  }
  const Variables environment = {
      {"DATABASE_URL", url_with_host(database.options(), "127.0.0.1")},
      {"PGHOSTADDR", "192.0.2.1"},
  };
  Child child("migrate", {
                             .environment = environment,
                             .ignored = {},
                             .closed_stdout = false,
                             .unset = {},
                             .directory = {},
                         });
  const auto done = child.wait();
  INFO(done.err);
  REQUIRE(done.exited);
  REQUIRE(done.code == 0);
  REQUIRE(bookkeeping_rows(database.options()) == 22);
}

// The executable removes the files it wrote for PEM text, and still dies by the signal.
TEST_CASE("cli::executable_removes_pem_files_when_signalled") {
  const int number = GENERATE(SIGTERM, SIGINT);
  INFO("signal " << number);
  Silent server;
  const ScratchDirectory directory;
  const Variables environment = {
      {"DATABASE_URL", std::format("postgres://u@127.0.0.1:{}/db", server.port())},
      {"PGSSLROOTCERT", "-----BEGIN CERTIFICATE-----\nMIIBsignal\n-----END CERTIFICATE-----"},
      {"TMPDIR", directory.path().string()},
  };
  Child child("migrate", {
                             .environment = environment,
                             .ignored = {},
                             .closed_stdout = false,
                             .unset = {},
                             .directory = {},
                         });
  // The child is connecting, so it has parsed the URL and its event loop runs.
  REQUIRE(server.accept_within(std::chrono::seconds(10)));
  REQUIRE(directory.entries() == 1);
  child.send(number);
  const auto done = child.wait();
  INFO(done.err);
  CHECK(done.signalled);
  CHECK(done.signal == number);
  CHECK(directory.entries() == 0);
}

// A signal caught while the URL is parsed, which then fails, still ends the process by that
// signal, as it ends upstream: the command does not return before the caught signal is handled.
TEST_CASE("cli::signal_before_an_early_return_is_not_swallowed") {
  const int number = GENERATE(SIGTERM, SIGINT);
  INFO("signal " << number);
  const pid_t pid = fork();
  REQUIRE(pid >= 0);
  if (pid == 0) {
    const EnvLookup env = [number](std::string_view name) -> std::optional<std::string> {
      if (name == "DATABASE_URL") {
        return "postgres://u@h/db?sslmode=bogus";
      }
      if (name == "PGPORT") {
        std::raise(number);
      }
      return std::nullopt;
    };
    std::ostringstream out;
    std::ostringstream err;
    const std::vector<std::string_view> args{"migrate"};
    _exit(eros::server::run(args, out, err, env));
  }
  int status = 0;
  REQUIRE(waitpid(pid, &status, 0) == pid);
  CHECK(WIFSIGNALED(status));
  CHECK(WTERMSIG(status) == number);
}

// A signal the process started with ignored stays ignored, as upstream installs no handler: a
// script's background job runs on when its process group is interrupted.
TEST_CASE("cli::executable_keeps_ignored_signals_ignored") {
  Silent server;
  const ScratchDirectory directory;
  const Variables environment = {
      {"DATABASE_URL", std::format("postgres://u@127.0.0.1:{}/db", server.port())},
      {"PGSSLROOTCERT", "-----BEGIN CERTIFICATE-----\nMIIBignored\n-----END CERTIFICATE-----"},
      {"TMPDIR", directory.path().string()},
  };
  Child child("migrate", {
                             .environment = environment,
                             .ignored = {SIGINT, SIGTERM},
                             .closed_stdout = false,
                             .unset = {},
                             .directory = {},
                         });
  REQUIRE(server.accept_within(std::chrono::seconds(10)));
  REQUIRE(directory.entries() == 1);
  child.send(SIGINT);
  child.send(SIGTERM);
  // It goes on to its own outcome: the pool gives up on the server that never answers.
  const auto done = child.wait();
  INFO(done.err);
  CHECK_FALSE(done.signalled);
  REQUIRE(done.exited);
  CHECK(done.code == 1);
  CHECK(done.err.starts_with("Error: failed to connect to DATABASE_URL\n\nCaused by:\n"));
}

// Rust's runtime ignores SIGPIPE before `main`, so a log reader that went away costs upstream its
// log lines and nothing else.
TEST_CASE("cli::executable_survives_a_closed_stdout", "[db]") {
  const TestDatabase database;
  const Variables environment = {{"DATABASE_URL", database.url()}};
  Child child("migrate", {
                             .environment = environment,
                             .ignored = {},
                             .closed_stdout = true,
                             .unset = {},
                             .directory = {},
                         });
  const auto done = child.wait();
  INFO(done.err);
  CHECK_FALSE(done.signalled);
  REQUIRE(done.exited);
  CHECK(done.code == 0);
  CHECK(bookkeeping_rows(database.options()) == 22);
}

// `seed-personas` connects first, so a missing variable is the first thing it reports.
TEST_CASE("cli::seed_personas_without_database_url") {
  const auto got = call({"seed-personas", "/nowhere"});
  REQUIRE(got.status == 1);
  REQUIRE(got.out.empty());
  REQUIRE(got.err ==
          "Error: DATABASE_URL is required\n\nCaused by:\n    environment variable not found\n");
}

asio::awaitable<std::vector<std::tuple<std::string, std::string>>> genomes(ConnectOptions options) {
  auto connection = (co_await eros::store::Connection::connect(std::move(options))).value();
  co_return (co_await eros::store::query_as<std::tuple<std::string, std::string>>(
                 "SELECT name, id::text FROM engine.persona_genomes ORDER BY name")
                 .fetch_all(connection))
      .value();
}

// Upserts by name: a second run refreshes the same rows in place.
TEST_CASE("cli::seed_personas_upserts_by_name", "[db]") {
  const TestDatabase database;
  const auto env = variables({{"DATABASE_URL", database.url()}});
  REQUIRE(call({"migrate"}, env).status == 0);
  const std::string directory =
      (std::filesystem::path{EROS_REPO_ROOT} / "carried" / "examples" / "personas").string();

  const auto first = call({"seed-personas", directory}, env);
  INFO(first.err);
  REQUIRE(first.status == 0);
  REQUIRE(first.err.empty());
  asio::io_context io;
  const auto seeded = eros::store::testing::run(io, genomes(database.options()));
  REQUIRE(seeded.size() == 3);
  CHECK(std::get<0>(seeded[0]) == "Aria");
  CHECK(std::get<0>(seeded[1]) == "Kenji");
  CHECK(std::get<0>(seeded[2]) == "Miel");
  for (const auto& [name, id] : seeded) {
    CHECK(first.out.contains(
        std::format("  INFO eros_engine_cpp: persona inserted name={} id={}\n", name, id)));
  }
  CHECK(
      first.out.ends_with("  INFO eros_engine_cpp: seed-personas complete inserted=3 skipped=0\n"));

  const auto second = call({"seed-personas", directory}, env);
  REQUIRE(second.status == 0);
  REQUIRE(eros::store::testing::run(io, genomes(database.options())) == seeded);
  for (const auto& [name, id] : seeded) {
    CHECK(second.out.contains(
        std::format("  INFO eros_engine_cpp: persona refreshed name={} id={}\n", name, id)));
  }
  CHECK(second.out.ends_with(
      "  INFO eros_engine_cpp: seed-personas complete inserted=0 skipped=3\n"));
}

// Only `*.toml` files count; a file that does not parse names its path, as Rust's `{:?}` writes it.
TEST_CASE("cli::seed_personas_reports_the_file_it_cannot_use", "[db]") {
  const TestDatabase database;
  const auto env = variables({{"DATABASE_URL", database.url()}});
  REQUIRE(call({"migrate"}, env).status == 0);
  const ScratchDirectory directory;
  std::ofstream(directory.path() / "notes.txt") << "not a persona";
  std::ofstream(directory.path() / "bad.toml") << "name = \"Nameless\"\n";
  const auto got = call({"seed-personas", directory.path().string()}, env);
  REQUIRE(got.status == 1);
  // toml's text, every line of it indented under `Caused by:`.
  REQUIRE(got.err == std::format("Error: parse \"{}\"\n\nCaused by:\n"
                                 "    TOML parse error at line 1, column 1\n"
                                 "      |\n"
                                 "    1 | name = \"Nameless\"\n"
                                 "      | ^^^^^^^^^^^^^^^^^\n"
                                 "    missing field `system_prompt`\n"
                                 "    \n",
                                 (directory.path() / "bad.toml").string()));

  const auto missing = call({"seed-personas", (directory.path() / "absent").string()}, env);
  REQUIRE(missing.status == 1);
  REQUIRE(missing.err ==
          std::format("Error: read_dir({}) failed\n\nCaused by:\n    No such file or "
                      "directory (os error 2)\n",
                      (directory.path() / "absent").string()));
}

// The executable loads the `.env` it finds from its working directory upwards before it reads
// anything else, and never over a variable the process already has.
TEST_CASE("cli::executable_loads_dotenv_first") {
  const ScratchDirectory directory;
  std::filesystem::create_directories(directory.path() / "work");
  std::ofstream(directory.path() / ".env")
      << "DATABASE_URL=postgres://u@h:99999/db\nBYOK_CALLER_SECRET=short\n";
  Child from_file("migrate", {
                                 .environment = {},
                                 .ignored = {},
                                 .closed_stdout = false,
                                 .unset = {"DATABASE_URL"},
                                 .directory = directory.path() / "work",
                             });
  const auto loaded = from_file.wait();
  REQUIRE(loaded.exited);
  CHECK(loaded.code == 1);
  CHECK(loaded.err.contains("invalid port number"));

  Child kept("migrate", {
                            .environment = {{"DATABASE_URL", "postgres://u@h/db?sslmode=bogus"}},
                            .ignored = {},
                            .closed_stdout = false,
                            .unset = {},
                            .directory = directory.path() / "work",
                        });
  const auto process_wins = kept.wait();
  REQUIRE(process_wins.exited);
  CHECK(process_wins.code == 1);
  CHECK(process_wins.err.contains("unknown value \"bogus\" for `ssl_mode`"));
}

// A NUL byte in a `.env` value panics in `set_var` before anything else runs, and the process
// exits as a Rust process whose main thread panics.
TEST_CASE("cli::dotenv_nul_panics_as_set_var_does") {
  const ScratchDirectory directory;
  std::ofstream(directory.path() / ".env") << std::string_view{"EROS_CLI_RAW=a\0b\n", 17};
  const std::string head =
      R"(\nthread 'main' \(\d+\) panicked at )"
      R"(/rustc/48a229ceaefd4985c50990b14116b6d856af0985/library/std/src/env\.rs:362:9:\n)"
      R"(failed to set environment variable `"EROS_CLI_RAW"` to `"a\\0b"`: file name contained )"
      R"(an unexpected NUL byte\n)";
  const std::string note =
      "note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace\n";

  Child plain("migrate", {
                             .environment = {},
                             .ignored = {},
                             .closed_stdout = false,
                             .unset = {"EROS_CLI_RAW", "RUST_BACKTRACE"},
                             .directory = directory.path(),
                         });
  const auto noted = plain.wait();
  REQUIRE(noted.exited);
  CHECK(noted.code == 101);
  CHECK(std::regex_match(noted.err, std::regex(head + note)));

  Child traced("migrate", {
                              .environment = {{"RUST_BACKTRACE", "full"}},
                              .ignored = {},
                              .closed_stdout = false,
                              .unset = {"EROS_CLI_RAW"},
                              .directory = directory.path(),
                          });
  const auto bare = traced.wait();
  REQUIRE(bare.exited);
  CHECK(bare.code == 101);
  CHECK(std::regex_match(bare.err, std::regex(head)));
}

// `serve` connects first, as upstream's `build_state` does, so a missing `DATABASE_URL` refuses
// boot before anything listens.
TEST_CASE("cli::serve_without_database_url") {
  const auto got = call({"serve"});
  REQUIRE(got.status == 1);
  REQUIRE(got.err ==
          "Error: DATABASE_URL is required\n\nCaused by:\n    environment variable not found\n");
  REQUIRE_FALSE(got.out.contains("starting"));
}

namespace {

// A loopback port that was free a moment ago.
std::uint16_t free_port() {
  asio::io_context io;
  const asio::ip::tcp::acceptor acceptor(io, {asio::ip::make_address("127.0.0.1"), 0});
  return acceptor.local_endpoint().port();
}

// The log lines of `text` from the first that holds `marker`, each without its time stamp.
std::vector<std::string> lines_from(const std::string& text, std::string_view marker) {
  std::vector<std::string> lines;
  const std::size_t found = text.find(marker);
  const std::size_t start = found == std::string::npos ? text.size() : text.rfind('\n', found) + 1;
  std::istringstream in(text.substr(start));
  for (std::string line; std::getline(in, line);) {
    lines.push_back(line.substr(line.find(' ') + 1));
  }
  return lines;
}

} // namespace

// The background tasks keep their switches: switched off, each logs upstream's line. Then the bind,
// whose failure refuses boot with the `io::Error` text.
TEST_CASE("cli::serve_bind_error_is_anyhow_text", "[db]") {
  const TestDatabase database;
  const ScratchDirectory directory;
  asio::io_context io;
  const asio::ip::tcp::acceptor taken(io, {asio::ip::make_address("127.0.0.1"), 0});
  const std::string address = std::format("127.0.0.1:{}", taken.local_endpoint().port());

  const auto on =
      call({"serve"}, variables(boot_variables(directory, {
                                                              {"DATABASE_URL", database.url()},
                                                              {"BIND_ADDR", address},
                                                              {"SUPABASE_JWT_SECRET", "s"},
                                                          })));
  INFO(on.out);
  REQUIRE(on.status == 1);
  CHECK(on.err == std::format("Error: {} (os error {})\n",
                              std::generic_category().message(EADDRINUSE), EADDRINUSE));
  CHECK(on.out.contains(" INFO eros_engine_cpp::pipeline::dreaming: dreaming_scan not configured — "
                        "dreaming sweeper inert\n"));
  // The tasks that are ported have started and may have logged that by now, or what they miss in a
  // database without the schema; the others say once that they are not part of this build.
  auto warned = lines_from(on.out, "dreaming");
  std::erase_if(warned,
                [](const std::string& line) { return !line.contains("not part of this build"); });
  std::vector<std::string> expected;
  for (const auto& [module, name] : std::initializer_list<std::pair<const char*, const char*>>{
           {"chat_queue", "chat-queue worker"},
       }) {
    expected.push_back(std::format(
        " WARN eros_engine_cpp::pipeline::{}: {} is not part of this build", module, name));
  }
  CHECK(warned == expected);
  // The configuration has no world section.
  CHECK(on.out.contains(" INFO eros_engine_cpp::pipeline::world: world_director not configured — "
                        "world sweeper inert\n"));
  CHECK(on.out.contains(" INFO eros_engine_cpp::pipeline::world_town: world_director not "
                        "configured — world_town sweeper inert\n"));

  const auto off =
      call({"serve"}, variables(boot_variables(directory, {
                                                              {"DATABASE_URL", database.url()},
                                                              {"BIND_ADDR", address},
                                                              {"SUPABASE_JWT_SECRET", "s"},
                                                              {"DREAMING_DISABLED", "1"},
                                                              {"SNAPSHOT_DISABLED", "1"},
                                                              {"WORLD_TOWN_DISABLED", "1"},
                                                              {"WORLD_TICK_SECS", "0"},
                                                              {"CHAT_QUEUE_DISABLED", "true"},
                                                              {"PROFILE_REBUILD_DISABLED", "1"},
                                                              {"FACT_GROUPING_DISABLED", "1"},
                                                          })));
  INFO(off.out);
  REQUIRE(off.status == 1);
  const auto said = [](std::string_view module, std::string_view line) {
    return std::format(" INFO eros_engine_cpp::pipeline::{}: {}", module, line);
  };
  CHECK(lines_from(off.out, "dreaming") ==
        std::vector<std::string>{
            said("dreaming", "dreaming sweeper disabled (DREAMING_DISABLED=1 or tick=0)"),
            said("snapshot", "snapshot sweeper disabled (SNAPSHOT_DISABLED=1)"),
            said("world", "world_director not configured — world sweeper inert"),
            said("world_town", "world_town sweeper disabled (WORLD_TOWN_DISABLED)"),
            said("chat_queue", "chat-queue worker disabled (CHAT_QUEUE_DISABLED)"),
            said("profile_rebuild",
                 "profile rebuild sweeper disabled (PROFILE_REBUILD_DISABLED=1 or tick=0)"),
            said("fact_groups", "fact-group sweeper disabled (FACT_GROUPING_DISABLED=1 or tick=0)"),
        });
  const auto world_off =
      call({"serve"}, variables(boot_variables(directory, {
                                                              {"DATABASE_URL", database.url()},
                                                              {"BIND_ADDR", address},
                                                              {"SUPABASE_JWT_SECRET", "s"},
                                                              {"WORLD_DISABLED", "1"},
                                                          })));
  CHECK(world_off.out.contains(
      " INFO eros_engine_cpp::pipeline::world: world sweeper disabled (WORLD_DISABLED)\n"));
  CHECK(world_off.out.contains(" INFO eros_engine_cpp::pipeline::world_town: world_town sweeper "
                               "disabled (WORLD_DISABLED)\n"));

  const auto unreadable =
      call({"serve"}, variables(boot_variables(directory, {
                                                              {"DATABASE_URL", database.url()},
                                                              {"BIND_ADDR", "8080"},
                                                              {"SUPABASE_JWT_SECRET", "s"},
                                                          })));
  CHECK(unreadable.status == 1);
  CHECK(unreadable.err == "Error: invalid socket address\n");
}

// The JWT verifier is built once the pool is up, before the background tasks: with no source the
// database is reached first and boot is refused before any task logs.
TEST_CASE("cli::serve_without_jwt_source_after_pool", "[db]") {
  const TestDatabase database;
  const auto got = call(
      {"serve"}, variables({{"DATABASE_URL", database.url()}, {"OPENROUTER_API_KEY", "test-key"}}));
  INFO(got.out);
  REQUIRE(got.status == 1);
  CHECK(got.err == "Error: no JWT validation source configured: set SUPABASE_URL (preferred) or "
                   "SUPABASE_JWKS_URL for asymmetric JWT validation, and/or SUPABASE_JWT_SECRET "
                   "for the legacy HS256 path\n");
  CHECK_FALSE(got.out.contains("pipeline"));
  const auto unreachable =
      call({"serve"}, variables({{"DATABASE_URL", "postgres://u@127.0.0.1:1/db"}}));
  CHECK(unreachable.err.starts_with("Error: failed to connect to DATABASE_URL\n"));
}

// `build_state` reads `OPENROUTER_API_KEY` once the pool is up, and before the JWT verifier.
TEST_CASE("cli::serve_needs_openrouter_key_after_pool", "[db]") {
  const TestDatabase database;
  const auto got = call({"serve"}, variables({{"DATABASE_URL", database.url()}}));
  REQUIRE(got.status == 1);
  CHECK(
      got.err ==
      "Error: OPENROUTER_API_KEY is required\n\nCaused by:\n    environment variable not found\n");
  CHECK_FALSE(got.out.contains("pipeline"));
  const auto unreachable =
      call({"serve"}, variables({{"DATABASE_URL", "postgres://u@127.0.0.1:1/db"}}));
  CHECK(unreachable.err.starts_with("Error: failed to connect to DATABASE_URL\n"));
}

// The model configuration is loaded after the verifier, then put through upstream's boot gates
// in upstream's order: the first that refuses is the error.
TEST_CASE("cli::serve_model_config_boot_errors", "[db]") {
  const TestDatabase database;
  const ScratchDirectory directory;
  const auto serve = [&](Variables more) {
    more.emplace("DATABASE_URL", database.url());
    more.emplace("SUPABASE_JWT_SECRET", "s");
    more.emplace("OPENROUTER_API_KEY", "test-key");
    return call({"serve"}, variables(std::move(more)));
  };
  const std::string path = (directory.path() / "model_config.toml").string();

  const auto both = serve({{"MODEL_CONFIG_PATH", path}, {"MODEL_CONFIG_DIR", path}});
  CHECK(both.err == "Error: model_config source resolution failed\n\nCaused by:\n    config "
                    "error: MODEL_CONFIG_PATH and MODEL_CONFIG_DIR are mutually exclusive; set "
                    "only one\n");
  const auto missing = serve({{"MODEL_CONFIG_PATH", path}});
  CHECK(missing.err.starts_with(
      std::format("Error: model_config load failed: {}\n\nCaused by:\n    config error: ", path)));
  const auto missing_dir = serve({{"MODEL_CONFIG_DIR", path}});
  CHECK(missing_dir.err.starts_with(std::format(
      "Error: model_config load failed from dir: {}\n\nCaused by:\n    config error: ", path)));

  // Two gates refuse: the earlier one, `validate_providers`, answers; then the later, alone.
  const std::string providers = "[tasks.embedding]\nmodel = \"e@nowhere\"\n";
  const std::string tones = "[tasks.chat_companion]\ntones = { emotional = 2.0 }\n";
  const auto expected = [](const std::string& text, auto gate) {
    const auto config = eros::llm::model_config::ModelConfig::from_toml_str(text).value();
    const auto checked = gate(config);
    REQUIRE_FALSE(checked.has_value());
    return "Error: " + checked.error() + "\n";
  };
  std::ofstream(path) << providers << tones;
  const auto first = serve({{"MODEL_CONFIG_PATH", path}});
  CHECK(first.err ==
        expected(providers + tones, [](const auto& c) { return c.validate_providers(); }));
  std::ofstream(path) << kBootModelConfig << tones;
  const auto later = serve({{"MODEL_CONFIG_PATH", path}});
  CHECK(later.err == expected(std::string{kBootModelConfig} + tones,
                              [](const auto& c) { return c.validate_tones(); }));
  CHECK_FALSE(later.out.contains("pipeline"));

  // The embedding router takes its key from the environment `serve` was given.
  std::ofstream(path) << kBootModelConfig;
  const auto keyless = call({"serve"}, variables({
                                           {"DATABASE_URL", database.url()},
                                           {"SUPABASE_JWT_SECRET", "s"},
                                           {"OPENROUTER_API_KEY", ""},
                                           {"MODEL_CONFIG_PATH", path},
                                       }));
  CHECK(keyless.err == "Error: embedding router construction failed: config error: "
                       "OPENROUTER_API_KEY is unset but [tasks.embedding] routes to @openrouter\n");
}

// The executable serves `/healthz` once it listens, and a signal ends it at once.
TEST_CASE("cli::serve_answers_healthz_until_signalled", "[db]") {
  const TestDatabase database;
  const ScratchDirectory directory;
  const std::uint16_t port = free_port();
  Child child("serve", {
                           .environment =
                               boot_variables(directory,
                                              {
                                                  {"DATABASE_URL", database.url()},
                                                  {"BIND_ADDR", std::format("127.0.0.1:{}", port)},
                                                  {"SUPABASE_JWT_SECRET", "s"},
                                              }),
                           .ignored = {},
                           .closed_stdout = false,
                           .unset = {},
                           .directory = {},
                       });
  asio::io_context io;
  asio::ip::tcp::socket socket(io);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  boost::system::error_code error;
  do {
    socket = asio::ip::tcp::socket(io);
    std::ignore = socket.connect({asio::ip::make_address("127.0.0.1"), port}, error);
    if (error) {
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  } while (error && std::chrono::steady_clock::now() < deadline);
  REQUIRE_FALSE(error);
  asio::write(socket, asio::buffer(std::string_view{"GET /healthz HTTP/1.1\r\nhost: x\r\n\r\n"}));
  std::string head;
  std::array<char, 1024> chunk{};
  while (!head.contains("\r\n\r\n")) {
    head.append(chunk.data(), socket.read_some(asio::buffer(chunk)));
  }
  CHECK(head.starts_with("HTTP/1.1 200 OK\r\ncontent-type: application/json\r\n"));

  child.send(SIGTERM);
  const auto done = child.wait();
  INFO(done.err);
  CHECK(done.signalled);
  CHECK(done.signal == SIGTERM);
}

namespace {

// Two hours of a relationship of the seed's genome, a turn every two minutes.
constexpr std::string_view kHistory = R"(
INSERT INTO engine.persona_genomes (id, name, system_prompt)
VALUES ('00000000-0000-0000-0000-0000000000a1', 'Aria', 'p');
INSERT INTO engine.persona_instances (id, genome_id, owner_uid) VALUES
  ('00000000-0000-0000-0000-0000000000b1', '00000000-0000-0000-0000-0000000000a1',
   '00000000-0000-0000-0000-0000000000c1');
INSERT INTO engine.chat_sessions (id, user_id, instance_id) VALUES
  ('00000000-0000-0000-0000-0000000000d1', '00000000-0000-0000-0000-0000000000c1',
   '00000000-0000-0000-0000-0000000000b1');
INSERT INTO engine.chat_messages (session_id, role, content, sent_at)
SELECT '00000000-0000-0000-0000-0000000000d1', CASE WHEN g % 2 = 0 THEN 'user' ELSE 'assistant' END,
  'm' || g, '2026-09-01T00:00:00Z'::timestamptz + g * interval '1 minute'
FROM generate_series(0, 69) g;
)";

constexpr std::string_view kPlan = "instance_id                               rows  segments\n"
                                   "00000000-0000-0000-0000-0000000000b1        70         2\n"
                                   "1 relationships, 70 rows: 2 scan calls, about 0 arc rewrites\n";

constexpr std::string_view kScanTask =
    "[tasks.dreaming_scan]\nmodel = \"fake/scan\"\nfilter_prompt = \"p\"\n";

} // namespace

TEST_CASE("cli::backfill_refuses_a_flag_with_its_usage") {
  // Before the configuration is read.
  const EnvLookup env = variables({{"BYOK_CALLER_SECRET", "short"}});
  const auto got = call({"backfill-dreaming", "--dry-run", "--force"}, env);
  CHECK(got.status == 2);
  CHECK(got.out.empty());
  CHECK(got.err == "unknown flag: --force\nusage: eros-engine-cpp backfill-dreaming [--dry-run] "
                   "[--min-rows N] [--limit N] [--instance UUID]\n");
  const auto refused = call({"backfill-dreaming"}, env);
  CHECK(refused.status == 1);
  CHECK(refused.err == "Error: BYOK_CALLER_SECRET must be at least 32 bytes\n");
}

// Before a client or a pool is built: there is no key, and no database.
TEST_CASE("cli::backfill_without_a_scan_task_exits_2") {
  const ScratchDirectory directory;
  const std::string path = (directory.path() / "config.toml").string();
  std::ofstream(path) << "[tasks.arc_rewrite]\nmodel = \"fake/arc\"\n";
  for (const auto& words : {
           std::initializer_list<std::string_view>{"backfill-dreaming"},
           std::initializer_list<std::string_view>{"backfill-dreaming", "--dry-run"},
       }) {
    const auto got = call(words, variables({{"MODEL_CONFIG_PATH", path}}));
    CHECK(got.status == 2);
    CHECK(got.out.empty());
    CHECK(got.err == "backfill-dreaming: [tasks.dreaming_scan] is not configured; nothing to scan "
                     "with\n");
  }
  std::ofstream(path) << kScanTask;
  const auto no_database = call({"backfill-dreaming"}, variables({{"MODEL_CONFIG_PATH", path}}));
  CHECK(no_database.status == 1);
  CHECK(no_database.err ==
        "Error: DATABASE_URL is required\n\nCaused by:\n    environment variable not found\n");
}

TEST_CASE("cli::backfill_plans_and_runs", "[db]") {
  const TestDatabase database;
  const ScratchDirectory directory;
  const std::string path = (directory.path() / "config.toml").string();
  const eros::llm::testing::FakeProvider provider(eros::core::Value::parse(R"({"rules":[
      {"match":{"model":"fake/scan"},"times":1,"respond":{"body":{"id":"gen-1","model":"fake/scan",
       "choices":[{"message":{"content":"{\"episode\":\"聊了很久。\"}"}}]}}},
      {"match":{"model":"fake/scan"},"times":9,"respond":{"openrouter_error":
       {"status":400,"code":400,"message":"no"}}}]})"));
  std::ofstream(path) << std::format("[providers.openrouter]\nchat = \"{0}/api/v1/chat/completions"
                                     "\"\nembeddings = \"{0}/v1/embeddings\"\n"
                                     "[tasks.embedding]\nmodel = \"fake/embed@openrouter\"\n{1}",
                                     provider.base_url(), kScanTask);
  const Variables keyless{{"DATABASE_URL", database.url()}, {"MODEL_CONFIG_PATH", path}};
  Variables keyed = keyless;
  keyed.emplace("OPENROUTER_API_KEY", "test-key");

  // A database without the schema.
  const auto bare = call({"backfill-dreaming", "--dry-run"}, variables(keyless));
  CHECK(bare.status == 1);
  CHECK(bare.err.starts_with("Error: error returned from database: relation "));
  CHECK(bare.err.contains("\n\nCaused by:\n    relation "));

  REQUIRE(call({"migrate"}, variables(keyless)).status == 0);
  REQUIRE(run_script(database.options(), std::string(kHistory)));

  // A dry run needs no key and asks nobody.
  const auto dry = call({"backfill-dreaming", "--dry-run"}, variables(keyless));
  CHECK(dry.status == 0);
  CHECK(dry.err.empty());
  CHECK(dry.out == kPlan);
  CHECK(provider.requests().empty());

  // A run needs the key, but nothing to verify tokens with.
  const auto refused = call({"backfill-dreaming"}, variables(keyless));
  CHECK(refused.status == 1);
  CHECK(refused.err == "Error: OPENROUTER_API_KEY is required\n\nCaused by:\n    environment "
                       "variable not found\n");
  CHECK(refused.out.empty());

  // A failed segment is told in the tally and does not fail the command.
  const auto ran = call({"backfill-dreaming"}, variables(keyed));
  INFO(ran.out);
  CHECK(ran.status == 0);
  CHECK(ran.err.empty());
  CHECK(ran.out.starts_with(kPlan));
  CHECK(ran.out.ends_with("segments: 1 ok, 0 empty, 1 failed; relationships skipped: 0\n"));
}
