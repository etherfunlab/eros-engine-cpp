// SPDX-License-Identifier: MIT
#include "cli.hpp"

#include "anyhow.hpp"
#include "app_state.hpp"
#include "auth/jwt.hpp"
#include "backfill.hpp"
#include "config/env.hpp"
#include "http/router.hpp"
#include "http/server.hpp"
#include "log.hpp"
#include "openapi.hpp"
#include "personas.hpp"
#include "pipeline/dreaming.hpp"
#include "pipeline/fact_groups.hpp"
#include "pipeline/profile_rebuild.hpp"
#include "pipeline/snapshot.hpp"
#include "routes/router.hpp"
#include "task.hpp"

#include "eros/core/text.hpp"
#include "eros/llm/embedding.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/server/build_info.hpp"
#include "eros/store/error.hpp"
#include "eros/store/migrate.hpp"
#include "eros/store/options.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/persona.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/this_coro.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server {

namespace {

namespace asio = boost::asio;

constexpr std::string_view kUsage =
    "usage: eros-engine-cpp [serve|migrate|seed-personas <dir>|print-openapi|backfill-dreaming "
    "[--dry-run] [--min-rows N] [--limit N] [--instance UUID]|--version]\n";

// Where `seed-personas` reads when no directory is given.
constexpr std::string_view kDefaultPersonaDirectory = "/etc/eros-engine/personas";

// Upstream's exit status for a command line it cannot run.
constexpr int kUsageError = 2;

// What Rust's `main` exits with when it returns `Err`.
constexpr int kFailed = 1;

using log::kTarget;

// An operating-system error as Rust's `io::Error` writes it: `<message> (os error <code>)`.
std::string os_error_text(int code) {
  return std::format("{} (os error {})", std::generic_category().message(code), code);
}

// `std::fs::read_to_string`: the whole file, or the text of its I/O error. A file that is not UTF-8
// is Rust's `InvalidData` error.
std::expected<std::string, std::string> read_to_string(const std::filesystem::path& path) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    return std::unexpected{os_error_text(errno)};
  }
  std::string text;
  std::array<char, 8192> buffer{};
  for (;;) {
    const ssize_t count = ::read(fd, buffer.data(), buffer.size());
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      const int code = errno;
      ::close(fd);
      return std::unexpected{os_error_text(code)};
    }
    if (count == 0) {
      break;
    }
    text.append(buffer.data(), static_cast<std::size_t>(count));
  }
  ::close(fd);
  if (!core::is_valid_utf8(text)) {
    return std::unexpected{std::string{"stream did not contain valid UTF-8"}};
  }
  return text;
}

// A subcommand's work once it has the database's connection options.
using DatabaseWork =
    std::function<asio::awaitable<std::optional<AnyhowError>>(store::ConnectOptions)>;

// `pool::build(&database_url).context("failed to connect to DATABASE_URL")`.
asio::awaitable<std::expected<store::Pool, AnyhowError>> connect(store::ConnectOptions options) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  auto pool = co_await store::build(executor, std::move(options));
  if (!pool) {
    co_return std::unexpected(AnyhowError{
        .context = "failed to connect to DATABASE_URL",
        .causes = store::error_chain(pool.error()),
    });
  }
  co_return std::move(*pool);
}

// Upstream's `run_migrations` after it has the database URL.
asio::awaitable<std::optional<AnyhowError>> run_migrations(store::ConnectOptions options) {
  auto pool = co_await connect(std::move(options));
  if (!pool) {
    co_return std::move(pool.error());
  }
  log::info(kTarget, "running migrations…");
  auto migrated = co_await store::migrate(
      *pool, [](std::string_view target, std::string_view message) { log::info(target, message); });
  if (!migrated) {
    co_return AnyhowError{
        .context = "migrate failed",
        .causes = store::error_chain(migrated.error()),
    };
  }
  log::info(kTarget, "migrations applied");
  co_return std::nullopt;
}

