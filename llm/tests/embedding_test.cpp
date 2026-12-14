// SPDX-License-Identifier: MIT
// The embedding router's choices that no request shows, and the read/write dispatch of Voyage
// clients (upstream builds the router from them directly; no config can aim a Voyage route at a
// fake). The request-level behaviour of the clients and of the custom routes is in the goldens
// `golden::voyage` and `golden::embedding`.

#include "eros/llm/embedding.hpp"

#include "embedding_internal.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/voyage.hpp"

#include "support/embedding_case.hpp"
#include "support/fake_provider.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <expected>
#include <future>
#include <istream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

using eros::core::Value;
using eros::llm::detail::EmbeddingProbe;
using eros::llm::embedding::EmbeddingRouter;
using eros::llm::embedding::OPENROUTER_EMBEDDINGS_URL;
using eros::llm::model_config::ModelConfig;
using eros::llm::testing::EnvGuard;
using eros::llm::testing::FakeProvider;
using eros::llm::testing::run_embedding;

namespace asio = boost::asio;

// A one-shot server on a port of its own: it takes one request, hands back its bytes as sent, and
// answers `body` as a 200.
class OneRequest {
public:
  explicit OneRequest(std::string body)
      : acceptor_(io_, {asio::ip::make_address("127.0.0.1"), 0}),
        raw_(std::async(std::launch::async,
                        [this, reply = std::move(body)] { return serve(reply); })) {}

  // A test that fails before its request arrives must not hang on the accept: a connection of
  // our own ends it.
  // The wake-up is the test's own cleanup: an exception out of it ends the run, which is how a
  // broken test should end. NOLINTNEXTLINE(bugprone-exception-escape)
  ~OneRequest() {
    if (raw_.valid() && raw_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
      asio::io_context wake;
      asio::ip::tcp::socket socket(wake);
      boost::system::error_code ignored;
      // The error code is the point of this overload: a refused wake-up leaves nothing to wake.
      // NOLINTNEXTLINE(bugprone-unused-return-value)
      socket.connect(acceptor_.local_endpoint(), ignored);
    }
  }
  OneRequest(const OneRequest&) = delete;
  OneRequest& operator=(const OneRequest&) = delete;
  OneRequest(OneRequest&&) = delete;
  OneRequest& operator=(OneRequest&&) = delete;

  [[nodiscard]] std::string url() const {
    return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + "/embed";
  }

  std::string raw() { return raw_.get(); }

private:
  std::string serve(const std::string& reply) {
    asio::ip::tcp::socket socket(io_);
    acceptor_.accept(socket);
    asio::streambuf buffer;
    const std::size_t head_size = asio::read_until(socket, buffer, "\r\n\r\n");
    std::string received{asio::buffers_begin(buffer.data()),
                         asio::buffers_begin(buffer.data()) +
                             static_cast<std::ptrdiff_t>(head_size)};
    buffer.consume(head_size);
    constexpr std::string_view LENGTH = "content-length: ";
    const std::size_t at = received.find(LENGTH);
    if (at == std::string::npos) {
      throw std::runtime_error("the request has no content-length");
    }
    const std::size_t length = std::stoul(received.substr(at + LENGTH.size()));
    if (buffer.size() < length) {
      asio::read(socket, buffer, asio::transfer_exactly(length - buffer.size()));
    }
    received.append(asio::buffers_begin(buffer.data()),
                    asio::buffers_begin(buffer.data()) + static_cast<std::ptrdiff_t>(length));
    const std::string answer =
        "HTTP/1.1 200 OK\r\ncontent-type: application/json\r\ncontent-length: " +
        std::to_string(reply.size()) + "\r\nconnection: close\r\n\r\n" + reply;
    asio::write(socket, asio::buffer(answer));
    return received;
  }

  asio::io_context io_;
  asio::ip::tcp::acceptor acceptor_;
  std::future<std::string> raw_;
};

