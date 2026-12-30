// SPDX-License-Identifier: MIT
#include "routes/image_edit.hpp"

#include "app_state.hpp"
#include "byoc.hpp"
#include "cancelled.hpp"
#include "config/env.hpp"
#include "dto.hpp"
#include "error.hpp"
#include "http/extract.hpp"
#include "http/rejection.hpp"
#include "http/response.hpp"
#include "http/router.hpp"
#include "log.hpp"
#include "pipeline/activity.hpp"
#include "pipeline/affinity_turn.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/handlers.hpp"
#include "pipeline/image_compose.hpp"
#include "pipeline/post_process.hpp"
#include "pipeline/reply_request.hpp"
#include "pipeline/signals.hpp"
#include "pipeline/turn.hpp"
#include "prompt/holiday.hpp"
#include "prompt/prompt.hpp"
#include "rng.hpp"
#include "routes/companion.hpp"
#include "routes/companion_stream.hpp"
#include "routes/owned.hpp"
#include "routes/persona.hpp"
#include "routes/router.hpp"
#include "task.hpp"

#include "eros/core/affinity.hpp"
#include "eros/core/affinity_fwd.hpp"
#include "eros/core/base64.hpp"
#include "eros/core/json.hpp"
#include "eros/core/json_read.hpp"
#include "eros/core/json_struct_write.hpp"
#include "eros/core/persona.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/uuid.hpp"
#include "eros/llm/error.hpp"
#include "eros/llm/failure.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/llm/openrouter.hpp"
#include "eros/llm/output_regex.hpp"
#include "eros/llm/provider.hpp"
#include "eros/store/error.hpp"
#include "eros/store/repo/activity.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/chat.hpp"
#include "eros/store/repo/image_events.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/verb.hpp>

#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace eros::server::routes {

