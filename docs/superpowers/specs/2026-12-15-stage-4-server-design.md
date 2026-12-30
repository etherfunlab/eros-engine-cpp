# Stage 4: the server, one chat turn, and the differential rig

## Intent

Stage 4 makes `eros-engine-cpp serve` answer one chat turn the way upstream's server does, and builds the rig that proves it. A client starts a chat with a seeded persona, sends a text message, and reads the reply as server-sent events. Behind that reply sit the prompt, the streamed model call, the background work that settles affinity and memory, and every row those steps write. Upstream is eros-engine at the tag in `UPSTREAM`, served by axum 0.8.9 with serde_json 1.0.151.

Done when, as the overall spec puts it: the text-reply scenario matches the oracle, and JSON text is read and written as serde_json does.

The stage also lays the ground stage 5 builds on: the HTTP server, the router, authentication, configuration, logging, the JSON layer every handler uses, time zones, and the rig that every later scenario runs in.

## Scope

**In:**

- **JSON:** serde_json-exact reading and writing in `core`, serde's typed decoding errors with serde_path_to_error's paths, and axum's JSON rejections.
- **Time zones:** chrono-tz's data and rules in `core`, as a table generated from upstream's chrono-tz version.
- **The executable:** `.env` loading, the `serve` start-up sequence, `seed-personas`, `print-openapi`, logging, and the subcommand dispatch with upstream's usage text and exit codes.
- **HTTP:** the listener, the router, authentication, the error shapes, extractor rejections, SSE, and `/healthz`.
- **The chat turn:**
  - `POST /comp/chat/start`;
  - `POST /comp/chat/{session_id}/message/stream`, with the replay of a settled turn;
  - the turn pipeline on a plain text message, and the post-processing it spawns;
  - the store repository functions they call.
- **Carried files:** `examples/personas/` and `crates/eros-engine-server/openapi.json`, from upstream at the pinned tag.
- **The differential rig:** the fake provider's chat, streaming and embedding answers, two databases, the upstream image, a scenario driver, normalisation and comparison, and a CI job on Linux.

**Moved to stage 5:** every other route, and every pipeline a plain text turn does not reach. Examples are the ghost and PDE judge branches, world and stories context, insight extraction, scenes, voice, vision, group chat, BYOK and BYOC, and the background sweepers. Stage 5 brings each of these in with its first scenario.

A build from this stage is not a release candidate. Upstream's example configuration switches on pipelines that stage 5 ports, so the rig runs both servers on a reduced configuration (see "The rig").

## JSON

### One implementation, in `core`

- **The stage 2 reader and writer move into `core`, with their goldens.** These are `llm/src/serde_json_reader.*`, `serde_json_writer.*` and the `{:?}` escaping. The library and the server then use one implementation.
- **Already exact:**
  - every reading hazard the overall spec lists;
  - serde_json's error texts and positions;
  - the float fast path, which is not correctly rounded;
  - zmij's float layout;
  - Rust 1.98.1's `{:?}` escaping.
- **The in-memory tree stays as it is.** nlohmann's JSON stays as the value type. Its own text functions (`dump`, `parse`) are not used on any path a client, a provider or the database can observe. A repository check fails the build when they appear outside tests.
- **Remaining nlohmann text paths now go through the core reader and writer:**
  - the judge-verdict parser in `core`;
  - the jsonb codec in `store`. Its text comes from the core writer, and its decode errors carry serde_json's text.
- **Object key order:**
  - a `Value` object writes its keys in byte order, because upstream builds serde_json without `preserve_order`;
  - a derived struct writes its fields in declaration order.
- **The `raw_value` key rule.** Cargo turns serde_json's `raw_value` feature on for every crate in upstream's executable, so every JSON reader in the C++ executable applies its key rule. That covers the library's provider readers too. The library's own goldens keep testing it with the rule off, as the crate alone builds.

### What the server adds

- **Typed decoding.** Request bodies are read in serde's order of checks, so the first error in the document is the one reported, in serde's words:
  - unknown fields where a DTO denies them;
  - missing and duplicate fields;
  - invalid types and values;
  - unknown variants.
- **Paths.** serde_path_to_error's path stack and its `{path}: ` prefix rules, for the handlers that use them.
- **axum's rejections:**

  | Case | Status | Body |
  |---|---|---|
  | Missing or wrong JSON content type | 415 | The fixed text |
  | Syntax error | 400 | Plain text: axum's prefix, then the inner serde_json message with its line and column |
  | Data error | 422 | Same as 400 |
  | Body over the 2 MiB default | 413 | |
  | Path parameter that is not a UUID | 400 | `Invalid URL: …` with the uuid crate's error text |

