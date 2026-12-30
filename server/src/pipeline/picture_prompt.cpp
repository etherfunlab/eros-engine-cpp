// SPDX-License-Identifier: MIT
#include "pipeline/picture_prompt.hpp"

#include "abort_on_drop.hpp"
#include "app_state.hpp"
#include "log.hpp"
#include "pipeline/frames.hpp"
#include "pipeline/image_compose.hpp"
#include "pipeline/scene.hpp"
#include "pipeline/turn.hpp"
#include "pipeline/wardrobe.hpp"
#include "routes/companion_stream.hpp"
#include "routes/views.hpp"

#include "eros/core/json.hpp"
#include "eros/core/text.hpp"
#include "eros/core/types.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/llm/model_config.hpp"
#include "eros/store/repo/image_events.hpp"
#include "eros/store/repo/scene_state.hpp"

#include <boost/asio/awaitable.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace eros::server::pipeline {

namespace asio = boost::asio;

namespace {

using log::kTarget;

constexpr std::string_view COMPOSE_TASK = "chat_image_prompt_compose";

bool blank(std::string_view text) { return core::trim(text).empty(); }

// The `wear` of the picture's row: the accepted ask's, else the outfit's she keeps into the water,
// else that of the stored outfit an accessory goes over.
std::optional<std::string> wear_of(const turn::TurnFacts& facts) {
  if (facts.asked) {
    return std::string(facts.asked->wear);
  }
  if (facts.inherited) {
    return facts.inherited;
  }
  const auto base = facts.accessory_base();
  return base ? base->wear : std::nullopt;
}

// The slots of the picture in `clothing`, as given.
ComposeSlots slots_of(const PictureAsk& ask, const std::optional<std::string>& clothing) {
  const turn::TurnFacts& facts = ask.facts;
  ImageTurnInputs inputs = resolve_image_turn_inputs(ask.plan, ask.image);
  ComposeSlots out{
      .recent_scene = std::string(facts.picture_scene(ask.scene)),
      .latest_user_msg = facts.user_line(),
      .style = inputs.style,
      .aspect_ratio = std::move(inputs.aspect_ratio),
      .clothing = clothing,
      .body_state = facts.body_state,
      .current_state = facts.picture_state(),
      .place = facts.event_lines.scene,
      .last_place = facts.picture_last_scene(),
      .intimacy = facts.intimacy,
      .companion = ask.companion,
  };
  if (facts.partner_gender) {
    out.partner_gender = std::string(*facts.partner_gender);
  }
  return out;
}

} // namespace

ImageTurnInputs resolve_image_turn_inputs(const core::ActionPlan& plan,
                                          const std::optional<routes::ImageReplyParams>& image) {
  ImageTurnInputs out;
  if (image && image->style) {
    out.style = *image->style;
  }
  if (plan.aspect_ratio && !blank(*plan.aspect_ratio)) {
    out.aspect_ratio = plan.aspect_ratio;
  } else if (image && image->aspect_ratio && !blank(*image->aspect_ratio)) {
    out.aspect_ratio = image->aspect_ratio;
  }
  return out;
}

std::string_view compose_source(core::ActionType action) {
  if (action == core::ActionType::ReplyImage) {
    return "chat_reply_image";
  }
  if (action != core::ActionType::ReplyTextImage) {
    log::warn(kTarget, "image-compose: unexpected action_type for a delegated image turn; "
                       "labelling source as chat_reply_text_image");
  }
  return "chat_reply_text_image";
}

DelegatedImageMarker
DelegatedImagePrompt::marker(core::ImageRef image_ref,
                             std::optional<routes::ImageCompanion> companion) const {
  return {
      .subject = subject,
      .image_ref = image_ref,
      .caption = caption,
      .aspect_ratio = aspect_ratio,
      .compose_variant = compose_variant,
      .compose_model = compose_model,
      .compose_generation_id = compose_generation_id,
      .compose_event_id = compose_event_id,
      .companion = companion,
  };
}