namespace {

namespace asio = boost::asio;
namespace chat = store::repo::chat;
using core::json::JsonReader;
using core::json::StructWriter;
using llm::failure::AttemptFailure;
using log::kTarget;
using store::repo::image_events::ImageComposeEventInsert;

constexpr std::string_view EDIT_TASK = "chat_image_edit_compose";

struct ImageEditRequest {
  // What to change, in the user's words.
  std::string instruction;
  std::optional<llm::model_config::StyleKey> style;
  std::optional<std::string> aspect_ratio;
  std::optional<std::string> prompt_variant;
  // Whether the instruction becomes a message of the user's, which the new picture answers.
  bool persist_instruction = false;
  // Whether the evaluator scores the instruction and the new picture's caption as a turn.
  bool evaluate_affinity = false;
  // With `persist_instruction`: the edit is a whole chat turn, and she says something with the
  // picture with this probability.
  std::optional<double> reply_with_text;
  // Of the text alone, as in a chat request.
  std::optional<std::string> tier;
  std::optional<std::vector<PromptTraitDto>> prompt_traits;
  std::optional<std::string> user_timezone;
  std::optional<std::string> user_country;
  std::optional<std::string> user_region;
  // The sealed card of a BYOC instance.
  std::optional<std::string> character;
};

ImageEditRequest read_image_edit_request(JsonReader& reader) {
  static constexpr std::array<std::string_view, 13> kFields{
      "instruction",         "style",
      "aspect_ratio",        "prompt_variant",
      "persist_instruction", "evaluate_affinity",
      "reply_with_text",     "tier",
      "prompt_traits",       "user_timezone",
      "user_country",        "user_region",
      "character",
  };
  static constexpr std::array kDefaults{
      false, true, true, true, true, true, true, true, true, true, true, true, true,
  };
  ImageEditRequest out;
  bool named = false;
  dto::read_struct(
      reader, "struct ImageEditRequest", kFields, kDefaults, false, [&](std::size_t i) {
        switch (i) {
        case 0:
          named = true;
          out.instruction = reader.read_string();
          break;
        case 1:
          out.style = read_optional_style(reader);
          break;
        case 2:
          out.aspect_ratio = dto::read_optional_string(reader);
          break;
        case 3:
          out.prompt_variant = dto::read_optional_string(reader);
          break;
        case 4:
          out.persist_instruction = reader.read_bool();
          break;
        case 5:
          out.evaluate_affinity = reader.read_bool();
          break;
        case 6:
          out.reply_with_text = dto::optional(reader, [](JsonReader& r) { return r.read_f64(); });
          break;
        case 7:
          out.tier = dto::read_optional_string(reader);
          break;
        case 8:
          out.prompt_traits = read_optional_prompt_traits(reader);
          break;
        case 9:
          out.user_timezone = dto::read_optional_string(reader);
          break;
        case 10:
          out.user_country = dto::read_optional_string(reader);
          break;
        case 11:
          out.user_region = dto::read_optional_string(reader);
          break;
        default:
          out.character = dto::read_optional_string(reader);
          break;
        }
      });
  if (!named) {
    reader.missing_field("instruction");
  }
  return out;
}

std::expected<void, AppError> validate(const ImageEditRequest& req) {
  const auto refuse = [](std::string message) {
    return std::unexpected(AppError::unprocessable(std::move(message)));
  };
  if (core::trim(req.instruction).empty()) {
    return refuse("instruction must not be blank");
  }
  if (core::char_count(req.instruction) > MAX_CONTENT_CHARS) {
    return refuse("instruction exceeds 4096 chars");
  }
  if (req.aspect_ratio && !aspect_ratio_supported(*req.aspect_ratio)) {
    return refuse("unsupported aspect_ratio");
  }
  if (req.reply_with_text && (*req.reply_with_text < 0.0 || *req.reply_with_text > 1.0)) {
    return refuse("reply_with_text must be within [0, 1]");
  }
  return {};
}

// The text under `key` of the marker; none for anything else.
std::optional<std::string> text_of(const core::Value& marker, std::string_view key) {
  if (!marker.is_object()) {
    return std::nullopt;
  }
  const auto found = marker.find(key);
  if (found == marker.end() || !found->is_string()) {
    return std::nullopt;
  }
  return found->get<std::string>();
}

// What an edit needs once its checks are passed. The slot is held until the answer is there.
struct Edit {
  AppState state;
  StreamSlotGuard slot;
  core::Uuid user_id;
  core::Uuid session_id;
  core::Uuid instance_id;
  // The picture's row.
  chat::ChatMessage source;
  core::CompanionPersona persona;
  // The session that holds the relationship's state: the inviting one on a date.
  core::Uuid relationship;
  bool on_date = false;
  ImageEditRequest req;
  std::vector<core::PromptTrait> prompt_traits;
  holiday::UserLocale user_locale;
  // The instruction, trimmed, and what the composer is told besides.
  std::string instruction;
  std::string source_subject;
  std::optional<std::string> source_caption;
  std::optional<std::string> aspect_ratio;
  llm::model_config::StyleKey style = llm::model_config::StyleKey::Realistic;