// Upstream's `run_seed_personas` after it has the database URL: every `*.toml` file of `directory`
// upserted as a genome by its name.
asio::awaitable<std::optional<AnyhowError>> seed_personas(std::string directory,
                                                          store::ConnectOptions options) {
  auto pool = co_await connect(std::move(options));
  if (!pool) {
    co_return std::move(pool.error());
  }
  std::error_code error;
  std::filesystem::directory_iterator entry(directory, error);
  if (error) {
    co_return AnyhowError{
        .context = std::format("read_dir({}) failed", directory),
        .causes = {os_error_text(error.value())},
    };
  }
  std::uint32_t inserted = 0;
  std::uint32_t skipped = 0;
  // An entry that cannot be read ends the iteration with `error` set: upstream's `entry?`.
  for (; entry != std::filesystem::directory_iterator{}; entry.increment(error)) {
    const std::filesystem::path path = entry->path();
    if (path.extension() != ".toml") {
      continue;
    }
    const std::string shown = config::os_str_debug(path.native());
    auto text = read_to_string(path);
    if (!text) {
      co_return AnyhowError{.context = "read " + shown, .causes = {std::move(text.error())}};
    }
    auto genome = personas::parse_persona(*text);
    if (!genome) {
      co_return AnyhowError{.context = "parse " + shown, .causes = {std::move(genome.error())}};
    }
    // Upstream runs each statement on the pool; one connection per file is the same work.
    auto connection = co_await pool->acquire();
    if (!connection) {
      co_return AnyhowError{
          .context = "upsert " + genome->name,
          .causes = store::error_chain(connection.error()),
      };
    }
    auto upserted = co_await store::repo::persona::upsert_genome(**connection, *genome);
    if (!upserted) {
      co_return AnyhowError{
          .context = "upsert " + genome->name,
          .causes = store::error_chain(upserted.error()),
      };
    }
    const std::string id = upserted->id.to_string();
    if (upserted->created) {
      log::info(kTarget, std::format("persona inserted name={} id={}", genome->name, id));
      ++inserted;
    } else {
      log::info(kTarget, std::format("persona refreshed name={} id={}", genome->name, id));
      ++skipped;
    }
  }
  if (error) {
    co_return AnyhowError{.context = os_error_text(error.value()), .causes = {}};
  }
  log::info(kTarget,
            std::format("seed-personas complete inserted={} skipped={}", inserted, skipped));
  co_return std::nullopt;
}

// Upstream installs no signal handler, so SIGINT and SIGTERM end it by their default action. The
// files `parse_url` wrote for PEM text would outlive it; remove them, then die the same way.
void die_by(int number) {
  store::remove_pem_files();
  std::signal(number, SIG_DFL);
  std::raise(number);
}

// Whether the process started with `number` ignored, as a script's background job does; upstream
// goes on then, and so must this.
bool is_ignored(int number) {
  struct sigaction current{};
  return sigaction(number, nullptr, &current) == 0 && current.sa_handler == SIG_IGN;
}

// Watches SIGINT and SIGTERM until the context stops: either ends the process by its default
// action once the PEM files are gone. A signal the process started with ignored stays ignored.
void watch_signals(asio::signal_set& signals) {
  // As PID 1 upstream never dies of these (the kernel drops them), and the container tidies up.
  const bool pid_one = getpid() == 1;
  for (const int number : {SIGINT, SIGTERM}) {
    if (!pid_one && !is_ignored(number)) {
      signals.add(number);
    }
  }
  signals.async_wait([](const boost::system::error_code& ec, int number) {
    if (!ec) {
      die_by(number);
    }
  });
}

// Runs the handler of a signal `signals` has already caught, which ends the process by it. The
// command may return before the context has run, or after it has stopped with the handler still
// queued; the signal would be lost otherwise, where upstream dies by it.
void handle_caught_signal(asio::io_context& io) {
  io.restart();
  io.poll();
}

