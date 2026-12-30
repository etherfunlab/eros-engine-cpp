// SPDX-License-Identifier: MIT
// The fact-group sweeper's batches: what one places, what stops them, and two at once.
#include "config/env.hpp"
#include "pipeline/fact_groups.hpp"
#include "support/fake_provider.hpp"
#include "support/pipeline_test.hpp"
#include "support/repo_test.hpp"

#include "eros/core/json.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace groups = eros::server::pipeline::fact_groups;
using eros::core::Value;
using eros::server::config::Env;
using eros::server::testing::Bench;
using eros::server::testing::script;
using groups::PlaceTally;

constexpr std::string_view kUser = "00000000-0000-0000-0000-0000000000c1";
constexpr std::string_view kOther = "00000000-0000-0000-0000-0000000000c2";

// The fact `n` of `user`, first seen at hour `n`.
std::string fact(std::string_view user, int n) {
  return std::format("INSERT INTO engine.human_facts (id, user_id, content, category, domain, "
                     "evidence_type, temporality, persistence, confidence, first_seen_at, "
                     "last_seen_at) VALUES ('00000000-0000-0000-0000-0000000000f{0}', '{1}', "
                     "'fact {0}', 'other', 'hobby', 'explicit_statement', 'current', 'stable', "
                     "'high', '2026-11-25T0{0}:00:00Z', '2026-11-25T0{0}:00:00Z');",
                     n, user);
}

// The rule that answers one embedding call with a unit vector at each of `degrees`.
Value embeds(const std::vector<double>& degrees, int times = 1) {
  Value rule = Value::parse(R"({"match":{"path":"/v1/embeddings"}})");
  rule["times"] = times;
  Value data = Value::array();
  for (std::size_t i = 0; i < degrees.size(); ++i) {
    std::vector<double> vector(512, 0.0);
    vector[0] = std::cos(degrees[i] * std::numbers::pi / 180.0);
    vector[1] = std::sin(degrees[i] * std::numbers::pi / 180.0);
    Value entry = Value::object();
    entry["index"] = i;
    entry["embedding"] = vector;
    data.push_back(std::move(entry));
  }
  rule["respond"]["body"]["data"] = std::move(data);
  return rule;
}

Env batches_of(std::int64_t batch) {
  Env env;
  env.fact_grouping.batch = batch;
  return env;
}

// For each fact in turn, the first one of its group; `-` for a fact that is not placed.
std::string placed(Bench& bench) {
  return bench.text(
      "SELECT string_agg(CASE WHEN f.embedding IS NULL THEN '-' ELSE (SELECT right(g.id::text, 1) "
      "FROM engine.human_facts g WHERE g.group_id = f.group_id ORDER BY g.first_seen_at LIMIT 1) "
      "END, '' ORDER BY f.first_seen_at) FROM engine.human_facts f");
}

} // namespace

TEST_CASE("fact_groups::a_batch_is_one_call_and_a_paraphrase_joins", "[db]") {
  Bench bench(script({embeds({0.0, 10.0, 60.0, 0.0})}), "",
              fact(kUser, 1) + fact(kUser, 2) + fact(kUser, 3) + fact(kOther, 4));
  const auto tally = bench.run(groups::place_batch(bench.state()));
  REQUIRE(tally.has_value());
  CHECK(*tally == PlaceTally{.read = 4, .joined = 1, .alone = 3});
  // Another user's fact makes a group of its own, however alike.
  CHECK(placed(bench) == "1134");
  const auto requests = bench.provider().requests();
  REQUIRE(requests.size() == 1);
  CHECK(requests[0]["body"]["input"] == Value({"fact 1", "fact 2", "fact 3", "fact 4"}));
  // Nothing is left to ask about.
  CHECK(bench.run(groups::drain(bench.state())) == PlaceTally{});
  CHECK(bench.provider().requests().size() == 1);
}