  // `render_edit_payload`.
  [[nodiscard]] std::string payload() const;
  // `compose_edit_inputs_json`.
  [[nodiscard]] core::Value inputs() const;
  // The edit as a chat turn: neither a judge nor the user has asked for anything beside it.
  [[nodiscard]] core::Event event(core::Uuid instruction_id,
                                  std::optional<core::QuotedMessage> quote) const;
};

std::string Edit::payload() const {
  const auto or_none = [](std::string_view text) {
    return text.empty() ? std::string_view("（无）") : text;
  };
  std::string original(or_none(core::trim(source_subject)));
  if (source_caption && !core::trim(*source_caption).empty()) {
    original += '\n';
    original += core::trim(*source_caption);
  }
  return std::format(
      "[人物外观]\n{}\n\n[原图]\n{}\n\n[修改要求]\n{}\n\n[风格]\n{}\n\n[画幅]\n{}",
      or_none(pipeline::appearance_of(persona)), original, instruction, pipeline::wire_name(style),
      aspect_ratio ? std::string_view(*aspect_ratio) : std::string_view("（未指定）"));
}

core::Value Edit::inputs() const {
  core::Value out = core::Value::object();
  out["appearance"] = pipeline::appearance_of(persona);
  out["source_message_id"] = source.id.to_string();
  out["source_subject"] = core::trim(source_subject);
  out["source_caption"] =
      source_caption ? core::trim(std::string_view(*source_caption)) : std::string_view();
  out["instruction"] = instruction;
  out["style"] = pipeline::wire_name(style);
  out["aspect_ratio"] = aspect_ratio.value_or("");
  return out;
}

core::Event Edit::event(core::Uuid instruction_id, std::optional<core::QuotedMessage> quote) const {
  return {
      .value =
          core::Event::UserMessage{
              .content = instruction,
              .message_id = instruction_id,
              .prompt_traits = prompt_traits,
              .tier = req.tier,
              .quote = std::move(quote),
          },
  };
}

// `edit_turn_plan`: a plan nobody decided, which moves nothing.
core::ActionPlan plan_for(core::ActionType action) {
  return {
      .action_type = action,
      .reply_style = core::ReplyStyle::Neutral,
      .affinity_deltas = core::AffinityDeltas(),
      .energy_cost = 0.0,
      .context_hints = {},
      .reply_mode = std::nullopt,
      .nudges = core::TurnNudges(),
      .clothing = std::nullopt,
      .image_caption = std::nullopt,
      .image_ref = core::ImageRef::Previous,
      .aspect_ratio = std::nullopt,
      .action_response = std::nullopt,
      .refusal_free = false,
  };
}

// The request's checks in upstream's order: whose session it is comes before what its body says.
asio::awaitable<std::expected<Edit, AppError>> checked(AppState state,
                                                       boost::beast::http::request_header<> head,
                                                       core::Uuid session_id, core::Uuid message_id,
                                                       core::Uuid user_id, ImageEditRequest req) {
  // A card is taken from the deployment's own server alone, which is looked at first.
  if (req.character) {
    if (auto key = byoc::admit(state.config->keys(config::Gate::Byoc), head); !key) {
      co_return std::unexpected(std::move(key.error()));
    }
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto source = co_await image_turn(state, session_id, message_id, user_id);
  if (!source) {
    co_return std::unexpected(std::move(source.error()));
  }
  // An edit without a message of its own answers what the picture answered. The picture of an event
  // answered nothing.
  if (!req.persist_instruction && !source->message.user_message_id) {
    co_return std::unexpected(
        AppError::conflict("source image turn has no originating user message"));
  }
  if (!source->session.instance_id) {
    co_return std::unexpected(AppError::conflict("session has no persona instance"));
  }
  const core::Uuid instance_id = *source->session.instance_id;

  if (auto valid = validate(req); !valid) {
    co_return std::unexpected(std::move(valid.error()));
  }
  auto traits = validate_prompt_traits(req.prompt_traits ? std::span(*req.prompt_traits)
                                                         : std::span<const PromptTraitDto>());
  if (!traits) {
    co_return std::unexpected(std::move(traits.error()));
  }
  const auto user_locale =
      holiday::UserLocale::resolve(req.user_timezone, req.user_country, req.user_region);
  // Not by resolving them: that moves the cursor of a round robin, which a refusal must not.
  if (!state.model_config->has_task(EDIT_TASK) &&
      !state.model_config->has_task("chat_image_prompt_compose")) {
    co_return std::unexpected(
        AppError::not_implemented("no image composer is configured on this deployment"));
  }

  auto loaded = co_await byoc::load_instance(state, instance_id);
  if (!loaded) {
    co_return std::unexpected(std::move(loaded.error()));
  }
  if (!*loaded) {
    co_return std::unexpected(AppError::not_found("no such instance"));
  }
  auto persona = std::move(**loaded).into_persona(req.character);
  if (!persona) {
    co_return std::unexpected(std::move(persona.error()));
  }
  const auto turn = co_await pipeline::activity::turn_session(state.pool, session_id);
  if (!turn) {
    co_return std::unexpected(AppError::sqlx(turn.error()));
  }
  // A date's own session takes no more turns once its clock is out.
  if (source->session.channel == "activity" &&
      (!turn->activity || turn->activity->status_at(core::utc_now()) !=
                              store::repo::activity::ActivityStatus::Ongoing)) {
    co_return std::unexpected(pipeline::activity::ended());
  }
  auto slot = state.stream_slots->try_acquire(user_id, CONCURRENT_STREAMS_PER_USER);
  if (!slot) {
    co_return std::unexpected(AppError::too_many_requests("per-user in-flight cap reached"));
  }

  Edit out{
      .state = std::move(state),
      .slot = std::move(*slot),
      .user_id = user_id,
      .session_id = session_id,
      .instance_id = instance_id,
      .source = std::move(source->message),
      .persona = std::move(*persona),
      .relationship = turn->relationship,
      .on_date = turn->activity.has_value(),
      .req = std::move(req),
      .prompt_traits = std::move(*traits),
      .user_locale = user_locale,
      .instruction = {},
      .source_subject = text_of(source->marker, "prompt").value_or(""),
      .source_caption = text_of(source->marker, "caption"),
      .aspect_ratio = text_of(source->marker, "aspect_ratio"),
  };
  out.instruction = core::trim(out.req.instruction);
  if (out.req.aspect_ratio) {
    out.aspect_ratio = out.req.aspect_ratio;
  }
  out.style = out.req.style.value_or(llm::model_config::StyleKey::Realistic);
  co_return out;
}

// The new picture: what the composer wrote, the prompt it is drawn from and its audit row.
struct Composed {
  pipeline::ComposeOutcome outcome;
  std::string prompt;
  std::optional<core::Uuid> event_id;
};

// Asks the composer and stores the audit row, of a failure too. There is no portrait in place of a
// picture nobody could write: it would leave out what the user asked for.
asio::awaitable<std::expected<Composed, AppError>> compose(std::shared_ptr<const Edit> edit) {
  auto composer = edit->state.model_config->resolve_image_edit_compose(edit->req.prompt_variant);
  // One of the two tasks is there. NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const auto resolved = std::move(composer.value());
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  pipeline::ComposeRun run = co_await pipeline::run_image_prompt_compose(
      edit->state, edit->session_id, resolved, edit->payload(), std::string(EDIT_TASK));
  const pipeline::SplitFailures split = pipeline::split_failures(run.failures);
  ImageComposeEventInsert event{
      .source = "image_edit",
      .user_id = edit->user_id,
      .instance_id = edit->instance_id,
      .session_id = edit->session_id,
      .status = "exhausted",
      .inputs = edit->inputs(),
      .variant = resolved.variant_key,
      .generation_id = run.last_generation_id,
      .attempts = run.attempts,
      .last_failure = run.last_failure,
      .llm_attempts = pipeline::column_of(split.llm_attempts),
      .gateway_errors = pipeline::column_of(split.gateway_errors),
  };
  if (!run.outcome) {
    co_await pipeline::record_compose_event(edit->state.pool, std::move(event));
    co_return std::unexpected(compose_chain_exhausted(run.failures, run.last_failure, EDIT_TASK));
  }
  Composed out{
      .outcome = std::move(*run.outcome),
      .prompt = {},
      .event_id = std::nullopt,
  };
  out.prompt = pipeline::compose_image_prompt(edit->style, edit->persona, out.outcome.prompt);
  event.status = "ok";
  event.subject = out.outcome.prompt;
  event.caption = out.outcome.caption;
  event.composed_prompt = out.prompt;
  event.variant = out.outcome.variant;
  event.generation_id = out.outcome.generation_id;
  out.event_id = co_await pipeline::record_compose_event(edit->state.pool, std::move(event));
  co_return out;
}

// `TextOutcome`: what she says with the new picture. Without a reply the call failed or gave
// nothing, or there was none, and the turn is the picture alone.
struct TextOutcome {
  std::optional<std::string> reply;
  std::optional<std::string> generation_id;
  std::vector<AttemptFailure> failures;
  // The tags of the caller's traits the tier let into the prompt.
  std::vector<std::string> injected_tags;
};

// The picture under revision as the prompt's `[quote]`, behind the message that asked for it.
asio::awaitable<core::QuotedMessage> quote_of(std::shared_ptr<const Edit> edit) {
  const chat::ChatMessage& source = edit->source;
  core::QuotedMessage out{
      .message_id = source.id,
      .role = source.role,
      .content = pipeline::handlers::model_facing_assistant_text(source, false),
      .sent_at = source.sent_at,
      .trigger = std::nullopt,
  };
  if (source.user_message_id) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    auto trigger = co_await chat::message_by_id_in_session(edit->state.pool, edit->session_id,
                                                           *source.user_message_id);
    throw_if_cancelled(co_await asio::this_coro::cancellation_state);
    if (!trigger) {
      log::warn(kTarget, std::format("image_edit text half: quote trigger fetch failed: {}",
                                     store::to_string(trigger.error())));
    } else if (*trigger) {
      out.trigger = std::move((*trigger)->content);
    }
  }
  co_return out;
}

// `generate_reply_text`: one call of the companion's chain, driven by the stored instruction.
// Whatever fails leaves the turn its picture.
asio::awaitable<TextOutcome> generate_reply_text(std::shared_ptr<const Edit> edit,
                                                 core::Uuid instruction_id,
                                                 std::optional<std::string> caption,
                                                 core::QuotedMessage quote,
                                                 prompt::NowContext now) {
  const AppState& state = edit->state;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto affinity = co_await store::repo::affinity::load_or_create(state.pool, edit->relationship,
                                                                 edit->user_id, edit->instance_id);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!affinity) {
    log::warn(kTarget, std::format("image_edit text half: affinity load_or_create failed: {}",
                                   store::to_string(affinity.error())));
    co_return TextOutcome{};
  }
  affinity->apply_time_decay();
  affinity->refresh_endpoints(state.config->affinity_tuning);
  auto signals = co_await pipeline::compute_signals_for_session(state.pool, edit->session_id,
                                                                *affinity, std::nullopt);
  core::ActionPlan plan = plan_for(core::ActionType::ReplyTextImage);
  if (caption && !core::trim(*caption).empty()) {
    plan.context_hints.push_back(
        std::format("你已经按对方的要求把照片改好，随这条回复一起发出——新照片里{}"
                    "。照片已经在对方眼前，直接说贴着它的话",
                    core::trim(*caption)));
  }
  auto built = co_await pipeline::build_reply_request_with(
      state,
      core::DecisionInput{
          .event = edit->event(instruction_id, std::move(quote)),
          .affinity = std::move(*affinity),
          .persona = edit->persona,
          .signals = signals,
      },
      std::move(plan), edit->session_id, edit->user_id, edit->instance_id, instruction_id,
      std::move(now), false, pipeline::turn::TurnFacts(), false);
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!built) {
    log::warn(kTarget, std::format("image_edit text half: build_reply_request_with failed: {}",
                                   to_string(built.error())));
    co_return TextOutcome{};
  }
  TextOutcome out;
  out.injected_tags = std::move(built->injected_tags);
  const std::string model = built->request.model;
  auto called = co_await state.openrouter->execute(std::move(built->request));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!called) {
    const llm::LlmError& error = called.error();
    log::warn(kTarget,
              std::format("image_edit text half: companion call failed: {}", to_string(error)));
    // The whole chain was handed over, so an exhausted one carries every hop.
    const auto* const chain = std::get_if<llm::LlmError::Chain>(&error.value);
    if (chain != nullptr && !chain->failures.empty()) {
      out.failures = chain->failures;
    } else {
      out.failures.push_back(
          AttemptFailure::from_llm_error(pipeline::handlers::CHAT_TASK, model, error));
    }
    co_return out;
  }
  out.generation_id = co_await pipeline::record_generation(
      state.pool, pipeline::GenerationRecord{
                      .task = std::string(pipeline::handlers::CHAT_TASK),
                      .session_id = edit->session_id,
                      .generation_id = called->generation_id,
                      .model = called->model,
                      .served_model = called->model,
                      .usage = called->usage,
                  });
  out.failures = std::move(called->failures);
  const auto stripped = llm::model_config::apply_output_regex(
      *state.output_regex, llm::provider::bare_model_id(called->served_hop.value_or("")),
      called->reply);
  if (const std::string_view reply = core::trim(stripped.cleaned); !reply.empty()) {
    out.reply = std::string(reply);
  }
  co_return out;
}