- **A pretty writer** for the `to_string_pretty` sites whose output reaches a prompt.
- **A struct writer** for derived output:
  - field order;
  - `skip_serializing_if`;
  - `Option` as `null`;
  - NaN as `null`;
  - the enum representations the census of upstream's attributes finds.

### Pinned by a generator

`tools/json-golden` is a Rust generator in the shape of `tools/llm-golden`, pinned to upstream's `Cargo.lock` versions:
- serde_json 1.0.151, with and without `raw_value`;
- serde 1.0.229;
- zmij 1.0.23;
- serde_path_to_error 0.1.20;
- axum 0.8.9, for its rejection texts;
- uuid 1.26.1.

It writes goldens for:
- reading arbitrary bytes, from cases plus a seeded mutation sweep;
- typed reading through probe structs written in the generator, one for each derive pattern upstream's request DTOs use (plain fields, `Option`, `default`, `rename_all`, `deny_unknown_fields`, the enum representations), so serde's mechanics are pinned. Upstream's server crate has no library target, so its DTOs cannot be imported, and copying them would bring AGPL source into the tree. The two stage 4 DTOs themselves are pinned by the rig, which sends both servers a corpus of malformed bodies;
- float writing, from seeded and edge sets, and every `f32`;
- value and struct writing;
- the pretty writer;
- uuid parse errors.

Large sweeps are compared by seed and digest, not by checked-in files. The C++ side compares bytes.

## Time zones

- **Source.** Upstream renders local time through chrono-tz 0.10.4: the persona's clock, the user's time zone, local dates for journal rows, and anniversary and birthday lines. The port reads a table that a Rust generator writes from that crate, so both sides use the same release of the time-zone database. The generator joins the pin check.
- **Behaviour.** For every zone name chrono-tz accepts, the port gives the same UTC offset and abbreviation at every instant the generator samples. That covers every transition in the table and the rule beyond its last one. A name chrono-tz refuses, the port refuses too, with the same error text where upstream shows it.
- **What `core` gains.** Local date and time, weekday and offset for a zone and an instant. The prompt's day-period words and weekday names stay in upstream's prompt code, ported with it.

## The executable

- **`.env`.** Every subcommand loads `.env` first, as dotenvy 0.15.7 does, before any other step:
  - it searches the current directory and its parents;
  - it never overrides a variable that is already set;
  - it follows dotenvy's quoting, escapes, `export` prefix, comments and substitution;
  - every error is ignored, as upstream's `let _ = dotenvy::dotenv();` ignores it: a file that fails to parse leaves the variables it set before the failure, as dotenvy leaves them.

  Loading `.env` happens before `clear_libpq_environment` and before any thread starts. The process-environment rules of stage 3 (PG* variables taken out of the process once read) then apply to the result.
- **Subcommands.** `serve`, `migrate`, `seed-personas [dir]` and `print-openapi`, with upstream's exit codes. The usage line is upstream's, word for word, `backfill-dreaming` and its options included, except that it names the program `eros-engine-cpp` and adds `--version`, as the overall spec's identity difference allows. Boot errors print anyhow's rendering and exit 1; an unknown subcommand prints `unknown subcommand: <arg>` and the usage line to stderr and exits 2. `backfill-dreaming` answers as an unknown subcommand until stage 5 ports it.
- **`serve`.** It runs upstream's start-up steps in upstream's order:
  - configuration from the environment, with upstream's variable names, defaults and boot errors;
  - the pool, built from parsed options so the stage 3 environment rules hold;
  - authentication;
  - the model configuration and its ordered boot checks;
  - the background tasks;
  - the bind address.

  Each background sweeper keeps its `*_DISABLED` switch. Stage 4 ports none of their bodies, so with its switch off a sweeper does nothing, and with its switch on it logs once that it is not yet available. The rig switches all of them off.
- **No graceful shutdown.** SIGTERM and SIGINT end `serve` at once, as they end upstream. The stage 3 rule still applies: PEM temporary files are removed and the signal is re-raised.
- **`seed-personas`.** It reads persona TOML files and upserts genomes by name, as `PersonaRepo::upsert_genome` does. The image's default directory holds the carried personas.
- **`print-openapi`.** It prints the carried `openapi.json` with `info.title`, `info.version` and `info.license` replaced, as the overall spec's identity difference says.
- **Logging.**
  - Format: tracing-subscriber's default, without ANSI colour, on stdout.
  - Filter: `RUST_LOG`, read for its level and target directives.
  - Messages: upstream's wording where a log line is ported.

  Logs are not compared, so fidelity beyond format and wording is not required. The stage 3 carries land here: the collapse's `migration history folded onto the baseline` line, with its row count.

## HTTP