// A subcommand that reads `DATABASE_URL` and then works on the database: `work` runs once the URL
// has given its connection options.
int database_command(std::ostream& err, const store::EnvLookup& env, const DatabaseWork& work) {
  const auto database_url = config::required(env, "DATABASE_URL");
  if (!database_url) {
    err << render(database_url.error());
    return kFailed;
  }

  asio::io_context io;
  // Watched before anything is written that must not outlive the process, and until the work is
  // done: a pending wait keeps the context running.
  asio::signal_set signals(io);
  watch_signals(signals);

  auto options = store::parse_url(*database_url, env);
  if (!options) {
    handle_caught_signal(io);
    err << render({
        .context = "failed to connect to DATABASE_URL",
        .causes = store::error_chain(options.error()),
    });
    return kFailed;
  }

  // Done once the work has finished and its pool is gone. What the pool still has running, such as
  // the ping that takes the last connection back, is dropped with the context, as upstream's
  // runtime drops its tasks when `main` returns. The signal wait stays: a signal caught until the
  // command returns is still handled.
  std::optional<AnyhowError> failure;
  std::exception_ptr thrown;
  asio::co_spawn(io, work(std::move(*options)),
                 [&](const std::exception_ptr& error, std::optional<AnyhowError> result) {
                   thrown = error;
                   failure = std::move(result);
                   io.stop();
                 });
  io.run();
  handle_caught_signal(io);
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  if (failure) {
    err << render(*failure);
    return kFailed;
  }
  return 0;
}

// The background tasks upstream spawns before it binds, by their switches. Switched off, each logs
// upstream's line and does not start. One that is not ported yet says once that it is not part of
// this build.
void start_background_tasks(const asio::any_io_executor& executor, const AppState& state) {
  using Sweeper = asio::awaitable<void> (*)(AppState);
  const config::Env& cfg = *state.config;
  // `sweeper` is null while it is not ported.
  const auto task = [&](std::string_view module, std::string_view name,
                        std::optional<std::string_view> off, Sweeper sweeper) {
    const std::string target = std::format("{}::pipeline::{}", kTarget, module);
    if (off) {
      log::info(target, *off);
    } else if (sweeper != nullptr) {
      spawn(executor, sweeper(state));
    } else {
      log::warn(target, std::format("{} is not part of this build", name));
    }
  };
  const auto when = [](bool condition, std::string_view line) {
    return condition ? std::optional{line} : std::nullopt;
  };
  std::optional<std::string_view> world_off;
  if (cfg.world.disabled) {
    world_off = "world sweeper disabled (WORLD_DISABLED)";
  } else if (cfg.world.tick.count() == 0) {
    world_off = "world sweeper disabled (WORLD_TICK_SECS=0)";
  }
  std::optional<std::string_view> town_off;
  if (cfg.world.disabled) {
    town_off = "world_town sweeper disabled (WORLD_DISABLED)";
  } else if (cfg.world.town_disabled) {
    town_off = "world_town sweeper disabled (WORLD_TOWN_DISABLED)";
  } else if (cfg.world.tick.count() == 0) {
    town_off = "world sweeper disabled (WORLD_TICK_SECS=0) — world_town sweeper inert";
  }
  std::optional<std::string_view> dreaming_off;
  if (cfg.dreaming_tick.count() == 0) {
    dreaming_off = "dreaming sweeper disabled (DREAMING_DISABLED=1 or tick=0)";
  } else if (!state.model_config->resolve_dreaming_scan()) {
    dreaming_off = "dreaming_scan not configured — dreaming sweeper inert";
  }
  task("dreaming", "dreaming sweeper", dreaming_off, pipeline::dreaming::sweeper);
  task("snapshot", "snapshot sweeper",
       when(cfg.snapshot.disabled, "snapshot sweeper disabled (SNAPSHOT_DISABLED=1)"),
       pipeline::snapshot::sweeper);
  task("world", "world sweeper", world_off, nullptr);
  task("world_town", "world_town sweeper", town_off, nullptr);
  task("chat_queue", "chat-queue worker",
       when(cfg.chat_queue.disabled, "chat-queue worker disabled (CHAT_QUEUE_DISABLED)"), nullptr);
  task("profile_rebuild", "profile rebuild sweeper",
       when(cfg.profile_rebuild.tick.count() == 0,
            "profile rebuild sweeper disabled (PROFILE_REBUILD_DISABLED=1 or tick=0)"),
       pipeline::profile_rebuild::sweeper);
  task("fact_groups", "fact-group sweeper",
       when(cfg.fact_grouping.tick.count() == 0,
            "fact-group sweeper disabled (FACT_GROUPING_DISABLED=1 or tick=0)"),
       pipeline::fact_groups::sweeper);
}