// What an edit stored.
struct StoredTurn {
  core::Uuid message_id;
  std::optional<core::Uuid> instruction_id;
  // Set for a whole chat turn alone.
  std::optional<TextOutcome> text;
};

// A picture's row: the picture, and what she says with it.
chat::AssistantInsert row_of(core::Uuid id, core::Value metadata, const TextOutcome& text) {
  const pipeline::SplitFailures split = pipeline::split_failures(text.failures);
  return {
      .id = id,
      .content = text.reply.value_or(""),
      .assistant_action_type = "reply",
      .continues_from_message_id = std::nullopt,
      .truncated = false,
      .generation_id = text.generation_id,
      .filter_audit = std::nullopt,
      .metadata = std::move(metadata),
      .llm_attempts = pipeline::column_of(split.llm_attempts),
      .gateway_errors = pipeline::column_of(split.gateway_errors),
      .speaker_session_id = std::nullopt,
  };
}

// The turn of an edit she says something with. The instruction is stored first, since it drives the
// reply.
asio::awaitable<std::expected<StoredTurn, store::Error>>
store_with_text(std::shared_ptr<const Edit> edit, core::Uuid message_id,
                std::optional<std::string> caption, core::Value metadata) {
  const AppState& state = edit->state;
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto instruction_id = co_await chat::insert_instruction_row(
      state.pool, edit->session_id, edit->instruction, edit->source.id);
  if (!instruction_id) {
    co_return std::unexpected(instruction_id.error());
  }
  core::QuotedMessage quote = co_await quote_of(edit);
  TextOutcome text = co_await generate_reply_text(
      edit, *instruction_id, std::move(caption), std::move(quote),
      prompt::NowContext::for_user(edit->user_locale, core::utc_now()));
  core::Value& tags = metadata["prompt_traits"] = core::Value::array();
  for (const std::string& tag : text.injected_tags) {
    tags.push_back(tag);
  }
  const ImageEditRequest& req = edit->req;
  if (req.tier) {
    metadata["tier"] = *req.tier;
  }
  holiday::record_raw(metadata, req.user_timezone, req.user_country, req.user_region);
  std::vector<chat::AssistantInsert> rows;
  rows.push_back(row_of(message_id, std::move(metadata), text));
  const auto stored = co_await chat::insert_assistant_batch(state.pool, edit->session_id,
                                                            *instruction_id, std::move(rows));
  if (!stored) {
    co_return std::unexpected(stored.error());
  }
  // Two transactions have two clocks, and history is read by time.
  const auto moved = co_await chat::nudge_sent_at_after(state.pool, message_id, *instruction_id);
  if (!moved) {
    co_return std::unexpected(moved.error());
  }
  co_return StoredTurn{
      .message_id = message_id,
      .instruction_id = *instruction_id,
      .text = std::move(text),
  };
}

