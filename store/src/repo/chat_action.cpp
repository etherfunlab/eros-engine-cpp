// SPDX-License-Identifier: MIT
#include "eros/store/repo/chat_action.hpp"

#include "eros/core/json.hpp"
#include "eros/core/relationship.hpp"
#include "eros/core/time.hpp"
#include "eros/core/types_fwd.hpp"
#include "eros/core/tz.hpp"
#include "eros/core/uuid.hpp"
#include "eros/store/connection.hpp"
#include "eros/store/error.hpp"
#include "eros/store/pool.hpp"
#include "eros/store/query.hpp"
#include "eros/store/repo/affinity.hpp"
#include "eros/store/repo/events.hpp"
#include "eros/store/repo/journal.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <optional>
#include <utility>

namespace eros::store::repo::chat {

namespace asio = boost::asio;

asio::awaitable<std::expected<bool, Error>>
set_action_response(Pool pool, core::Uuid user_message_id, core::ActionResponse response,
                    core::Uuid instance_id, std::optional<core::tz::Zone> journal_tz,
                    std::optional<events::NewEvent> place,
                    std::optional<ActionStatusAsk> relationship) {
  // The analyzer does not model the coroutine frame, so Boost's awaitable machinery reads as
  // uninitialised to it. NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
  auto connection = co_await pool.acquire();
  if (!connection) {
    co_return std::unexpected(std::move(connection.error()));
  }
  // An error past `begin` returns the connection inside the transaction: the pool closes it and
  // the server rolls the transaction back.
  auto begun = co_await begin(**connection);
  if (!begun) {
    co_return std::unexpected(std::move(begun.error()));
  }
  const bool accepted = response == core::ActionResponse::Accept;
  // First, as it takes the instance's lock.
  if (accepted && place) {
    auto placed =
        co_await events::place_together_in_tx(**connection, std::move(*place), user_message_id);
    if (!placed) {
      co_return std::unexpected(std::move(placed.error()));
    }
  }
  // After the instance's lock, as everywhere: then the affinity row's.
  bool chem_fell = false;
  if (relationship) {
    auto from =
        co_await affinity::relationship_for_update_in_tx(**connection, relationship->session_id);
    if (!from) {
      co_return std::unexpected(std::move(from.error()));
    }
    const std::optional<core::Relationship> to =
        *from ? core::settle(relationship->ask, **from, accepted, core::utc_now()) : std::nullopt;
    if (to) {
      auto written = co_await affinity::write_relationship_in_tx(
          **connection, relationship->session_id, **from, *to,
          affinity::RelationshipCause{
              .value = affinity::RelationshipCause::UserMessage{.message_id = user_message_id},
          },
          relationship->tuning);
      if (!written) {
        co_return std::unexpected(std::move(written.error()));
      }
      chem_fell = written->chem_fell;
    }
  }
  auto stored =
      co_await query(
          "WITH upd AS ( UPDATE engine.chat_messages SET metadata = jsonb_set(metadata, "
          "'{action,response}', to_jsonb($2::text)) WHERE id = $1 AND metadata ? 'action' "
          "RETURNING id, session_id, metadata -> 'action' AS a ), ins AS ( INSERT INTO "
          "engine.persona_instance_items (instance_id, kind, name, source, user_message_id) "
          "SELECT s.instance_id, upd.a ->> 'kind', upd.a ->> 'name', 'gift', upd.id FROM upd "
          "JOIN engine.chat_sessions s ON s.id = upd.session_id WHERE $2::text = 'accept' AND "
          "upd.a ->> 'type' = 'gift' AND s.instance_id IS NOT NULL AND upd.a ->> 'kind' IN "
          "('item', 'clothing') AND COALESCE(upd.a ->> 'name', '') <> '' ON CONFLICT "
          "(user_message_id) WHERE user_message_id IS NOT NULL DO NOTHING ) DELETE FROM "
          "engine.persona_instance_items i USING upd WHERE $2::text = 'refuse' AND upd.a ->> "
          "'type' = 'gift' AND i.user_message_id = upd.id")
          .bind(user_message_id)
          .bind(core::as_str(response))
          .execute(**connection);
  if (!stored) {
    co_return std::unexpected(std::move(stored.error()));
  }
  if (accepted) {
    auto action = co_await query_scalar<std::optional<core::Value>>(
                      "SELECT metadata -> 'action' FROM engine.chat_messages WHERE id = $1")
                      .bind(user_message_id)
                      .fetch_optional(**connection);
    if (!action) {
      co_return std::unexpected(std::move(action.error()));
    }
    const core::NaiveDate on = journal::local_date(core::utc_now(), journal_tz);
    if (*action && **action) {
      auto moment =
          journal::accepted_moment(std::move(***action), instance_id, user_message_id, on);
      if (moment) {
        auto noted = co_await journal::insert_journal(**connection, std::move(*moment));
        if (!noted) {
          co_return std::unexpected(std::move(noted.error()));
        }
      }
    }
  }
  auto committed = co_await commit(**connection);
  if (!committed) {
    co_return std::unexpected(std::move(committed.error()));
  }
  co_return chem_fell;
}

} // namespace eros::store::repo::chat