// A response of `rows` zero vectors of 512 dimensions, indexed in order.
std::string zero_rows(std::size_t rows) {
  std::string zeros = "0.0";
  for (std::size_t i = 1; i < 512; ++i) {
    zeros += ",0.0";
  }
  std::string body = "{\"data\":[";
  for (std::size_t row = 0; row < rows; ++row) {
    body += std::string(row == 0 ? "" : ",") + "{\"embedding\":[" + zeros +
            "],\"index\":" + std::to_string(row) + "}";
  }
  return body + "]}";
}

ModelConfig config_from(std::string_view toml) {
  auto config = ModelConfig::from_toml_str(toml);
  REQUIRE(config.has_value());
  return *std::move(config);
}

auto vars(std::map<std::string, std::string> held) {
  return [held = std::move(held)](std::string_view name) -> std::optional<std::string> {
    const auto found = held.find(std::string{name});
    if (found == held.end()) {
      return std::nullopt;
    }
    return found->second;
  };
}

// The router of `toml` with `held` standing for the environment.
EmbeddingRouter router_of(std::string_view toml, std::map<std::string, std::string> held) {
  auto router = EmbeddingRouter::from_config_with(config_from(toml), vars(std::move(held)));
  REQUIRE(router.has_value());
  return *std::move(router);
}

} // namespace

TEST_CASE("embedding::the default route is native Voyage on both sides") {
  const EnvGuard clean({});
  const EmbeddingRouter router = router_of("", {{"VOYAGE_API_KEY", "k"}});
  CHECK(EmbeddingProbe::read_is_voyage(router));
  CHECK(EmbeddingProbe::write_is_voyage(router));
  CHECK(EmbeddingProbe::read_url(router) == std::nullopt);
}

TEST_CASE("embedding::a Voyage pair is Voyage on both sides") {
  const EnvGuard clean({});
  const EmbeddingRouter router =
      router_of("[tasks.embedding]\nmodel_read = \"voyage-4-lite\"\nmodel_write = \"voyage-4\"\n",
                {{"VOYAGE_API_KEY", "k"}});
  CHECK(EmbeddingProbe::read_is_voyage(router));
  CHECK(EmbeddingProbe::write_is_voyage(router));
}

TEST_CASE("embedding::the openrouter route reads its override URL") {
  const EnvGuard clean({});
  const EmbeddingRouter router =
      router_of("[providers.openrouter]\n"
                "embeddings = \"http://proxy/v1/embeddings\"\n"
                "headers = { \"HTTP-Referer\" = \"https://eros.example\" }\n"
                "[tasks.embedding]\nmodel = \"openai/text-embedding-3-small@openrouter\"\n",
                {{"OPENROUTER_API_KEY", "ok"}});
  CHECK(EmbeddingProbe::read_url(router) == "http://proxy/v1/embeddings");
  CHECK(!EmbeddingProbe::read_is_voyage(router));
  CHECK(!EmbeddingProbe::write_is_voyage(router));
}

TEST_CASE("embedding::the openrouter route without an override uses the built-in URL") {
  const EnvGuard clean({});
  const EmbeddingRouter router =
      router_of("[tasks.embedding]\nmodel = \"openai/text-embedding-3-small@openrouter\"\n",
                {{"OPENROUTER_API_KEY", "ok"}});
  CHECK(EmbeddingProbe::read_url(router) == std::string{OPENROUTER_EMBEDDINGS_URL});
}

TEST_CASE("embedding::a custom route reads the URL its provider declares") {
  const EnvGuard clean({});
  const EmbeddingRouter router =
      router_of("[providers]\nlocal = { embeddings = \"http://e/v1/embeddings\" }\n"
                "[tasks.embedding]\nmodel = \"bge-m3@local\"\n",
                {{"LOCAL_API_KEY", "k"}});
  CHECK(EmbeddingProbe::read_url(router) == "http://e/v1/embeddings");
}