asio::awaitable<std::expected<StoredTurn, store::Error>>
store_turn(std::shared_ptr<const Edit> edit, core::Uuid message_id,
           std::optional<std::string> caption, core::Value metadata) {
  const ImageEditRequest& req = edit->req;
  const bool full_turn = req.persist_instruction && req.reply_with_text.has_value();
  // The dice stand in for the judge, which an edit never asks.
  ThreadRng rng;
  if (full_turn && gen_f64(rng) < *req.reply_with_text) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    co_return co_await store_with_text(edit, message_id, std::move(caption), std::move(metadata));
  }
  StoredTurn out{.message_id = message_id, .instruction_id = std::nullopt, .text = std::nullopt};
  chat::AssistantInsert row = row_of(message_id, std::move(metadata), {});
  if (req.persist_instruction) {
    const auto instruction_id = co_await chat::insert_instruction_turn(
        edit->state.pool, edit->session_id, edit->instruction, edit->source.id, std::move(row));
    if (!instruction_id) {
      co_return std::unexpected(instruction_id.error());
    }
    out.instruction_id = *instruction_id;
    if (full_turn) {
      out.text.emplace();
    }
    co_return out;
  }
  std::vector<chat::AssistantInsert> rows;
  rows.push_back(std::move(row));
  // An edit that stores no instruction is refused unless its picture answered a message.
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
  const core::Uuid answered = edit->source.user_message_id.value();
  const auto stored = co_await chat::insert_assistant_batch(edit->state.pool, edit->session_id,
                                                            answered, std::move(rows));
  if (!stored) {
    co_return std::unexpected(stored.error());
  }
  co_return out;
}

