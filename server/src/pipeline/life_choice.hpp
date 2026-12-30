// SPDX-License-Identifier: MIT
#pragma once

// Upstream's `pipeline/life_choice.rs`: the choices the persona puts to the user, when a judged
// turn starts or ends a cold war, and the growth scale of one.

#include "app_state.hpp"
#include "error.hpp"

#include "eros/core/persona.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/life_choices.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace eros::server::pipeline::life_choice {

using store::repo::affinity::JudgedEndpoints;
using store::repo::life_choices::LifeChoiceKind;

// The scale on every positive line delta committed in the session: 0.5 while its cold war is on,
// else 1. A read that fails gives 1.
boost::asio::awaitable<double> growth_scale_for(store::Pool pool, core::Uuid session_id);

// An ordinary message answers the choice that was pending when it was sent: the choice settles as
// `ignored`, unless she is apart from the user or another answer came first. True when it did.
boost::asio::awaitable<std::expected<bool, AppError>>
convert_ignored_ask(AppState state, core::Uuid session_id, core::Uuid instance_id,
                    core::Uuid user_message_id);

// After a judged turn's affinity is written: starts or ends a cold war, then puts to the user each
// choice the relationship calls for, in upstream's order. Every failure is logged and swallowed.
//
// Her words come through the proactive path, which is stage 5's: an ask that is due is logged as
// not sent, and writes nothing.
boost::asio::awaitable<void> maybe_ask(AppState state, core::Uuid session_id, core::Uuid user_id,
                                       core::Uuid instance_id, core::CompanionPersona persona);

// The rules of the asks. `endpoints` are judged turns, newest first.

// Whether a police event ends in an arrest: one in three, fixed by its id.
bool arrested(const core::Uuid& police_event);

// The romantic kind the pair qualifies for, `propose` before her sleep ask.
std::optional<LifeChoiceKind> romantic_kind(std::uint8_t chem_tier, std::uint8_t bond_tier,
                                            core::RelationshipStatus status,
                                            std::span<const JudgedEndpoints> endpoints,
                                            bool settled_sleep, bool settled_fall_asleep,
                                            bool propose_cooling, std::optional<bool> avoidant);

bool bathe_qualifies(std::uint8_t chem_tier, std::optional<bool> hygienic,
                     std::span<const JudgedEndpoints> endpoints);
bool travel_qualifies(std::uint8_t bond_tier, std::span<const JudgedEndpoints> endpoints);
bool eat_together_qualifies(std::uint8_t bond_tier, std::span<const JudgedEndpoints> endpoints);
bool formal_dinner_qualifies(std::uint8_t chem_tier, std::span<const JudgedEndpoints> endpoints);

// Whether she asks `kind`, one of the two meals, at `local_hour` on her clock.
bool meal_hours_open(LifeChoiceKind kind, int local_hour);

// The hour of `now` on her clock: in her own time zone, else the user's, else Singapore's.
int local_hour(std::optional<std::string_view> persona_tz, std::optional<std::string_view> user_tz,
               core::Timestamp now);

} // namespace eros::server::pipeline::life_choice