TEST_CASE("fact_groups::a_failed_call_places_nothing", "[db]") {
  Bench bench(script({Value::parse(
                  R"({"match":{"path":"/v1/embeddings"},"times":9,"respond":{"status":500}})")}),
              "", fact(kUser, 1) + fact(kUser, 2));
  CHECK(bench.run(groups::drain(bench.state())) == PlaceTally{});
  CHECK(placed(bench) == "--");
  CHECK(bench.logged().contains(
      "WARN eros_engine_cpp::pipeline::fact_groups: fact groups: embedding failed: "));
}

TEST_CASE("fact_groups::a_backlog_is_drained_in_one_tick", "[db]") {
  Bench bench(script({embeds({0.0}, 9)}), "", fact(kUser, 1) + fact(kUser, 2) + fact(kUser, 3),
              batches_of(1));
  CHECK(bench.run(groups::drain(bench.state())) == PlaceTally{.read = 3, .joined = 2, .alone = 1});
  CHECK(placed(bench) == "111");
}

// Facts that stay unplaced would be embedded again at once, for nothing.
TEST_CASE("fact_groups::a_drain_stops_when_nothing_is_placed", "[db]") {
  const auto trigger = [](std::string_view body) {
    return std::format("CREATE FUNCTION public.on_place() RETURNS trigger LANGUAGE plpgsql AS $$ "
                       "BEGIN {} END $$; CREATE TRIGGER on_place BEFORE UPDATE ON "
                       "engine.human_facts FOR EACH ROW EXECUTE FUNCTION public.on_place();",
                       body);
  };
  const auto drained = [&](std::string_view body) {
    Bench bench(script({embeds({0.0}, 9)}), "", fact(kUser, 1) + fact(kUser, 2) + trigger(body),
                batches_of(1));
    const PlaceTally total = bench.run(groups::drain(bench.state()));
    CHECK(bench.provider().requests().size() == 1);
    return total;
  };
  CHECK(drained("RAISE EXCEPTION 'read-only';") == PlaceTally{.read = 1, .failed = 1});
  CHECK(drained("RETURN NULL;") == PlaceTally{.read = 1, .skipped = 1});
}

TEST_CASE("fact_groups::a_failed_placement_holds_back_the_users_later_facts", "[db]") {
  Bench bench(script({embeds({0.0, 5.0, 90.0})}), "",
              fact(kUser, 1) + fact(kUser, 2) + fact(kOther, 3) +
                  "CREATE FUNCTION public.refuse() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN IF "
                  "OLD.content = 'fact 1' THEN RAISE EXCEPTION 'refused'; END IF; RETURN NEW; END "
                  "$$; CREATE TRIGGER refuse BEFORE UPDATE ON engine.human_facts FOR EACH ROW "
                  "EXECUTE FUNCTION public.refuse();");
  const auto tally = bench.run(groups::place_batch(bench.state()));
  REQUIRE(tally.has_value());
  CHECK(*tally == PlaceTally{.read = 3, .alone = 1, .failed = 2});
  CHECK(placed(bench) == "--3");
  CHECK(bench.logged().contains("fact groups: placing a fact failed: "));
  CHECK(bench.logged().contains(" fact_id=00000000-0000-0000-0000-0000000000f1\n"));
}

// Two servers read the same facts: each is placed by one of them, and the other leaves it.
TEST_CASE("fact_groups::two_sweepers_place_each_fact_once", "[db]") {
  using namespace boost::asio::experimental::awaitable_operators;
  Bench bench(script({embeds({0.0, 1.0, 50.0, 51.0, 100.0}, 2)}), "",
              fact(kUser, 1) + fact(kUser, 2) + fact(kUser, 3) + fact(kUser, 4) + fact(kUser, 5));
  const auto [one, other] = bench.run(groups::drain(bench.state()) && groups::drain(bench.state()));
  CHECK(one.joined + other.joined == 2);
  CHECK(one.alone + other.alone == 3);
  CHECK(one.failed + other.failed == 0);
  CHECK(placed(bench) == "11335");
}