// What follows a whole chat turn, apart from its request.
asio::awaitable<void> follow_turn(AppState state, core::Uuid relationship,
                                  pipeline::PostProcessInputs inputs) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto reset = co_await pipeline::reset_ghost_streak(state.pool, relationship);
  if (!reset) {
    log::warn(kTarget, std::format("image_edit: ghost streak reset failed: {}",
                                   store::to_string(reset.error())));
  }
  co_await pipeline::run_with(std::move(inputs));
}

// The work an edit leaves behind: that of a chat turn, the evaluator's alone, or none.
std::optional<asio::awaitable<void>> aftermath(const Edit& edit, const StoredTurn& turn,
                                               const std::optional<std::string>& caption) {
  if (turn.text) {
    const core::ActionType action =
        turn.text->reply ? core::ActionType::ReplyTextImage : core::ActionType::ReplyImage;
    core::ActionPlan plan = plan_for(action);
    plan.image_caption = caption;
    return follow_turn(edit.state, edit.relationship,
                       pipeline::PostProcessInputs{
                           .state = edit.state,
                           .session_id = edit.session_id,
                           .user_id = edit.user_id,
                           .instance_id = edit.instance_id,
                           .persona = edit.persona,
                           // A whole chat turn has stored its instruction.
                           // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
                           .event = edit.event(turn.instruction_id.value(), std::nullopt),
                           .plan = std::move(plan),
                           .produced =
                               {
                                   {
                                       .message_id = turn.message_id,
                                       .full_text = turn.text->reply.value_or(""),
                                       .action = action,
                                   },
                               },
                           .user_locale = edit.user_locale,
                           .secretary = std::nullopt,
                           .reaction = std::nullopt,
                       });
  }
  if (!edit.req.evaluate_affinity) {
    return std::nullopt;
  }
  return pipeline::run_affinity_turn(pipeline::AffinityTurn{
      .state = edit.state,
      .session_id = edit.relationship,
      .user_id = edit.user_id,
      .instance_id = edit.instance_id,
      .persona = edit.persona,
      .action = core::ActionType::ReplyImage,
      .user_msg = edit.instruction,
      .eval_text = pipeline::affinity_eval_text(core::ActionType::ReplyImage, "", caption),
      .rule_deltas = core::AffinityDeltas(),
      .affinity_scope = core::AffinityScope::none(),
      .user_message_id = turn.instruction_id,
      .client_id = std::nullopt,
      .action_turn = false,
      .tier_drop = {},
      .journal_tz = edit.user_locale.timezone,
      .activity_turn = edit.on_date,
  });
}

