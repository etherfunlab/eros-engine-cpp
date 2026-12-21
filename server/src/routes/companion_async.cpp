// SPDX-License-Identifier: MIT
#include "routes/companion_async.hpp"

#include "eros/core/json.hpp"
#include "eros/core/scope.hpp"
#include "eros/core/text.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eros::server::holiday {

namespace {

// The longest raw locale value kept: anything longer is not a time zone or an ISO code.
constexpr std::size_t MAX_RAW_LEN = 64;

} // namespace

std::optional<std::string> bounded_raw(const std::optional<std::string>& value) {
  if (!value) {
    return std::nullopt;
  }
  const std::string_view trimmed = core::trim(*value);
  if (trimmed.empty() || trimmed.size() > MAX_RAW_LEN) {
    return std::nullopt;
  }
  return std::string{trimmed};
}

} // namespace eros::server::holiday

namespace eros::server::routes {

namespace {

template <class T, class Write> core::Value or_null(const std::optional<T>& value, Write write) {
  return value ? write(*value) : core::Value(nullptr);
}

core::Value text(const std::string& s) { return s; }

} // namespace

core::Value to_value(const QueuedTurnParams& params) {
  core::Value out = core::Value::object();
  out["tier"] = or_null(params.tier, text);
  out["memory_scope"] = or_null(params.memory_scope, [](core::MemoryScope scope) {
    core::Json j;
    to_json(j, scope);
    return core::Value(j.get<std::string>());
  });
  out["affinity_scope"] =
      or_null(params.affinity_scope, [](const AffinityScopeDto& v) { return to_value(v); });
  out["prompt_traits"] =
      or_null(params.prompt_traits, [](const std::vector<PromptTraitDto>& traits) {
        core::Value list = core::Value::array();
        for (const PromptTraitDto& trait : traits) {
          list.push_back(to_value(trait));
        }
        return list;
      });
  out["audit"] = or_null(params.audit, [](const LlmAuditDto& v) { return to_value(v); });
  out["image_url"] = or_null(params.image_url, text);
  out["image"] = or_null(params.image, [](const ImageReplyParams& v) { return to_value(v); });
  out["reply_to_message_id"] = or_null(params.reply_to_message_id,
                                       [](const core::Uuid& id) { return text(id.to_string()); });
  out["user_timezone"] = or_null(params.user_timezone, text);
  out["user_country"] = or_null(params.user_country, text);
  out["user_region"] = or_null(params.user_region, text);
  if (params.user_gender) {
    out["user_gender"] = to_value(*params.user_gender);
  }
  out["action"] = or_null(params.action, [](const UserActionDto& v) { return to_value(v); });
  if (params.outfit) {
    out["outfit"] = *params.outfit;
  }
  if (params.byok) {
    out["byok"] = byok::to_value(*params.byok);
  }
  return out;
}

} // namespace eros::server::routes