asio::awaitable<DelegatedImagePrompt> build_delegated_image_prompt(AppState state, PictureAsk ask) {
  const turn::TurnFacts& facts = ask.facts;
  std::optional<llm::model_config::ResolvedWardrobe> steward;
  if (facts.needs_steward(ask.plan)) {
    steward = state.model_config->resolve_wardrobe();
  }
  std::optional<wardrobe::Dressed> dressed;
  if (steward) {
    // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
    // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
    dressed = co_await wardrobe::dress(state, std::move(*steward), ask.persona, ask.session_id,
                                       facts, std::string(facts.picture_scene(ask.scene)));
  }
  std::optional<std::string_view> answer;
  if (dressed && dressed->clothing) {
    answer = *dressed->clothing;
  }
  const std::optional<turn::Outfit> worn = facts.dressed(ask.plan, answer);
  std::optional<std::string> clothing;
  // Who dressed her; none for a blank line, which the payload writes as `（无）`.
  std::optional<std::string> clothing_source;
  if (worn) {
    clothing = worn->clothing;
    if (!blank(worn->clothing)) {
      clothing_source = std::string(worn->by);
    }
  }

  ComposeSlots slots = slots_of(ask, facts.shown_clothing(clothing));
  std::optional<std::string_view> variant;
  if (ask.image && ask.image->prompt_variant) {
    variant = *ask.image->prompt_variant;
  }
  auto composer = state.model_config->resolve_image_prompt_compose(variant);
  const bool composer_configured = composer.has_value();
  ComposeRun run;
  if (composer) {
    run = co_await run_image_prompt_compose(state, ask.session_id, std::move(*composer),
                                            render_compose_payload(ask.persona, slots),
                                            std::string(COMPOSE_TASK));
  }

  DelegatedImagePrompt out;
  out.aspect_ratio = slots.aspect_ratio;
  std::string status = "ok";
  if (run.outcome) {
    out.subject = std::move(run.outcome->prompt);
    out.caption = std::move(run.outcome->caption);
    out.compose_variant = std::move(run.outcome->variant);
    out.compose_model = std::move(run.outcome->model);
    out.compose_generation_id = std::move(run.outcome->generation_id);
  } else {
    status = composer_configured ? "exhausted" : "not_configured";
    log::warn(kTarget,
              std::format("image-compose: no subject produced this turn; falling back to a generic "
                          "persona-portrait prompt ({}) composer_configured={}",
                          composer_configured
                              ? "composer chain failed — see the preceding image-compose warn for "
                                "the model and reason"
                              : "no [tasks.chat_image_prompt_compose] configured",
                          composer_configured));
  }
  out.composed_prompt = compose_image_prompt(slots.style, ask.persona, out.subject);

  // The row records her clothing itself, not how it is shown.
  slots.clothing = clothing;
  core::Value inputs = compose_inputs_json(ask.persona, slots);
  if (clothing_source) {
    inputs["clothing_source"] = *clothing_source;
  }
  const std::optional<std::string> wear = wear_of(facts);
  if (wear) {
    inputs["wear"] = *wear;
  }
  if (facts.accessory) {
    inputs["accessory"] = core::as_str(*facts.accessory);
  }
  if (dressed) {
    inputs["wardrobe"] = std::move(dressed->audit);
    out.failures = std::move(dressed->failures);
  }
  out.failures.insert(out.failures.end(), run.failures.begin(), run.failures.end());
  const SplitFailures split = split_failures(out.failures);
  store::repo::image_events::ImageComposeEventInsert event{
      .source = std::string(ask.source),
      .user_id = ask.user_id,
      .instance_id = ask.persona.instance.id,
      .session_id = ask.session_id,
      .status = std::move(status),
      .inputs = std::move(inputs),
      .caption = out.caption,
      .composed_prompt = out.composed_prompt,
      .variant = out.compose_variant,
      .generation_id =
          out.compose_generation_id ? out.compose_generation_id : run.last_generation_id,
      .attempts = run.attempts,
      .last_failure = run.last_failure,
      .llm_attempts = column_of(split.llm_attempts),
      .gateway_errors = column_of(split.gateway_errors),
  };
  if (!out.subject.empty()) {
    event.subject = out.subject;
  }
  out.compose_event_id = co_await record_compose_event(state.pool, std::move(event));

  // The paid call's row first, then her outfit with the same values: a picture with a `wear`, its
  // clothing empty or not, or one the plan or the steward dressed. The engine's clothing for an
  // event goes over her outfit and leaves it as it is.
  if (wear || (clothing_source && clothing_source != wardrobe::BY_ENGINE)) {
    store::repo::scene_state::OutfitWrite outfit{
        .clothing = clothing ? std::string(core::trim(*clothing)) : std::string{},
        .source = clothing_source,
        .wear = wear,
    };
    co_await scene::keep_outfit(state, facts.home_session.value_or(ask.session_id),
                                ask.persona.instance.id, std::move(outfit), facts.driving_message);
  }
  co_return out;
}

asio::awaitable<DelegatedImagePrompt> join_picture(AbortOnDrop<DelegatedImagePrompt>* early,
                                                   AppState state, PictureAsk ask) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto picture = co_await early->join();
  if (picture) {
    co_return std::move(*picture);
  }
  log::warn(kTarget, std::format("image-compose task failed: {}", message_of(picture.error())));
  co_return co_await build_delegated_image_prompt(std::move(state), std::move(ask));
}

} // namespace eros::server::pipeline