// `ImageEditResponse`.
std::string body_of(const Edit& edit, const Composed& composed, const StoredTurn& turn) {
  const std::optional<std::string> reply = turn.text ? turn.text->reply : std::nullopt;
  const std::optional<std::string> instruction_id =
      turn.instruction_id ? std::optional(turn.instruction_id->to_string()) : std::nullopt;
  StructWriter w;
  w.begin_object()
      .field("message_id")
      .value(turn.message_id.to_string())
      .field("edit_of")
      .value(edit.source.id.to_string())
      .field("composed_prompt")
      .value(core::base64::encode(composed.prompt, core::base64::STANDARD))
      .field("image_ref")
      .value("previous")
      .skip_if(!edit.aspect_ratio)
      .field("aspect_ratio")
      .value(edit.aspect_ratio)
      .skip_if(!composed.outcome.caption)
      .field("caption")
      .value(composed.outcome.caption)
      .skip_if(!instruction_id)
      .field("instruction_message_id")
      .value(instruction_id)
      .field("action_type")
      .value(reply ? "reply_text_image" : "reply_image")
      .skip_if(!reply)
      .field("reply_text")
      .value(reply)
      .end_object();
  return std::move(w).text();
}

asio::awaitable<http::Response> edit_image(AppState state, http::Request request) {
  const auto ids = http::path_uuids(request, "session_id", "message_id");
  if (!ids) {
    co_return http::rejection_response(ids.error());
  }
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  const auto body = co_await http::json_body(request);
  if (!body) {
    co_return http::rejection_response(body.error());
  }
  auto req = http::decode_json(*body, read_image_edit_request);
  if (!req) {
    co_return http::rejection_response(req.error());
  }
  auto allowed = co_await checked(std::move(state), request.head, ids->first, ids->second,
                                  caller_of(request), std::move(*req));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!allowed) {
    co_return into_response(allowed.error());
  }
  const auto edit = std::make_shared<const Edit>(std::move(*allowed));
  const auto composed = co_await compose(edit);
  if (!composed) {
    co_return into_response(composed.error());
  }
  const pipeline::ComposeOutcome& outcome = composed->outcome;
  core::Value metadata = core::Value::object();
  metadata["image"] = pipeline::build_delegated_image_marker({
      .subject = outcome.prompt,
      .image_ref = core::ImageRef::Previous,
      .caption = outcome.caption,
      .aspect_ratio = edit->aspect_ratio,
      .compose_variant = outcome.variant,
      .compose_model = outcome.model,
      .compose_generation_id = outcome.generation_id,
      .compose_event_id = composed->event_id,
      .edit_of = edit->source.id,
  });
  const auto stored =
      co_await store_turn(edit, pipeline::new_ulid(), outcome.caption, std::move(metadata));
  throw_if_cancelled(co_await asio::this_coro::cancellation_state);
  if (!stored) {
    co_return into_response(AppError::sqlx(stored.error()));
  }
  const auto executor = co_await asio::this_coro::executor;
  if (auto left = aftermath(*edit, *stored, outcome.caption)) {
    spawn(executor, std::move(*left));
  }
  co_return http::json_response(200, body_of(*edit, *composed, *stored));
}

} // namespace

