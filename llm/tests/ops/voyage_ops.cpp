// SPDX-License-Identifier: MIT
// `voyage.*`: the Voyage client and `format_vector`. The shapes are described in
// `tools/llm-golden/src/ops/voyage.rs`.

#include "eros/llm/voyage.hpp"

#include "support/embedding_case.hpp"
#include "support/golden_runner.hpp"

#include <boost/asio/io_context.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace eros::llm::testing {

namespace {

using core::Value;

// An element of a list of floats: a number, or `{"bits": u32}`.
float float_of(const Value& x) {
  if (x.is_object()) {
    return std::bit_cast<float>(x.at("bits").get<std::uint32_t>());
  }
  return static_cast<float>(x.get<double>());
}

std::vector<float> floats_of(const Value& input) {
  std::vector<float> floats;
  for (const Value& x : input) {
    floats.push_back(float_of(x));
  }
  return floats;
}

enum class Call : std::uint8_t { Query, Document, Documents };

OpResult embed(const Value& input, Call call) {
  boost::asio::io_context io;
  std::string api_key = input.at("api_key").get<std::string>();
  const bool aimed = input.contains("base_url") && !input.at("base_url").is_null();
  voyage::VoyageClient client =
      aimed ? voyage::VoyageClient::with_base_url(std::move(api_key),
                                                  input.at("base_url").get<std::string>())
            : voyage::VoyageClient(std::move(api_key));
  if (input.contains("model")) {
    client = std::move(client).with_model(input.at("model").get<std::string>());
  }
  switch (call) {
  case Call::Query:
    return embedding_outcome(
        run_embedding(io, client.embed_query(input.at("text").get<std::string>())));
  case Call::Document:
    return embedding_outcome(
        run_embedding(io, client.embed_document(input.at("text").get<std::string>())));
  case Call::Documents:
    return embedding_outcome(run_embedding(io, client.embed_documents(texts_of(input))));
  }
  throw std::invalid_argument("no such call");
}

OpTable voyage_ops() {
  OpTable ops;
  ops["voyage.constants"] = [](const Value&, CaseContext&) {
    return ok(Value::object({{"EMBEDDING_DIM", voyage::EMBEDDING_DIM}}));
  };
  ops["voyage.format_vector"] = [](const Value& input, CaseContext&) {
    return ok(voyage::format_vector(floats_of(input)));
  };
  ops["voyage.format_vector_each"] = [](const Value& input, CaseContext&) {
    Value each = Value::array();
    for (const float x : floats_of(input)) {
      const std::string text = voyage::format_vector(std::span<const float>(&x, 1));
      each.push_back(text.substr(1, text.size() - 2));
    }
    return ok(std::move(each));
  };
  ops["voyage.VoyageClient::embed_query"] = [](const Value& input, CaseContext&) {
    return embed(input, Call::Query);
  };
  ops["voyage.VoyageClient::embed_document"] = [](const Value& input, CaseContext&) {
    return embed(input, Call::Document);
  };
  ops["voyage.VoyageClient::embed_documents"] = [](const Value& input, CaseContext&) {
    return embed(input, Call::Documents);
  };
  return ops;
}

} // namespace

TEST_CASE("golden::voyage") { run_area("voyage", voyage_ops()); }

} // namespace eros::llm::testing
