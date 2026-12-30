# Stage 5: the rest of the server — design

Stage 5 of [the overall design](2026-12-13-eros-engine-cpp-0-1-design.md). Stage 4 gives the HTTP server, authentication, one plain text turn with its post-processing, and the differential rig. This stage ports everything else, so that every operation in upstream's `openapi.json`, every subcommand and every background sweeper behaves as eros-engine does at the tag in `UPSTREAM`.

Done when the coverage bar of the overall design is met: every operation has at least one rig scenario, every action the judge can choose is reached, every sweeper runs at least once, and the rig reports no difference.

## Scope

| Area | What it holds |
|---|---|
| Turn | The judge and the ghost arm, tones, needs, user actions, outfits, dates, scenes and wardrobe, pictures, vision, input and output filters, product answers, holidays and the user's locale, the queue worker and `message/async` |
| Sessions | `open`, `events`, `effects`, `activities`, `life-choices`, reactions, `read`, `image-request` |
| Background | Insight, fact and profile chains, the relationship scan, world, stories, the town and its routes, proactive messages with the words of her asks and of a cold war, `backfill-dreaming` |
| Data | History, sessions, profiles, `/bff/v1`, `/svc/v1`, facts, memories, insights, items, BYOC, `/docs` |
| Media and groups | Voice, speech, image compose and edit, the video prompt job, group chat |
| BYOK | The per-turn client and its hop chain |

Upstream has no audio, transcription, image-drawing or video provider client: every provider call is a chat completion or an embedding, so `llm` gains nothing but wiring.

## Decisions

- **Shared code is built once.** `reasoning_call`, the picture composer, `parse_llm_json`, the decision and image event repositories, the views in `dto`, and the interval helper each have one owning task; the others wait for it or follow it.
- **A departed client cancels what upstream cancels.** Upstream drops the response body or the handler future when the client goes. For voice, speech, the composer and the non-streamed media handlers that aborts the provider call, skips the writes that follow and frees the slot. The server therefore watches the socket while a handler runs or a stream is open, and gives a producer a cancellation signal. Chat turns, group sends and the video job are detached in upstream and finish.
- **BYOK.** The per-turn client is built with `llm`'s `byok::build_http`, which already checks every resolved address, follows no redirect and uses no proxy. It never shares the platform client's connections. No other client may send a request to an address a user supplied.
- **Holidays.** `tools/holiday-golden/` runs the crates upstream's lock pins (`tyme4rs`, `py-holidays-rs`, `iso-rs`) and writes a packed table for the years they cover, with goldens. The table's licences go into `NOTICE`.
- **`cron`.** The grammar of the `cron` crate's 0.12.1 release, with its search rules: a local time that a transition skips or repeats does not fire.
- **Query strings.** One extractor with the error texts of axum's `Query` over serde_urlencoded, pinned by a `query` area in `tools/json-golden`.
- **`/docs`** serves utoipa-scalar's page with the carried document reduced to the mounted paths and the schemas they reach.
- **Status 204** carries no `content-length`, as hyper sends it.

## Equivalence

The rig is the main check. Each task that adds an operation, an action or a sweeper adds its scenario, with the rows it needs seeded through SQL so that both servers start from the same state.

- **Sweepers** tick at boot in upstream, so a sweeper scenario seeds its rows first, starts the server with that sweeper alone switched on, and waits on the database. The town's 30-second tick is a constant.
- **Dice.** A scenario fixes what configuration can fix. Where a chance is fixed in upstream's code, its persona avoids the trait that enables it. Where neither is possible the comparison accepts exactly the outcomes upstream can produce, and a unit test with a scripted generator covers the draw order.
- **Concurrency, transactions and lifetimes** are what the rig cannot see. Those parts get tests of their own and a review.

## Order

1. The stores, prompt texts, tables and HTTP groundwork, which depend on nothing.
2. The judge, filters, scenes, insight chains, world, data routes and shared media code.
3. The turn's wiring, voice, speech, media routes, the relationship scan and the queue worker.
4. Proactive messages, dates, session routes and group chat.