// `load_model_config`: `MODEL_CONFIG_PATH` or `MODEL_CONFIG_DIR`, else the example file, parsed
// only.
std::expected<llm::model_config::ModelConfig, AnyhowError>
load_model_config(std::optional<std::string> path, std::optional<std::string> dir) {
  auto source = llm::model_config::resolve_config_source(std::move(path), std::move(dir));
  if (!source) {
    return std::unexpected(AnyhowError{
        .context = "model_config source resolution failed",
        .causes = {llm::error::to_string(source.error())},
    });
  }
  if (const auto* file = std::get_if<llm::model_config::ConfigSource::File>(&source->value)) {
    auto config = llm::model_config::ModelConfig::from_toml_file(file->_0);
    if (!config) {
      return std::unexpected(AnyhowError{
          .context = "model_config load failed: " + file->_0,
          .causes = {llm::error::to_string(config.error())},
      });
    }
    return std::move(*config);
  }
  const auto& directory = std::get<llm::model_config::ConfigSource::Dir>(source->value);
  auto config = llm::model_config::ModelConfig::from_toml_dir(directory._0);
  if (!config) {
    return std::unexpected(AnyhowError{
        .context = "model_config load failed from dir: " + directory._0,
        .causes = {llm::error::to_string(config.error())},
    });
  }
  return std::move(*config);
}

// What `build_state` reads from the environment, read before the context runs: nothing changes the
// environment in between.
struct BootInputs {
  // `std::env::var("OPENROUTER_API_KEY").context("OPENROUTER_API_KEY is required")`.
  std::expected<std::string, AnyhowError> openrouter_key;
  // None for a subcommand that serves no requests: its verifier refuses every token.
  std::optional<auth::AuthSources> auth_sources;
  std::optional<std::string> model_config_path;
  std::optional<std::string> model_config_dir;
  store::EnvLookup env;
};