TEST_CASE("embedding::read_write_dispatch_hits_the_right_backend") {
  // read -> voyage-4-lite (query), write -> voyage-4 (document), one fake provider standing in
  // for Voyage.
  const EnvGuard clean({});
  const FakeProvider fake(Value::parse(R"({"rules": []})"));
  const std::string url = fake.base_url() + "/v1/embeddings";
  boost::asio::io_context io;
  const EmbeddingRouter router = EmbeddingProbe::with_voyage(
      eros::llm::voyage::VoyageClient::with_base_url("k", url).with_model("voyage-4-lite"),
      eros::llm::voyage::VoyageClient::with_base_url("k", url).with_model("voyage-4"));

  const auto read = run_embedding(io, router.embed_query("q"));
  const auto write = run_embedding(io, router.embed_document("d"));
  REQUIRE(read.has_value());
  REQUIRE(write.has_value());

  const auto requests = fake.requests();
  REQUIRE(requests.size() == 2);
  CHECK(requests[0].at("body").at("model") == "voyage-4-lite");
  CHECK(requests[0].at("body").at("input_type") == "query");
  CHECK(requests[1].at("body").at("model") == "voyage-4");
  CHECK(requests[1].at("body").at("input_type") == "document");

  const auto batch = run_embedding(io, router.embed_documents({"x", "y"}));
  REQUIRE(batch.has_value());
  CHECK(batch->size() == 2);
  CHECK(fake.requests().at(2).at("body").at("model") == "voyage-4");
  CHECK(fake.requests().at(2).at("body").at("input_type") == "document");
}

TEST_CASE("embedding::a Voyage request is written field by field as upstream's struct is") {
  const EnvGuard clean({});
  OneRequest server(zero_rows(1));
  boost::asio::io_context io;
  const auto client =
      eros::llm::voyage::VoyageClient::with_base_url("k", server.url()).with_model("voyage-4-lite");
  REQUIRE(run_embedding(io, client.embed_query("héllo \"x\"\n")).has_value());
  const std::string raw = server.raw();
  CHECK(raw.starts_with("POST /embed HTTP/1.1\r\n"));
  CHECK(raw.find("authorization: Bearer k\r\n") != std::string::npos);
  CHECK(raw.find("content-type: application/json\r\n") != std::string::npos);
  CHECK(raw.find("authorization:") < raw.find("content-type:"));
  CHECK(raw.ends_with("\r\n\r\n{\"input\":[\"héllo \\\"x\\\"\\n\"],\"model\":\"voyage-4-lite\","
                      "\"input_type\":\"query\",\"output_dimension\":512}"));
}

TEST_CASE("embedding::a Voyage request for a fixed-dimension model has no output_dimension") {
  const EnvGuard clean({});
  OneRequest server(zero_rows(2));
  boost::asio::io_context io;
  const auto client =
      eros::llm::voyage::VoyageClient::with_base_url("k", server.url()).with_model("voyage-3-lite");
  REQUIRE(run_embedding(io, client.embed_documents({"a", "b"})).has_value());
  CHECK(server.raw().ends_with(
      "\r\n\r\n{\"input\":[\"a\",\"b\"],\"model\":\"voyage-3-lite\",\"input_type\":\"document\"}"));
}

TEST_CASE("embedding::an OpenRouter-compatible request is written field by field") {
  const EnvGuard clean({});
  OneRequest server(zero_rows(2));
  boost::asio::io_context io;
  eros::llm::http::HeaderMap headers;
  headers.append("X-Team", "companion");
  const eros::llm::embedding::EmbedHttpClient client{server.url(), "k", headers, "m"};
  REQUIRE(run_embedding(io, client.embed_batch({"a", "b"})).has_value());
  const std::string raw = server.raw();
  CHECK(raw.find("x-team: companion\r\n") < raw.find("authorization: Bearer k\r\n"));
  CHECK(raw.find("authorization:") < raw.find("content-type:"));
  CHECK(raw.ends_with("\r\n\r\n{\"model\":\"m\",\"input\":[\"a\",\"b\"],\"dimensions\":512}"));
}