- **Runtime.** One `io_context` run by a pool of threads sized by hardware concurrency. HTTP/1.1 with keep-alive, from Boost.Beast.
- **Router.**
  - **Only the routes this stage ports are registered.** Stage 5 adds the rest.
  - **Unknown path:** 404, with an empty body.
  - **Wrong method:** 405, with an empty body and an `allow` header listing the route's methods, `HEAD` included where axum adds it.
  - **Authenticated routes:** authentication runs before the method check, so a wrong method without credentials answers 401 or 403. It still carries the `allow` header.
- **Absent layers.** As upstream, there is no CORS layer, no compression, no request id and no timeout layer.
- **Authentication.**
  - **Bearer tokens** are verified the way upstream configures jsonwebtoken:
    - HS256 with `SUPABASE_JWT_SECRET`;
    - or keys from a JWKS fetched once at boot from `SUPABASE_URL` or `SUPABASE_JWKS_URL`, for RS256, ES256 and EdDSA;
    - audience not checked;
    - `exp` checked when present: a token whose `exp` is before now is refused, with no leeway (upstream's own check after jsonwebtoken's). No claim is required, so a token without `exp` never expires;
    - `sub` must parse as a UUID.

    Any failure answers 401 with an empty body and no content type.
  - **The caller-secret gate** runs first when `CALLER_SECRET` is set. It answers 403 with upstream's JSON body.
- **Errors.** upstream's `error.rs` shapes and status mapping, with every text verbatim:
  - **Ordinary errors.** Bodies that upstream builds with `json!` have their keys in byte order.
  - **Stream pre-errors.** `{code, message, user_message, original_user_message_id?}`, where the last key is omitted when absent.
  - **500 bodies** carry the store error's text, which stage 3 already gives in sqlx's words.
- **SSE.**
  - Each frame is `data: <compact JSON>\n\n`, with no `event:`, `id:` or `retry:` lines.
  - A `: ping\n\n` comment follows 15 seconds without a frame; the timer restarts on every frame.
  - Headers: `content-type: text/event-stream`, `cache-control: no-cache, no-transform, private`, `x-accel-buffering: no`.
  - The body is chunked, and the stream ends when the turn's frames end.
- **`/healthz`.** Upstream's body with the identity fields replaced, and its RFC 3339 timestamp in `+00:00` form.
- **Exceptions behave as upstream's panics.** The port throws where upstream panics, and every coroutine the server spawns catches what it throws, so an exception never ends the process. That is the duty stage 2 left the server. What the client sees is what a panic gives upstream:
  - in a request handler, the connection closes with no response;
  - in a detached turn task, the task ends where it is. The stream ends after the frames already sent, the settle step does not run, and the queue row stays `claimed`.

## The chat turn

- **Routes.**
  - `POST /comp/chat/start` resolves or creates the session as upstream does.
  - `POST /comp/chat/{session_id}/message/stream`:
    - decodes the whole request DTO, every optional field included, so unknown-field and type errors match;
    - validates as upstream does;
    - enqueues the turn already claimed, in one transaction;
    - streams the turn's frames;
    - settles the queue row.
  - A repeated `client_msg_id` after settlement takes upstream's replay path.
  - The limit of three concurrent streams per user, and the generation timeout, apply as upstream sets them.
- **What a field changes in stage 4.**
  - **Applied now**, because their effect stays inside this stage's code: `memory_scope`, `affinity_scope`, `tier`, `prompt_traits`, `audit` and `user_gender`.
  - **Decoded and validated only**, their effect left to stage 5: `byok` and `character` (their admission included: caller secrets, the URL guard, limits and rule compilation), `image_url`, `image`, `action`, `outfit`, `reply_to_message_id`, `user_timezone`, `user_country` and `user_region`. The three locale fields drive public-holiday tables and the lunar calendar, which arrive in stage 5 with their generators. A request that sets one answers with upstream's validation result for the payload, then takes the plain path.
  - The rig sends none of the second group.
- **The pipeline** follows upstream's `run_stream_with` on a plain text turn:
  - affinity loaded or created, with time decay;
  - signals and effects;
  - the read-only event and activity checks;
  - the rule checks and their dice;
  - the core plan, which always replies before ten messages;
  - tone and nudge dice;
  - the reply request with history window and recall;
  - the streamed model call through the output scrubber;
  - the generation record;
  - the assistant row;
  - the `meta`, `delta`, `done` and `final` frames, with upstream's keys;
  - the ghost-streak reset;
  - the spawned post-processing.

  A branch that a plain turn cannot reach either is ported now or returns upstream's "not taken" result, without a side effect. The prompt renders each section the plain turn leaves empty exactly as upstream renders it empty.