// Upstream's `build_state` after the pool: the OpenRouter key, the JWT verifier, the model
// configuration through every boot gate in upstream's order, and the clients built from it. What
// refuses boot is the error.
asio::awaitable<std::expected<AppState, AnyhowError>>
build_state(std::shared_ptr<const config::Env> cfg, store::Pool pool, BootInputs inputs) {
  if (!inputs.openrouter_key) {
    co_return std::unexpected(std::move(inputs.openrouter_key.error()));
  }
  auto verifier = std::make_shared<const auth::Verifier>();
  if (inputs.auth_sources) {
    auto built = co_await auth::build_verifier(std::move(*inputs.auth_sources));
    if (!built) {
      co_return std::unexpected(std::move(built.error()));
    }
    verifier = std::move(*built);
  }
  auto loaded =
      load_model_config(std::move(inputs.model_config_path), std::move(inputs.model_config_dir));
  if (!loaded) {
    co_return std::unexpected(std::move(loaded.error()));
  }
  auto model_config = std::make_shared<const llm::model_config::ModelConfig>(std::move(*loaded));
  const llm::model_config::ModelConfig& mc = *model_config;
  using BootGate = std::expected<void, std::string> (llm::model_config::ModelConfig::*)() const;
  const auto first_refusal =
      [&mc](std::initializer_list<BootGate> gates) -> std::optional<AnyhowError> {
    for (const BootGate gate : gates) {
      if (auto checked = (mc.*gate)(); !checked) {
        return AnyhowError{.context = std::move(checked.error()), .causes = {}};
      }
    }
    return std::nullopt;
  };
  using llm::model_config::ModelConfig;
  if (auto refused = first_refusal({
          &ModelConfig::validate_affinity_prompt_unset,
          &ModelConfig::validate_structuring_prompt_unset,
          &ModelConfig::validate_prompt_variants,
          &ModelConfig::validate_extraction_prompts,
          &ModelConfig::validate_voice_model,
          &ModelConfig::validate_speech_model,
          &ModelConfig::validate_product_qa_prompt,
          &ModelConfig::validate_providers,
          &ModelConfig::validate_tier_blocks,
          &ModelConfig::validate_sampling,
          &ModelConfig::validate_tones,
          &ModelConfig::validate_reaction,
          &ModelConfig::validate_video_prompt_compose,
      })) {
    co_return std::unexpected(std::move(*refused));
  }
  // The embedding router reads its keys through the environment `serve` was given.
  auto embed = llm::embedding::EmbeddingRouter::from_config_with(mc, inputs.env);
  if (!embed) {
    co_return std::unexpected(AnyhowError{
        .context = "embedding router construction failed: " + llm::error::to_string(embed.error()),
        .causes = {},
    });
  }
  if (auto refused = first_refusal({&ModelConfig::validate_removed_tasks})) {
    co_return std::unexpected(std::move(*refused));
  }
  // WORLD_DISABLED isolates a staged world section; the town and stories switches their own.
  if (!cfg->world.disabled) {
    if (auto checked =
            mc.validate_world_prompts(!cfg->world.town_disabled, !cfg->world.stories_disabled);
        !checked) {
      co_return std::unexpected(AnyhowError{.context = std::move(checked.error()), .causes = {}});
    }
  }
  if (auto refused = first_refusal(
          {&ModelConfig::validate_group_director_prompt, &ModelConfig::validate_pde_timeout})) {
    co_return std::unexpected(std::move(*refused));
  }
  if (mc.product_qa_enabled() && !mc.pde_enabled()) {
    log::warn(kTarget, "model_config: [tasks.chat_product_qa] is configured but the LLM PDE "
                       "([tasks.pde_decision].filter_prompt) is disabled — product_qa is inert");
  }
  if (mc.wardrobe_prompt_set() && !mc.wardrobe_enabled()) {
    log::warn(kTarget, "model_config: [tasks.pde_wardrobe] is configured but "
                       "[tasks.chat_image_prompt_compose] is not — the wardrobe steward is inert");
  }
  auto output_regex = mc.compile_output_regex();
  if (!output_regex) {
    co_return std::unexpected(
        AnyhowError{.context = std::move(output_regex.error()), .causes = {}});
  }
  auto openrouter = std::make_shared<const llm::openrouter::OpenRouterClient>(
      llm::openrouter::OpenRouterClient(std::move(*inputs.openrouter_key))
          .with_openrouter_chat_url(mc.openrouter_chat_url())
          .with_openrouter_headers(mc.openrouter_header_map())
          .with_providers(mc.build_providers())
          .with_openrouter_body_rules(mc.openrouter_body_rules()));
  const bool world_configured = mc.resolve_world_director().has_value();
  const bool stories_configured = mc.resolve_world_stories_director().has_value();
  co_return AppState{
      .config = std::move(cfg),
      .pool = std::move(pool),
      .auth = std::move(verifier),
      .openrouter = std::move(openrouter),
      .embed = std::make_shared<const llm::embedding::EmbeddingRouter>(std::move(*embed)),
      .model_config = std::move(model_config),
      .output_regex = std::make_shared<const std::vector<llm::model_config::CompiledRegexRule>>(
          std::move(*output_regex)),
      .stream_slots = std::make_shared<StreamSlots>(),
      .world_configured = world_configured,
      .stories_configured = stories_configured,
  };
}

// What `build_state` reads; `auth_sources` as it asks for them.
BootInputs boot_inputs(const store::EnvLookup& env, std::optional<auth::AuthSources> auth_sources) {
  return {
      .openrouter_key = config::required(env, "OPENROUTER_API_KEY"),
      .auth_sources = std::move(auth_sources),
      .model_config_path = config::var(env, "MODEL_CONFIG_PATH"),
      .model_config_dir = config::var(env, "MODEL_CONFIG_DIR"),
      .env = env,
  };
}

// A database error that upstream's `?` turns into an anyhow error.
AnyhowError anyhow_of(const store::Error& error) {
  auto chain = store::error_chain(error);
  std::string outermost = std::move(chain.front());
  chain.erase(chain.begin());
  return {.context = std::move(outermost), .causes = std::move(chain)};
}