asio::awaitable<std::expected<ImageTurn, AppError>>
image_turn(AppState state, core::Uuid session_id, core::Uuid message_id, core::Uuid user_id) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto session = co_await require_session_for_user(state, session_id, user_id);
  if (!session) {
    co_return std::unexpected(std::move(session.error()));
  }
  if (session->channel == "group") {
    co_return std::unexpected(AppError::conflict("wrong_channel"));
  }
  auto message = co_await chat::message_by_id_in_session(state.pool, session_id, message_id);
  if (!message) {
    co_return std::unexpected(AppError::sqlx(message.error()));
  }
  if (!*message) {
    co_return std::unexpected(AppError::not_found("no such message"));
  }
  const std::optional<core::Value>& metadata = (*message)->metadata;
  if (!metadata || !metadata->is_object() || !metadata->contains("image")) {
    co_return std::unexpected(AppError::conflict("not an image turn"));
  }
  core::Value marker = metadata->at("image");
  co_return ImageTurn{
      .session = std::move(*session),
      .message = std::move(**message),
      .marker = std::move(marker),
  };
}

void image_edit(http::Router& router, const AppState& state) {
  router.add(
      boost::beast::http::verb::post,
      "/v2/comp/session/{session_id}/message/{message_id}/image/edit",
      [state](http::Request request) { return edit_image(state, std::move(request)); },
      authenticated(state));
}

} // namespace eros::server::routes