- **Post-processing:**
  - the relationship bump and the first-meet journal row;
  - the two memory embeddings and their vector rows;
  - the affinity evaluation, a non-streamed model call that configuration cannot switch off;
  - the graded affinity write, with its event and any `tier_reached` journal rows;
  - the feeling summary, when affinity moved and the task is configured;
  - `life_choice::maybe_ask` with every check in upstream's order, up to the words she sends. The words go through the proactive path, which is stage 5's: until then an ask that is due is logged and writes no row, and a cold war writes its flag and its event, as upstream commits them before she speaks, without her message.

  Insight extraction and the other gated steps follow upstream's gates: a missing configuration section means no call, as upstream.
- **Randomness.** Upstream draws without a seed. The port draws from its own unseeded source at the same points, with the same distributions and the same order of draws. Those draws are the rule-check dice, the tone dice and the nudge dice.
- **Store.**
  - **Repository functions.** The functions this path calls, with their SQL carried verbatim, from:
    - `chat`, `chat_queue` and `persona`;
    - `affinity` and `events`;
    - `activity` and `memory`;
    - `generation`, `journal` and `scan_state`;
    - `scene_state`;
    - `human_insight` and `character_insight`;
    - `arc` and `episode`;
    - `session_archive` and `life_choices`.
  - **New column types:**
    - DATE;
    - `Json<T>`, written by the core writer;
    - `Vec<f32>` as pgvector text with a `::vector` cast.
  - **Generated columns** are never written.

## The rig

- **Parts:**
  - the fake provider, extended to answer chat completions (streamed and not) and embeddings deterministically, and to record every request;
  - one Postgres server with pgvector, holding two databases, each migrated and seeded by its own server;
  - the upstream image `ghcr.io/etherfunlab/eros-engine:<tag>`;
  - the C++ build;
  - a scenario driver in Python, the fake provider's language.
- **Configuration.** Both servers run with the same environment and the same reduced model configuration:
  - providers;
  - the analysis preset;
  - `chat_companion`;
  - `affinity_evaluation`;
  - `affinity_summary`;
  - `embedding`.

  All seven sweeper switches are set, and so is `WORLD_DISABLED`. Authentication is HS256, with a token the driver mints.
- **The text-reply scenario:**
  - seed the carried personas;
  - start a chat with Aria;
  - send one plain message;
  - read the stream;
  - wait until background work settles;
  - send the same `client_msg_id` again to take the replay path.

  The driver runs it once with `memory_scope` left at its default, so recall embeds, and once with `"none"`. Each run uses a user of its own and finishes within one minute, because affinity decay counts whole minutes.
- **The malformed-body corpus.** The driver also sends both servers request bodies that fail decoding and validation in each way the two DTOs allow (syntax errors, wrong types, unknown fields, missing fields, out-of-range values, bad path UUIDs, wrong content types, oversized bodies), and compares status and body.
- **Compared:**
  - status and body of every HTTP call;
  - the SSE frame sequence;
  - every request each server sent to the fake provider, prompt text included: the raw bodies and the headers upstream sets, as a set, since concurrent background calls arrive in no fixed order;
  - the contents of every table once background work has settled, as the overall spec requires.
- **Normalised:**
  - UUIDs, ULIDs and generation ids, replaced by the order of first appearance;
  - timestamps;
  - the identity fields.
- **Compared by structure, not by bytes:**
  - the prompt's `[now]` block: one of the minutes within the run window, rendered in upstream's format;
  - the `[this_turn]` nudge block: one of the eight renderings the nudge dice allow;
  - any row or frame whose value a die decides.
- **SSE reading.** The driver de-chunks the body, splits it on `\n\n`, and drops `: ping` comments, which depend on timing.
- **Placement.** The rig runs on Linux in CI. The C++ half also runs locally without the image, as the stage 3 interop script does, so a developer can run the scenario against the C++ server alone. Locally the rig never starts a container.
- **Sanitisers.** The rig's C++ server runs once under AddressSanitizer and UndefinedBehaviorSanitizer in CI, with its thread pool on.

## Tests besides the rig

Ported code that the text-reply scenario cannot reach, such as error branches, the replay path's edge cases, the field effects the rig does not exercise, and the parts of `life_choice::maybe_ask` that a first turn cannot trigger, is covered by C++ unit tests against upstream's behaviour, as the overall spec says for every component other than `core`. Upstream's own tests are a guide to the cases, not ported one for one.

## Left to the builder

- The C++ layout of `server/`: route, pipeline and prompt files, and the request and state types.
- How the struct writer and typed readers are declared per DTO, provided they keep serde's order of checks.
- The shape of the time-zone table, provided its source is the generator and its lookups are exact.
- The scenario format, the normalisation code, and how the driver waits for background work to settle.
- How the fake provider decides its answers, provided they are deterministic. For example, the affinity evaluation's verdict JSON can derive from a hash of the request.