// Upstream's `run_backfill` from the database on: the plan printed to `out`, then, unless this is
// a dry run, the scans and their tally. A dry run needs no API key.
asio::awaitable<std::optional<AnyhowError>>
run_backfill(std::shared_ptr<const config::Env> cfg, BootInputs inputs, backfill::BackfillArgs args,
             std::ostream* out, store::ConnectOptions options) {
  auto pool = co_await connect(std::move(options));
  if (!pool) {
    co_return std::move(pool.error());
  }
  std::optional<AppState> state;
  if (!args.dry_run) {
    auto built = co_await build_state(cfg, *pool, std::move(inputs));
    if (!built) {
      co_return std::move(built.error());
    }
    state = std::move(*built);
  }
  auto plans = co_await backfill::plan(*pool, args, !cfg->dreaming_voice_disabled);
  if (!plans) {
    co_return anyhow_of(plans.error());
  }
  *out << backfill::render_plan(*plans) << std::flush;
  if (!state) {
    co_return std::nullopt;
  }
  const backfill::Tally tally = co_await backfill::run(*state, std::move(*plans));
  *out << std::format("segments: {} ok, {} empty, {} failed; relationships skipped: {}\n", tally.ok,
                      tally.empty, tally.failed, tally.skipped)
       << std::flush;
  co_return std::nullopt;
}

// `backfill-dreaming` with the flags `args`: a refused flag, or no `[tasks.dreaming_scan]` to scan
// with, is a usage error.
int backfill_command(std::span<const std::string_view> args, std::ostream& out, std::ostream& err,
                     const store::EnvLookup& env) {
  const auto parsed = backfill::parse_args(args);
  if (!parsed) {
    err << parsed.error() << '\n' << backfill::USAGE << '\n';
    return kUsageError;
  }
  auto cfg = config::read_env(env);
  if (!cfg) {
    err << render(cfg.error());
    return kFailed;
  }
  BootInputs inputs = boot_inputs(env, std::nullopt);
  const auto model_config = load_model_config(inputs.model_config_path, inputs.model_config_dir);
  if (!model_config) {
    err << render(model_config.error());
    return kFailed;
  }
  if (!model_config->resolve_dreaming_scan()) {
    err << "backfill-dreaming: [tasks.dreaming_scan] is not configured; nothing to scan with\n";
    return kUsageError;
  }
  return database_command(err, env,
                          [cfg = std::make_shared<const config::Env>(std::move(*cfg)),
                           inputs = std::move(inputs), args = *parsed,
                           &out](store::ConnectOptions options) {
                            return run_backfill(cfg, inputs, args, &out, std::move(options));
                          });
}

// Upstream's `run_server` from `build_state` on: the state, the routes, the background tasks, the
// bind, and the service, which never ends. What refuses boot is the result.
asio::awaitable<std::optional<AnyhowError>> run_server(std::shared_ptr<const config::Env> cfg,
                                                       BootInputs inputs,
                                                       store::ConnectOptions options) {
  auto pool = co_await connect(std::move(options));
  if (!pool) {
    co_return std::move(pool.error());
  }
  auto state = co_await build_state(cfg, std::move(*pool), std::move(inputs));
  if (!state) {
    co_return std::move(state.error());
  }
  auto router = std::make_shared<const http::Router>(routes::router(*state));
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto executor = co_await asio::this_coro::executor;
  start_background_tasks(executor, *state);
  auto acceptor = http::bind(executor, cfg->bind_addr);
  if (!acceptor) {
    co_return AnyhowError{.context = std::move(acceptor.error()), .causes = {}};
  }
  log::info(kTarget, std::format("eros-engine-cpp starting addr={} upstream={}", cfg->bind_addr,
                                 build_info::kUpstreamTag));
  co_await http::serve(std::move(*acceptor), std::move(router));
  co_return std::nullopt;
}

