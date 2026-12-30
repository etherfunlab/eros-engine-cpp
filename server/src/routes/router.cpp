// SPDX-License-Identifier: MIT
#include "routes/router.hpp"

#include "auth/middleware.hpp"
#include "routes/activities.hpp"
#include "routes/bff_affinity.hpp"
#include "routes/bff_companion.hpp"
#include "routes/byoc_routes.hpp"
#include "routes/companion.hpp"
#include "routes/companion_async.hpp"
#include "routes/companion_stream.hpp"
#include "routes/genomes.hpp"
#include "routes/group.hpp"
#include "routes/health.hpp"
#include "routes/image_edit.hpp"
#include "routes/insight.hpp"
#include "routes/persona.hpp"
#include "routes/persona_items.hpp"
#include "routes/reaction.hpp"
#include "routes/session_effects.hpp"
#include "routes/speech.hpp"
#include "routes/svc.hpp"
#include "routes/user_rows.hpp"
#include "routes/video_compose.hpp"
#include "routes/voice.hpp"
#include "routes/world_town.hpp"

namespace eros::server::routes {

http::Router router(const AppState& state) {
  http::Router router;
  health(router);
  companion(router, state);
  companion_async(router, state);
  companion_stream(router, state);
  speech(router, state);
  voice(router, state);
  session_effects(router, state);
  activities(router, state);
  world_town(router, state);
  persona(router, state);
  image_edit(router, state);
  video_compose(router, state);
  byoc(router, state);
  group(router, state);
  svc(router, state);
  genomes(router, state);
  bff_companion(router, state);
  bff_affinity(router, state);
  insight(router, state);
  persona_items(router, state);
  user_rows(router, state);
  reaction(router, state);
  return router;
}

http::Layers authenticated(const AppState& state) {
  return {auth::require_caller_secret(state.config), auth::require_auth(state.auth)};
}

} // namespace eros::server::routes
