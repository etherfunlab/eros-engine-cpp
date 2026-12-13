// SPDX-License-Identifier: MIT
#include "support/fake_provider.hpp"

#include <ada.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/host_name_verification.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/beast/ssl/ssl_stream.hpp>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

// The process environment, which the child inherits. glibc's <unistd.h> declares it; macOS's does
// not.
#ifdef __APPLE__
extern "C" char** environ;
#endif

namespace eros::llm::testing {

namespace fs = std::filesystem;

namespace {

constexpr int PORT_LINE_TIMEOUT_MS = 30'000;

fs::path testdata(std::string_view name) {
  return fs::path{EROS_REPO_ROOT} / "tools" / "fake-provider" / "testdata" / name;
}

fs::path make_work_dir() {
  std::string pattern = (fs::temp_directory_path() / "eros-fake-XXXXXX").string();
  if (mkdtemp(pattern.data()) == nullptr) {
    throw std::runtime_error("cannot create a work directory: " +
                             std::string{std::strerror(errno)});
  }
  return pattern;
}

// The first line of `fd`, without its newline; throws when the pipe closes or `timeout_ms` passes
// before a whole line has arrived.
std::string read_first_line(int fd, int timeout_ms) {
  std::string line;
  while (true) {
    pollfd waiting{.fd = fd, .events = POLLIN, .revents = 0};
    if (poll(&waiting, 1, timeout_ms) <= 0) {
      throw std::runtime_error("the fake provider printed no port line in time");
    }
    char byte = 0;
    if (read(fd, &byte, 1) != 1) {
      throw std::runtime_error("the fake provider exited before it printed its port, after '" +
                               line + "'");
    }
    if (byte == '\n') {
      return line;
    }
    line.push_back(byte);
  }
}

} // namespace

FakeProvider::FakeProvider(const core::Value& script, bool tls) : tls_(tls) {
  work_ = make_work_dir();
  try {
    const fs::path script_path = work_ / "script.json";
    const fs::path log_path = work_ / "log.jsonl";
    std::ofstream{script_path} << script.dump();

    std::vector<std::string> args{
        EROS_PYTHON,
        (fs::path{EROS_REPO_ROOT} / "tools" / "fake-provider" / "fake_provider.py").string(),
        "--port",
        "0",
        "--script",
        script_path.string(),
        "--log",
        log_path.string(),
    };
    if (tls) {
      args.emplace_back("--tls-cert");
      args.push_back(testdata("server.pem").string());
      args.emplace_back("--tls-key");
      args.push_back(testdata("server-key.pem").string());
    }
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& arg : args) {
      argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    std::array<int, 2> pipe_ends{};
    if (pipe(pipe_ends.data()) != 0) {
      throw std::runtime_error("cannot make a pipe: " + std::string{std::strerror(errno)});
    }
    const auto [read_end, write_end] = pipe_ends;
    // The child's stdout is the write end; the file actions close every other copy in the child.
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, write_end, STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, read_end);
    posix_spawn_file_actions_addclose(&actions, write_end);
    const int spawned = posix_spawn(&pid_, EROS_PYTHON, &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(write_end);
    stdout_fd_ = read_end;
    if (spawned != 0) {
      pid_ = -1;
      throw std::runtime_error("cannot start " EROS_PYTHON ": " +
                               std::string{std::strerror(spawned)});
    }
    port_ =
        static_cast<std::uint16_t>(std::stoul(read_first_line(stdout_fd_, PORT_LINE_TIMEOUT_MS)));
  } catch (...) {
    stop();
    throw;
  }
}

FakeProvider::~FakeProvider() { stop(); }

void FakeProvider::stop() noexcept {
  if (pid_ > 0) {
    kill(pid_, SIGKILL);
    int status = 0;
    waitpid(pid_, &status, 0);
    pid_ = -1;
  }
  if (stdout_fd_ >= 0) {
    close(stdout_fd_);
    stdout_fd_ = -1;
  }
  std::error_code ignored;
  fs::remove_all(work_, ignored);
}

std::string FakeProvider::base_url() const {
  return std::string{tls_ ? "https" : "http"} + "://127.0.0.1:" + std::to_string(port_);
}

std::vector<core::Value> FakeProvider::requests() const {
  std::ifstream log{work_ / "log.jsonl"};
  if (!log) {
    throw std::runtime_error("cannot read the fake provider's log");
  }
  std::vector<core::Value> entries;
  for (std::string line; std::getline(log, line);) {
    entries.push_back(core::Value::parse(line));
  }
  return entries;
}

std::string dead_base_url() {
  const int sock = socket(AF_INET, SOCK_STREAM, 0);
  if (sock < 0) {
    throw std::runtime_error("cannot make a socket: " + std::string{std::strerror(errno)});
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof address;
  // The sockets API takes a sockaddr*.
  auto* generic = reinterpret_cast<sockaddr*>(&address);
  const bool bound = bind(sock, generic, length) == 0 && getsockname(sock, generic, &length) == 0;
  close(sock);
  if (!bound) {
    throw std::runtime_error("cannot bind a port: " + std::string{std::strerror(errno)});
  }
  return "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port));
}

namespace {

namespace beast = boost::beast;
namespace http = beast::http;
namespace asio = boost::asio;

template <class Stream>
PostResult send_and_read(Stream& stream, const http::request<http::string_body>& request) {
  http::write(stream, request);
  beast::flat_buffer buffer;
  http::response<http::string_body> response;
  http::read(stream, buffer, response);
  return PostResult{.status = response.result_int(), .body = std::move(response.body())};
}

} // namespace

PostResult post_json(std::string_view url, const core::Value& body) {
  const auto parsed = ada::parse<ada::url_aggregator>(url);
  if (!parsed) {
    throw std::runtime_error("not a URL: " + std::string{url});
  }
  const bool tls = parsed->get_protocol() == "https:";
  const std::string host{parsed->get_hostname()};
  std::string port{parsed->get_port()};
  if (port.empty()) {
    port = tls ? "443" : "80";
  }
  http::request<http::string_body> request{
      http::verb::post, std::string{parsed->get_pathname()} + std::string{parsed->get_search()},
      11};
  request.set(http::field::host, host + ":" + port);
  request.set(http::field::content_type, "application/json");
  request.body() = body.dump();
  request.prepare_payload();

  asio::io_context io;
  const auto endpoints = asio::ip::tcp::resolver{io}.resolve(host, port);
  if (!tls) {
    beast::tcp_stream stream{io};
    stream.connect(endpoints);
    return send_and_read(stream, request);
  }
  asio::ssl::context context{asio::ssl::context::tls_client};
  context.load_verify_file(testdata("ca.pem").string());
  context.set_verify_mode(asio::ssl::verify_peer);
  beast::ssl_stream<beast::tcp_stream> stream{io, context};
  stream.set_verify_callback(asio::ssl::host_name_verification{host});
  beast::get_lowest_layer(stream).connect(endpoints);
  stream.handshake(asio::ssl::stream_base::client);
  return send_and_read(stream, request);
}

} // namespace eros::llm::testing
