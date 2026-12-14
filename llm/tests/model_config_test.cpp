// SPDX-License-Identifier: MIT
#include "eros/llm/model_config.hpp"

#include "model_config_internal.hpp"
#include "toml_bridge.hpp"

#include "eros/core/json.hpp"
#include "eros/llm/http_types.hpp"
#include "eros/llm/provider.hpp"

#include "support/comma_locale.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <variant>
#include <vector>

namespace eros::llm {

namespace {

using core::Json;
using namespace model_config;

// `Json::get<T>()` reads only a default constructible `T`. With libstdc++, clang decides that for a
// variant whose first alternative is a nested struct with default member initialisers while the
// enclosing class is still open, and finds it is not.
static_assert(std::is_default_constructible_v<DisplayOverride>);

ModelConfig loaded(std::string_view text) {
  auto config = ModelConfig::from_toml_str(text);
  REQUIRE(config.has_value());
  return std::move(*config);
}

std::string refusal_text(std::string_view text) {
  const auto config = ModelConfig::from_toml_str(text);
  REQUIRE(!config.has_value());
  return to_string(config.error());
}

const ModelSpec& model_of(const ModelConfig& config, const char* task) {
  return config.tasks.at(task).model;
}

// The value of `optional`, which the test knows to be there.
template <class T> const T& have(const std::optional<T>& optional) {
  if (!optional) {
    throw std::logic_error("the value is missing");
  }
  return *optional;
}

// The count of each outcome of `draws` calls of `select`, and how many were none.
struct Tally {
  std::map<std::string, std::size_t> counts;
  std::size_t none = 0;
};

Tally draw(const ModelSpec& spec, std::size_t draws) {
  Tally tally;
  for (std::size_t i = 0; i < draws; ++i) {
    if (const auto picked = spec.select()) {
      ++tally.counts[*picked];
    } else {
      ++tally.none;
    }
  }
  return tally;
}

// Whether `count` of `draws` is within 5 standard deviations of the `probability`.
bool plausible(std::size_t count, std::size_t draws, double probability) {
  const auto n = static_cast<double>(draws);
  const double deviation = std::sqrt(n * probability * (1.0 - probability));
  return std::abs(static_cast<double>(count) - (n * probability)) <= 5.0 * deviation;
}

} // namespace

TEST_CASE("model_config::pick_weighted_boundaries_and_normalization") {
  const std::vector<std::pair<std::string, double>> raw{{"a", 8.0}, {"b", 2.0}};
  CHECK(detail::pick_weighted(raw, 0.0) == "a");
  CHECK(detail::pick_weighted(raw, 7.999) == "a");
  CHECK(detail::pick_weighted(raw, 8.0) == "b");
  CHECK(detail::pick_weighted(raw, 9.999) == "b");

  const std::vector<std::pair<std::string, double>> norm{{"a", 0.8}, {"b", 0.2}};
  CHECK(detail::pick_weighted(norm, 0.79) == "a");
  CHECK(detail::pick_weighted(norm, 0.80) == "b");
  // A position at or past the sum goes to the last entry.
  CHECK(detail::pick_weighted(norm, 1.0) == "b");
  CHECK(detail::pick_weighted(norm, 5.0) == "b");
}

TEST_CASE("model_config::a weighted table draws each model in proportion to its weight") {
  const ModelConfig config = loaded("[tasks.t]\nmodel = { a = 0.5, b = 0.3, c = 0.2 }\n");
  constexpr std::size_t DRAWS = 20000;
  const Tally tally = draw(model_of(config, "t"), DRAWS);
  CHECK(tally.none == 0);
  REQUIRE(tally.counts.size() == 3);
  CHECK(plausible(tally.counts.at("a"), DRAWS, 0.5));
  CHECK(plausible(tally.counts.at("b"), DRAWS, 0.3));
  CHECK(plausible(tally.counts.at("c"), DRAWS, 0.2));
}

TEST_CASE("model_config::weights are normalised by their sum, not read as probabilities") {
  const ModelConfig config = loaded("[tasks.t]\nmodel = { x = 1, y = 3 }\n");
  constexpr std::size_t DRAWS = 20000;
  const Tally tally = draw(model_of(config, "t"), DRAWS);
  CHECK(plausible(tally.counts.at("x"), DRAWS, 0.25));
  CHECK(plausible(tally.counts.at("y"), DRAWS, 0.75));
}

TEST_CASE("model_config::a weighted table drops the weights that are not positive and finite") {
  const ModelConfig config =
      loaded("[tasks.t]\nmodel = { a = 0, b = -1.0, c = inf, d = nan, e = 1.0, f = 1.0 }\n");
  const auto& weighted = std::get<ModelSpec::Weighted>(model_of(config, "t").value)._0;
  REQUIRE(weighted.size() == 2);
  CHECK(weighted[0].first == "e");
  CHECK(weighted[1].first == "f");
  constexpr std::size_t DRAWS = 20000;
  const Tally tally = draw(model_of(config, "t"), DRAWS);
  CHECK(tally.counts.size() == 2);
  CHECK(plausible(tally.counts.at("e"), DRAWS, 0.5));
}

TEST_CASE("model_config::weighted_drops_non_finite_weights") {
  // `inf` is a valid TOML float and passes `> 0`, but must be dropped: an infinite sum would break
  // the draw. The only entry is dropped, leaving an empty spec that falls through.
  const ModelConfig only = loaded("[tasks.t]\nmodel = { \"a\" = inf }\n");
  for (int i = 0; i < 50; ++i) {
    CHECK(!model_of(only, "t").select().has_value());
  }
  // A finite sibling still wins.
  const ModelConfig sibling = loaded("[tasks.t]\nmodel = { \"a\" = inf, \"b\" = 1.0 }\n");
  for (int i = 0; i < 50; ++i) {
    CHECK(model_of(sibling, "t").select() == "b");
  }
}

TEST_CASE("model_config::weights whose sum overflows cannot be drawn") {
  const ModelConfig config = loaded("[tasks.t]\nmodel = { a = 1e308, b = 1e308 }\n");
  CHECK_THROWS_AS(model_of(config, "t").select(), std::logic_error);
}

TEST_CASE("model_config::round robin walks the models in order and a copy shares the count") {
  const ModelConfig config = loaded("[tasks.t]\nmodel = [\"a\", \"\", \"b\", \"c\"]\n");
  const ModelSpec& spec = model_of(config, "t");
  const ModelSpec copy = spec;
  CHECK(spec.select() == "a");
  CHECK(copy.select() == "b");
  CHECK(spec.select() == "c");
  CHECK(copy.select() == "a");
  const ModelSpec own = detail::with_own_cursor(spec);
  CHECK(own.select() == "a");
  CHECK(spec.select() == "b");
  CHECK(own.select() == "b");
}

TEST_CASE("model_config::round robin counts without losing a step across threads") {
  const ModelConfig config = loaded("[tasks.t]\nmodel = [\"a\", \"b\"]\n");
  const ModelSpec& spec = model_of(config, "t");
  std::atomic<std::size_t> a_count{0};
  std::vector<std::thread> threads;
  threads.reserve(4);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&spec, &a_count] {
      for (int i = 0; i < 1000; ++i) {
        if (spec.select() == "a") {
          a_count.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  CHECK(a_count == 2000);
}

TEST_CASE("model_config::an empty spec selects nothing") {
  const ModelConfig config =
      loaded("[tasks.fixed]\nmodel = \"\"\n[tasks.rr]\nmodel = []\n"
             "[tasks.weighted]\nmodel = {}\n[tasks.absent]\ntemperature = 1\n");
  for (const char* task : {"fixed", "rr", "weighted", "absent"}) {
    CHECK(!model_of(config, task).select().has_value());
  }
  CHECK(!ModelSpec{}.select().has_value());
}

TEST_CASE("model_config::a random display override picks each name in turn") {
  const ModelConfig config =
      loaded("[tasks.t]\nmodel = \"m\"\nmodel_name_display_override = [\"a\", \"b\"]\n");
  const DisplayOverride& spec = have(config.tasks.at("t").model_name_display_override);
  constexpr std::size_t DRAWS = 20000;
  std::map<std::string, std::size_t> counts;
  for (std::size_t i = 0; i < DRAWS; ++i) {
    ++counts[have(spec.display("m"))];
  }
  REQUIRE(counts.size() == 2);
  CHECK(plausible(counts.at("a"), DRAWS, 0.5));
}

TEST_CASE("model_config::providers_string_value_is_rejected") {
  // The 0.9.3 plain-string shape must teach the table form, not leak a generic message.
  const std::string text =
      refusal_text("[providers]\nvenice = \"https://api.venice.ai/api/v1/chat/completions\"\n");
  CHECK(text.find("[providers] values must be tables") != std::string::npos);
  CHECK(text.find("chat = ") != std::string::npos);
  CHECK(text.find("embeddings = ") != std::string::npos);
  CHECK(text.find("headers =") != std::string::npos);
  CHECK(text.find("0.9.3 string form was removed") != std::string::npos);
  CHECK(text.find("expected struct ProviderEntry") == std::string::npos);
  CHECK(text.starts_with("toml parse error: "));
}

TEST_CASE("model_config::provider_body_rule_unknown_key_is_rejected") {
  const std::string text = refusal_text("[providers.venice]\nchat = \"https://v/chat\"\n"
                                        "[[providers.venice.body]]\nparam = { a = 1 }\n");
  CHECK(text.find("`param`") != std::string::npos);
}

TEST_CASE("model_config::an unknown key of a preset or of a providers entry is named") {
  CHECK(refusal_text("[model_presets.p]\nmodel = \"m\"\ntemperature = 0.2\n").find("temperature") !=
        std::string::npos);
  CHECK(refusal_text("[providers]\nv = { chat = \"c\", api_key = \"k\" }\n").find("`api_key`") !=
        std::string::npos);
  CHECK(refusal_text("[tasks.t]\nmodel = \"m\"\ntones = { sleepy = 0.1 }\n").find("`sleepy`") !=
        std::string::npos);
}

TEST_CASE("model_config::check_header_pairs_names_the_scope") {
  const std::map<std::string, std::string> headers{{"Authorization", "x"}};
  const auto result = check_header_pairs("byok.providers.mine.headers", headers);
  REQUIRE(!result.has_value());
  CHECK(result.error().starts_with("byok.providers.mine.headers: `Authorization` is engine-owned"));
}

TEST_CASE("model_config::validate_headers refuses an empty table and engine-owned names") {
  const ModelConfig config = loaded("[providers.a]\nheaders = {}\n[providers.b]\n"
                                    "headers = { \"content-type\" = \"x\" }\n[providers.c]\n"
                                    "chat = \"c\"\n[providers.d]\nheaders = { \"X-A\" = \"1\" }\n");
  const auto empty = detail::validate_headers(config.providers.at("a"), "a");
  REQUIRE(!empty.has_value());
  CHECK(empty.error() == "[providers].a.headers: table is empty");
  const auto owned = detail::validate_headers(config.providers.at("b"), "b");
  REQUIRE(!owned.has_value());
  CHECK(owned.error().starts_with("[providers].b.headers: `content-type` is engine-owned"));
  CHECK(detail::validate_headers(config.providers.at("c"), "c").has_value());
  CHECK(detail::validate_headers(config.providers.at("d"), "d").has_value());
}

TEST_CASE("model_config::the variant shapes of a filter_prompt are checked for blanks") {
  const auto shape = [](std::string_view toml) {
    const ModelConfig config = loaded(toml);
    return detail::check_variant_shape("chat_image_prompt_compose",
                                       have(config.tasks.at("t").filter_prompt));
  };
  const auto prompt = [](std::string_view value) {
    std::string text = "[tasks.t]\nmodel = \"m\"\nfilter_prompt = ";
    text += value;
    text += '\n';
    return text;
  };
  const auto message = [](std::string_view why) {
    std::string text = "[tasks.chat_image_prompt_compose].filter_prompt ";
    text += why;
    text += " — eros-engine refuses to boot.";
    return text;
  };
  CHECK(shape(prompt("\"\"")).has_value());
  CHECK(shape(prompt("\"plain\"")).has_value());
  CHECK(shape(prompt("[\"a\", \"b\"]")).has_value());
  CHECK(shape(prompt("{ a = \"x\" }")).has_value());
  CHECK(shape(prompt("[]")).error() == message("is an empty array"));
  CHECK(shape(prompt("{}")).error() == message("is an empty table"));
  CHECK(shape(prompt("[\"a\", \" \\t\"]")).error() == message("has a blank entry at index 1"));
  CHECK(shape(prompt("[\"\", \"a\"]")).error() == message("has a blank entry at index 0"));
  CHECK(shape(prompt("{ \" \" = \"x\" }")).error() == message("has a blank key"));
  CHECK(shape(prompt("{ a = \"  \" }")).error() == message("has a blank value for key \"a\""));
  CHECK(shape(prompt("{ \" a\" = \"x\" }")).error() ==
        message("has whitespace-padded key \" a\": its trimmed form differs from the raw key, but "
                "`select` matches a client's `image.prompt_variant` exactly — so neither \" a\" "
                "nor its trimmed form could ever select it"));
  // The first of two blank values, in key order.
  CHECK(shape(prompt("{ b = \" \", a = \" \" }")).error() ==
        message("has a blank value for key \"a\""));
}

TEST_CASE("model_config::a variant shape reads as unset where a plain prompt is wanted") {
  const ModelConfig config = loaded("[tasks.a]\nmodel = \"m\"\nfilter_prompt = \"xxx\"\n"
                                    "[tasks.b]\nmodel = \"m\"\nfilter_prompt = [\"x\"]\n"
                                    "[tasks.c]\nmodel = \"m\"\n");
  CHECK(detail::plain_or_empty(&have(config.tasks.at("a").filter_prompt)) == "xxx");
  CHECK(detail::plain_or_empty(&have(config.tasks.at("b").filter_prompt)).empty());
  CHECK(detail::plain_or_empty(nullptr).empty());
}

TEST_CASE("model_config::candidate_ids lists every literal id, empties left out") {
  const ModelConfig config =
      loaded("[model_presets.p]\nmodel = { z = 1, a = 2 }\nfallback = [\"\", \"f\"]\n"
             "[tasks.rr]\nmodel = [\"a\", \"b\"]\n[tasks.fixed]\nmodel = \"x\"\n"
             "[tasks.empty]\nmodel = \"\"\nfallback = \"\"\n"
             "[tasks.single]\nmodel = \"m\"\nfallback = \"s\"\n");
  using Ids = std::vector<std::string_view>;
  CHECK(detail::candidate_ids(config.model_presets.at("p").model) == Ids{"a", "z"});
  CHECK(detail::candidate_ids(have(config.model_presets.at("p").fallback)) == Ids{"f"});
  CHECK(detail::candidate_ids(model_of(config, "rr")) == Ids{"a", "b"});
  CHECK(detail::candidate_ids(model_of(config, "fixed")) == Ids{"x"});
  CHECK(detail::candidate_ids(model_of(config, "empty")).empty());
  CHECK(detail::candidate_ids(have(config.tasks.at("empty").fallback)).empty());
  CHECK(detail::candidate_ids(have(config.tasks.at("single").fallback)) == Ids{"s"});
  const ModelSpec unset = detail::default_model_spec();
  CHECK(detail::candidate_ids(unset).empty());
}

TEST_CASE("model_config::from_toml_str refuses a document or a shape toml refuses") {
  const auto syntax = ModelConfig::from_toml_str("[tasks.t\n");
  REQUIRE(!syntax.has_value());
  CHECK(std::holds_alternative<LlmError::TomlDecode>(syntax.error().value));
  const auto shape = ModelConfig::from_toml_str("[tasks.t]\nmax_tokens = -1\n");
  REQUIRE(!shape.has_value());
  CHECK(std::holds_alternative<LlmError::TomlDecode>(shape.error().value));
  const auto preset = ModelConfig::from_toml_str("[tasks.t]\nmodel_preset = \"nope\"\n");
  REQUIRE(!preset.has_value());
  const auto* config_error = std::get_if<LlmError::Config>(&preset.error().value);
  REQUIRE(config_error != nullptr);
  CHECK(config_error->_0 ==
        "[tasks.t]: model_preset `nope` is not defined in [model_presets] (defined: [])");
}

TEST_CASE("model_config::resolve walks one round-robin cursor across threads") {
  const ModelConfig config = loaded("[tasks.t]\nmodel = [\"a\", \"b\"]\n");
  std::atomic<std::size_t> a_count{0};
  std::vector<std::thread> threads;
  threads.reserve(4);
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&config, &a_count] {
      for (int i = 0; i < 1000; ++i) {
        if (config.resolve("t", std::nullopt).model == "a") {
          a_count.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  CHECK(a_count == 2000);
}

TEST_CASE("model_config::resolve_config_source reads two optional texts") {
  const ConfigSource file{ConfigSource::File{"examples/model_config.toml"}};
  CHECK(resolve_config_source(std::nullopt, std::nullopt).value() == file);
  CHECK(resolve_config_source("", "").value() == file);
  CHECK(resolve_config_source("a.toml", std::nullopt).value() ==
        ConfigSource{ConfigSource::File{"a.toml"}});
  CHECK(resolve_config_source("", "d").value() == ConfigSource{ConfigSource::Dir{"d"}});
  CHECK(resolve_config_source("a.toml", "").value() != resolve_config_source("", "d").value());
  const auto both = resolve_config_source("a.toml", "d");
  REQUIRE(!both.has_value());
  CHECK(
      to_string(both.error()) ==
      "config error: MODEL_CONFIG_PATH and MODEL_CONFIG_DIR are mutually exclusive; set only one");
}

namespace {

// Sets an environment variable for the length of a scope.
class EnvVar {
public:
  EnvVar(const char* name, const char* value) : name_(name) {
    if (const char* old = std::getenv(name); old != nullptr) {
      old_ = old;
    }
    setenv(name, value, 1);
  }
  ~EnvVar() {
    if (old_) {
      setenv(name_, old_->c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }
  EnvVar(const EnvVar&) = delete;
  EnvVar& operator=(const EnvVar&) = delete;
  EnvVar(EnvVar&&) = delete;
  EnvVar& operator=(EnvVar&&) = delete;

private:
  const char* name_;
  std::optional<std::string> old_;
};

// Runs in a fresh empty working directory, which it removes and leaves again.
class ScratchDirectory {
public:
  ScratchDirectory() : old_(std::filesystem::current_path()) {
    path_ = std::filesystem::temp_directory_path() /
            ("eros-llm-test-" + std::to_string(::getpid()) + "-" + std::to_string(++counter_));
    std::filesystem::create_directories(path_);
    std::filesystem::current_path(path_);
  }
  ~ScratchDirectory() {
    std::error_code ignored;
    std::filesystem::current_path(old_, ignored);
    std::filesystem::remove_all(path_, ignored);
  }
  ScratchDirectory(const ScratchDirectory&) = delete;
  ScratchDirectory& operator=(const ScratchDirectory&) = delete;
  ScratchDirectory(ScratchDirectory&&) = delete;
  ScratchDirectory& operator=(ScratchDirectory&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
  static inline int counter_ = 0;
  std::filesystem::path old_;
  std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path, std::string_view text) {
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path());
  }
  std::ofstream out{path, std::ios::binary};
  out << text;
  REQUIRE(out.good());
}

} // namespace

TEST_CASE(
    "model_config::load reads the two variables, a value that is not UTF-8 counting as unset") {
  const ScratchDirectory scratch;
  write_file("examples/model_config.toml", "[tasks.a]\nmodel = \"from/default\"\n");
  write_file("one.toml", "[tasks.a]\nmodel = \"from/path\"\n");
  write_file("conf.d/a.toml", "[tasks.a]\nmodel = \"from/dir\"\n");
  const auto model_of_a = [] {
    const auto config = ModelConfig::load();
    REQUIRE(config.has_value());
    return (*config)->tasks.at("a").model.select();
  };
  {
    const EnvVar path{"MODEL_CONFIG_PATH", ""};
    const EnvVar dir{"MODEL_CONFIG_DIR", ""};
    CHECK(model_of_a() == "from/default");
  }
  {
    const EnvVar path{"MODEL_CONFIG_PATH", "one.toml"};
    const EnvVar dir{"MODEL_CONFIG_DIR", ""};
    CHECK(model_of_a() == "from/path");
  }
  {
    const EnvVar path{"MODEL_CONFIG_PATH", ""};
    const EnvVar dir{"MODEL_CONFIG_DIR", "conf.d"};
    CHECK(model_of_a() == "from/dir");
  }
  {
    const EnvVar path{"MODEL_CONFIG_PATH", "\xff.toml"};
    const EnvVar dir{"MODEL_CONFIG_DIR", "conf.d"};
    CHECK(model_of_a() == "from/dir");
  }
  {
    const EnvVar path{"MODEL_CONFIG_PATH", "one.toml"};
    const EnvVar dir{"MODEL_CONFIG_DIR", "\xff"};
    CHECK(model_of_a() == "from/path");
  }
}

TEST_CASE(
    "model_config::from_toml_dir reads its merge as a toml table, from_toml_str as a document") {
  const std::string extra = "[tasks.t]\nmodel = \"m\"\ntones = [0.1, 0.2, 0.3, 0.4, 0.5, 0.6]\n";
  CHECK(ModelConfig::from_toml_str(extra).has_value());
  {
    const ScratchDirectory scratch;
    write_file("a.toml", extra);
    const auto merged = ModelConfig::from_toml_dir(".");
    REQUIRE(!merged.has_value());
    CHECK(to_string(merged.error())
              .starts_with("config error: model_config deserialize failed after "
                           "merge: "));
    // The scope that made the merge read as a table is over.
    CHECK(ModelConfig::from_toml_str(extra).has_value());
    CHECK(!detail::TableReading::active());
  }
  {
    const ScratchDirectory scratch;
    write_file("a.toml", "[tasks.t]\nmodel = 1979-05-27\nfilter_prompt = 07:32:00\n");
    const auto merged = ModelConfig::from_toml_dir(".");
    REQUIRE(merged.has_value());
    CHECK(std::get<ModelSpec::Fixed>(merged->tasks.at("t").model.value)._0 == "1979-05-27");
    CHECK(!ModelConfig::from_toml_str("[tasks.t]\nmodel = 1979-05-27\n").has_value());
  }
}

TEST_CASE("model_config::a shape or value error reads without the JSON library's tag") {
  const std::string shape = "[tasks.t]\nmodel = \"m\"\ntemperature = \"0.7\"\n";
  const std::string value = "[tasks.t]\nmodel = \"m\"\ninput_filter = 1.5\n";
  for (const auto& text : {shape, value}) {
    const std::string from_str = refusal_text(text);
    CHECK(from_str.starts_with("toml parse error: "));
    CHECK(!from_str.contains("[json.exception"));

    const ScratchDirectory scratch;
    write_file("a.toml", text);
    const auto merged = ModelConfig::from_toml_dir(".");
    REQUIRE(!merged.has_value());
    const std::string from_dir = to_string(merged.error());
    CHECK(from_dir.starts_with("config error: model_config deserialize failed after merge: "));
    CHECK(!from_dir.contains("[json.exception"));
  }
  CHECK(refusal_text(value) ==
        "toml parse error: input_filter probability must be between 0.0 and 1.0, got 1.5\n");
}

TEST_CASE("model_config::example_config_dir_matches_the_single_file_example") {
  const std::filesystem::path examples = std::filesystem::path{EROS_REPO_ROOT} / "carried/examples";
  const std::filesystem::path dir = examples / "model_config.d";
  REQUIRE(ModelConfig::from_toml_dir(dir).has_value());

  const auto parse = [](const std::filesystem::path& path) {
    std::ifstream in{path, std::ios::binary};
    const std::string text{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    const auto document = detail::parse_toml(text);
    REQUIRE(document.has_value());
    return core::Value(*document);
  };
  const core::Value single = parse(examples / "model_config.toml");
  core::Value merged = core::Value::object();
  for (const auto& entry : std::filesystem::directory_iterator{dir}) {
    if (entry.path().extension() != ".toml") {
      continue;
    }
    const core::Value parsed = parse(entry.path());
    for (const auto& [key, value] : parsed.items()) {
      if (key == "tasks" && value.is_object()) {
        for (const auto& [name, task] : value.items()) {
          merged["tasks"][name] = task;
        }
      } else {
        merged[key] = value;
      }
    }
  }

  const auto keys_of = [](const core::Value& table) {
    std::set<std::string> keys;
    for (const auto& entry : table.items()) {
      keys.insert(entry.key());
    }
    return keys;
  };
  CHECK(keys_of(merged) == keys_of(single));
  CHECK(keys_of(merged.at("tasks")) == keys_of(single.at("tasks")));
  for (const auto& [name, task] : single.at("tasks").items()) {
    INFO("[tasks." << name << "] drifted");
    CHECK(merged.at("tasks").at(name) == task);
  }
  for (const std::string& key : keys_of(single)) {
    if (key != "tasks") {
      INFO("[" << key << "] drifted");
      CHECK(merged.at(key) == single.at(key));
    }
  }
}

TEST_CASE("model_config::a duration of seconds saturates where nanoseconds run out") {
  using std::chrono::nanoseconds;
  using std::chrono::seconds;
  CHECK(detail::duration_from_secs(0) == nanoseconds{0});
  CHECK(detail::duration_from_secs(15) == seconds{15});
  CHECK(detail::duration_from_secs(9'223'372'036) == seconds{9'223'372'036});
  CHECK(detail::duration_from_secs(9'223'372'037) == nanoseconds::max());
  CHECK(detail::duration_from_secs(std::numeric_limits<std::uint64_t>::max()) ==
        nanoseconds::max());
}

TEST_CASE("model_config::body_rule_task_warning_semantics") {
  CHECK_FALSE(detail::body_rule_task_warning("chat_companion"));
  // `chat_vision` posts a body of its own yet runs through the body-rule merge, so naming it is
  // legitimate and must not warn, although it is absent from `KNOWN_CHAT_TASKS`.
  CHECK_FALSE(detail::body_rule_task_warning("chat_vision"));
  CHECK(detail::body_rule_task_warning("embedding") == detail::BodyTaskWarning::Unsupported);
  CHECK(detail::body_rule_task_warning("chat_companon") == detail::BodyTaskWarning::Unknown);
  // Every name the engine lists is fine.
  for (const std::string_view task : KNOWN_CHAT_TASKS) {
    CHECK_FALSE(detail::body_rule_task_warning(task));
  }
}

TEST_CASE("model_config::the retired task table names the memory_extraction block") {
  REQUIRE(detail::RETIRED_TASKS.size() == 1);
  CHECK(detail::RETIRED_TASKS[0].first == "memory_extraction");
  CHECK(
      detail::RETIRED_TASKS[0].second ==
      "[tasks.memory_extraction] is retired and ignored; configure [tasks.dreaming_scan] instead");
  // A retired block is no known task, so a body rule naming it earns the typo warning.
  CHECK(std::ranges::find(KNOWN_CHAT_TASKS, "memory_extraction") == KNOWN_CHAT_TASKS.end());
}

TEST_CASE("model_config::resolve_extract reads the block named, whatever its name") {
  const auto config =
      ModelConfig::from_toml_str("[tasks.any_task]\nmodel = \"m\"\nfilter_prompt = \"p\"\n");
  REQUIRE(config);
  const auto summary = [&config](std::string_view task) {
    return detail::resolve_extract(*config, task).transform([](const ResolvedExtract& resolved) {
      return resolved.model + " " + resolved.extract_prompt;
    });
  };
  CHECK(summary("any_task") == "m p");
  CHECK(summary("another_task") == std::nullopt);
}

TEST_CASE("model_config::voyage_generation_parses_main_line") {
  CHECK(detail::voyage_model_generation("voyage-4") == 4.0);
  CHECK(detail::voyage_model_generation("voyage-4-lite") == 4.0);
  CHECK(detail::voyage_model_generation("voyage-4.5-large") == 4.5);
  CHECK(detail::voyage_model_generation("voyage-10") == 10.0);
  CHECK(detail::voyage_model_generation("voyage-3.5-lite") == 3.5);
}

TEST_CASE("model_config::voyage_generation_rejects_unparseable") {
  CHECK(detail::voyage_model_generation("voyage-code-3") == std::nullopt);
  CHECK(detail::voyage_model_generation("voyage-") == std::nullopt);
  CHECK(detail::voyage_model_generation("bge-m3") == std::nullopt);
  // Not a single number.
  CHECK(detail::voyage_model_generation("voyage-4.5.1") == std::nullopt);
}

TEST_CASE("model_config::voyage_generation_rejects_f64_leniency") {
  // `f64::from_str` takes far more than a version number, so the segment must be digits and dots
  // before it is read: none of these reaches the parser.
  CHECK(detail::voyage_model_generation("voyage-inf") == std::nullopt);
  CHECK(detail::voyage_model_generation("voyage-nan") == std::nullopt);
  // `4e2` is 400.0, far past the generation gate, but `e` is no version character.
  CHECK(detail::voyage_model_generation("voyage-4e2") == std::nullopt);
}

TEST_CASE("model_config::voyage_generation reads a segment as f64::from_str reads it") {
  CHECK(detail::voyage_model_generation("voyage-4.") == 4.0);
  CHECK(detail::voyage_model_generation("voyage-.5") == 0.5);
  CHECK(detail::voyage_model_generation("voyage-04") == 4.0);
  CHECK(detail::voyage_model_generation("voyage-4-3") == 4.0);
  // The nearest `double`, as `f64::from_str` rounds.
  CHECK(detail::voyage_model_generation("voyage-3.99999999999999999999") == 4.0);
  CHECK(detail::voyage_model_generation("voyage-4." + std::string(400, '0') + "1") == 4.0);
  // Dots alone, a sign, an empty segment, a hexadecimal or a non-ASCII digit are no number.
  const std::array<std::string_view, 9> not_numbers = {
      "voyage-.",  "voyage-..",  "voyage--4", "voyage-+4", "voyage-0x4",
      "voyage-١٠", "voyage-4_0", "voyage-4 ", "Voyage-4",
  };
  for (const std::string_view id : not_numbers) {
    INFO(id);
    CHECK(detail::voyage_model_generation(id) == std::nullopt);
  }
  // Past the range of a `double` the number is infinite, which is refused as not finite.
  CHECK(detail::voyage_model_generation("voyage-" + std::string(400, '9')) == std::nullopt);
  // Past the other end of the range it is 0, which `strtod` also reports as `ERANGE`.
  CHECK(detail::voyage_model_generation("voyage-0." + std::string(400, '0') + "1") == 0.0);
}

TEST_CASE("model_config::retired_task_notices names each retired block that is present") {
  const ModelConfig present =
      loaded("[tasks.memory_extraction]\nmodel = \"mem/m\"\nfilter_prompt = \"old prompt\"\n");
  CHECK(detail::retired_task_notices(present) ==
        std::vector<std::string_view>{"[tasks.memory_extraction] is retired and ignored; "
                                      "configure [tasks.dreaming_scan] instead"});
  CHECK(detail::retired_task_notices(loaded("[tasks.dreaming_scan]\nmodel = \"m\"\n")).empty());
}

TEST_CASE("model_config::env_var reads the process environment as std::env::var does") {
  constexpr const char* NAME = "EROS_LLM_TEST_ENV_VAR";
  REQUIRE(setenv(NAME, "plain", 1) == 0);
  CHECK(detail::env_var(NAME) == "plain");
  REQUIRE(setenv(NAME, "", 1) == 0);
  CHECK(detail::env_var(NAME) == "");
  // A value that is not UTF-8 is as good as unset.
  REQUIRE(setenv(NAME, "caf\xE9", 1) == 0);
  CHECK(detail::env_var(NAME) == std::nullopt);
  REQUIRE(unsetenv(NAME) == 0);
  CHECK(detail::env_var(NAME) == std::nullopt);
}

TEST_CASE("model_config::validate_providers_with reads its keys through the function it is given") {
  const ModelConfig config = loaded("[providers]\nvenice = { chat = \"https://x/v1\" }\n"
                                    "[tasks.chat_companion]\nmodel = \"m@venice\"\n");
  const auto verdict = [&config](std::initializer_list<std::string_view> keys) {
    const detail::EnvFn env = [keys](std::string_view name) -> std::optional<std::string> {
      return std::ranges::find(keys, name) != keys.end() ? std::optional<std::string>{"k"}
                                                         : std::nullopt;
    };
    const auto result = detail::validate_providers_with(config, env, nullptr);
    return result ? std::string{"ok"} : result.error();
  };
  CHECK(verdict({}) ==
        "[tasks.chat_companion].model: `m@venice` routes to provider `venice` but $VENICE_API_KEY "
        "is unset or empty — eros-engine refuses to boot rather than fail at request time");
  CHECK(verdict({"VENICE_API_KEY"}) ==
        "VOYAGE_API_KEY is unset or empty but the embedding config resolves to the built-in "
        "Voyage client — eros-engine refuses to boot rather than silently disable embeddings");
  CHECK(verdict({"VENICE_API_KEY", "VOYAGE_API_KEY"}) == "ok");
}

TEST_CASE("model_config::validate_providers_with logs the warnings it meets, in order") {
  const ModelConfig config =
      loaded("[tasks.memory_extraction]\nmodel = \"m\"\n"
             "[providers.venice]\nchat = \"https://x/c\"\n"
             "[[providers.venice.body]]\ntasks = [\"embedding\", \"chat_companion\", \"typo\"]\n"
             "params = { a = 1 }\n");
  std::vector<detail::ProviderWarning> warnings;
  const auto env = [](std::string_view) { return std::optional<std::string>{"k"}; };
  CHECK(detail::validate_providers_with(config, env, &warnings).has_value());
  CHECK(warnings ==
        std::vector<detail::ProviderWarning>{
            {.message = "[providers] body rule names a task this mechanism does not cover — it "
                        "will never apply",
             .provider = "venice",
             .task = "embedding"},
            {.message = "[providers] body rule names an unknown task — matching is exact, check "
                        "for a typo",
             .provider = "venice",
             .task = "typo"},
            {.message = "[tasks.memory_extraction] is retired and ignored; configure "
                        "[tasks.dreaming_scan] instead",
             .provider = std::nullopt,
             .task = std::nullopt},
        });
}

TEST_CASE("model_config::build_providers_with maps the entries that declare a chat URL") {
  const ModelConfig config =
      loaded("[providers.venice]\nchat = \"https://x/c\"\nheaders = { \"X-Team\" = \"a\" }\n"
             "[[providers.venice.body]]\nparams = { a = 1 }\n"
             "[providers.local]\nembeddings = \"http://e/v1/embeddings\"\n"
             "[providers.other]\nchat = \"https://y/c\"\n");
  const auto env = [](std::string_view name) {
    return name == "VENICE_API_KEY" ? std::optional<std::string>{"sk-v"} : std::nullopt;
  };
  const auto endpoints = detail::build_providers_with(config, env);
  REQUIRE(endpoints.size() == 2);
  http::HeaderMap headers;
  headers.insert("X-Team", "a");
  CHECK(endpoints.at("venice") ==
        provider::ProviderEndpoint{
            .base_url = "https://x/c",
            .api_key = "sk-v",
            .headers = headers,
            .body_rules = {BodyRule{.tasks = std::nullopt, .params = {{"a", 1}}}},
        });
  // A key that is not set is an empty key; no headers and no rules are empty ones.
  CHECK(endpoints.at("other") ==
        provider::ProviderEndpoint{
            .base_url = "https://y/c", .api_key = "", .headers = {}, .body_rules = {}});
}

TEST_CASE("model_config::validate_providers and build_providers read the process environment") {
  const ModelConfig config = loaded("[providers]\nvenice = { chat = \"https://x/c\" }\n"
                                    "[tasks.chat_companion]\nmodel = \"m@venice\"\n");
  const EnvVar voyage{"VOYAGE_API_KEY", "k"};
  {
    const EnvVar venice{"VENICE_API_KEY", "sk-v"};
    CHECK(config.validate_providers().has_value());
    CHECK(config.build_providers().at("venice").api_key == "sk-v");
  }
  const EnvVar venice{"VENICE_API_KEY", ""};
  CHECK(!config.validate_providers().has_value());
  CHECK(config.build_providers().at("venice").api_key.empty());
}

TEST_CASE("model_config::compile_output_regex names the rule and the pattern it refuses") {
  const ModelConfig config = loaded("[tasks.chat_companion]\nmodel = \"m\"\n"
                                    "output_regex = [ { models = [\"x\"], pattern = \"a\" },"
                                    " { models = [\"x\"], pattern = '\\bfoo' } ]\n");
  const auto compiled = config.compile_output_regex();
  REQUIRE(!compiled.has_value());
  // A pattern outside the regular-expression subset is refused, as one the crate does not parse.
  CHECK(compiled.error().starts_with("[tasks.chat_companion].output_regex[1]: invalid pattern "
                                     "\"\\\\bfoo\": pattern uses "));
  CHECK(compiled.error().ends_with("outside the supported regular-expression subset"));
}

TEST_CASE("model_config::voyage_model_generation reads the same in a comma-decimal locale") {
  const testing::CommaLocale comma;
  if (!comma.active()) {
    SKIP("no comma-decimal locale is installed");
  }
  CHECK(detail::voyage_model_generation("voyage-4.5") == 4.5);
  CHECK(detail::voyage_model_generation("voyage-4,5") == std::nullopt);
}

} // namespace eros::llm