// Upstream's `run_server`: the configuration and its boot lines, then the server on a context run
// by a thread per CPU, as tokio's multi-thread runtime runs it. Returns only when boot is refused;
// a signal ends the process as it ends upstream, with no drain.
int serve_command(std::ostream& err, const store::EnvLookup& env) {
  auto cfg = config::read_env(env);
  if (!cfg) {
    err << render(cfg.error());
    return kFailed;
  }
  if (!cfg->caller_secrets.empty()) {
    log::info(kTarget, std::format("caller secret gate ENABLED on the authenticated tree keys={}",
                                   cfg->caller_secrets.size()));
  }
  if (cfg->super_secret || cfg->admin_secret) {
    log::info(kTarget, std::format("master secrets set: every secret-gated feature they cover is "
                                   "ON super_secret={} admin_secret={}",
                                   cfg->super_secret.has_value(), cfg->admin_secret.has_value()));
  }
  if (const auto& dir = cfg->prompt_log_dir) {
    std::error_code error;
    std::filesystem::create_directories(*dir, error);
    if (error) {
      log::warn(kTarget, std::format("prompt logging: could not create PROMPT_LOG_DIR; writes may "
                                     "fail error={} dir={}",
                                     os_error_text(error.value()), *dir));
    }
    log::info(kTarget, std::format("prompt logging ENABLED — writing raw assembled chat prompts to "
                                   "disk (operator-only) dir={}",
                                   *dir));
  }

  // `connect_pool`.
  const auto database_url = config::required(env, "DATABASE_URL");
  if (!database_url) {
    err << render(database_url.error());
    return kFailed;
  }
  asio::io_context io;
  asio::signal_set signals(io);
  watch_signals(signals);
  auto options = store::parse_url(*database_url, env);
  if (!options) {
    handle_caught_signal(io);
    err << render({
        .context = "failed to connect to DATABASE_URL",
        .causes = store::error_chain(options.error()),
    });
    return kFailed;
  }

  std::optional<AnyhowError> failure;
  std::exception_ptr thrown;
  // `build_state` reads its variables once the pool is up; nothing changes them before.
  BootInputs inputs = boot_inputs(env, auth::auth_sources(env));
  asio::co_spawn(io,
                 run_server(std::make_shared<const config::Env>(std::move(*cfg)), std::move(inputs),
                            std::move(*options)),
                 [&](const std::exception_ptr& error, std::optional<AnyhowError> result) {
                   thrown = error;
                   failure = std::move(result);
                   io.stop();
                 });
  std::vector<std::thread> workers;
  for (unsigned i = 1; i < std::max(1U, std::thread::hardware_concurrency()); ++i) {
    workers.emplace_back([&io] { io.run(); });
  }
  io.run();
  for (std::thread& worker : workers) {
    worker.join();
  }
  handle_caught_signal(io);
  if (thrown) {
    std::rethrow_exception(thrown);
  }
  if (failure) {
    err << render(*failure);
    return kFailed;
  }
  return 0;
}

} // namespace

int run(std::span<const std::string_view> args, std::ostream& out, std::ostream& err,
        const store::EnvLookup& env) {
  log::init(env, out, err);
  if (args.size() == 1 && args[0] == "--version") {
    out << std::format("eros-engine-cpp {} (eros-engine {})\n", build_info::kVersion,
                       build_info::kUpstreamTag);
    return 0;
  }
  // Upstream ignores what follows the subcommand and its one argument.
  if (args.empty() || args[0] == "serve") {
    return serve_command(err, env);
  }
  if (args[0] == "migrate") {
    return database_command(err, env, run_migrations);
  }
  if (args[0] == "seed-personas") {
    const std::string directory{args.size() > 1 ? args[1] : kDefaultPersonaDirectory};
    return database_command(err, env, [directory](store::ConnectOptions options) {
      return seed_personas(directory, std::move(options));
    });
  }
  if (args[0] == "print-openapi") {
    out << openapi::printed_document() << std::flush;
    return 0;
  }
  if (args[0] == "backfill-dreaming") {
    return backfill_command(args.subspan(1), out, err, env);
  }
  if (args[0] != "--version") {
    err << "unknown subcommand: " << args[0] << '\n';
  }
  err << kUsage;
  return kUsageError;
}

} // namespace eros::server
