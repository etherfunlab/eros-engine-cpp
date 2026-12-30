# eros-engine-cpp — design

## Intent

`eros-engine-cpp` is a C++ implementation of [eros-engine](https://github.com/etherfunlab/eros-engine). It exists for four reasons:

1. **A C++ port.** The same engine, for teams whose stack is C++.
2. **MIT.** eros-engine is AGPL-3.0-only; this implementation carries no copyleft obligation.
3. **An example project for [etherfunlab/workflow](https://github.com/etherfunlab/workflow).** The repository shows the workflow applied from the first commit: design, spec, plan, implementation.
4. **A benchmark comparison.** Two implementations of one engine, measured side by side in Rust and C++.

Every release carries the version of the eros-engine tag it follows. The first release is **v3.0.3**.

## Goals

- **Drop-in equivalence with eros-engine v3.0.3.** A client of the Rust server works against the C++ server without change, and a database can be handed from one server to the other. That covers:
  - every operation in upstream's `openapi.json` at the pinned tag (63 operations and 146 schemas at v3.0.2), including SSE frame sequences;
  - the same schema and the same migration bookkeeping;
  - the same `model_config` TOML format and the same environment variables;
  - the same subcommands: `serve`, `migrate`, `seed-personas`, `print-openapi`, `backfill-dreaming`.
- **MIT throughout.** Every dependency is under a permissive licence.
- **Releases on GHCR** for linux/amd64, linux/arm64 and darwin/arm64, each built on its own native runner.
- **A published benchmark report** comparing the two implementations.
- **The workflow adopted**, with specs committed and plans kept local.

## Non-goals

- Documentation of its own. The README points to eros-engine.
- Windows, or any platform beyond the three above.
- Publication to a package registry (vcpkg, Conan). The libraries are consumed through CMake.
- A release for every upstream tag.
- Any feature or behaviour upstream does not have.
- A contributor licence agreement. Contributions come in under MIT.
- README translations.

## Anti-goals

- **AGPL code in the tree or in the link line.** That includes calling the Rust engine through FFI.
- **A second authority for anything upstream owns.** Schema, API contract and prompt text come from the pinned upstream tag.
- **A transliteration.** C++ that reads as translated Rust defeats both the port and the benchmark.
- **A benchmark that flatters.** No claim of "faster" anywhere without the numbers beside it, and no tuning that trades equivalence for a better figure.
- **Tolerated divergence.** A behaviour difference from the pinned upstream tag is a bug, also where upstream's behaviour looks wrong; that case is reported upstream. The only exceptions are the two under "Sanctioned differences".

## Constraints

- **Licence provenance.** The copyright in eros-engine is held wholly by etherfunlab, which publishes this implementation under MIT. Files carried over verbatim (migrations, example configuration, example personas, `openapi.json`) are published here under MIT by the same holder. Source files written for this repository carry `SPDX-License-Identifier: MIT`.
- **Upstream licence headers stay in carried files.** Some carried files open with `SPDX-License-Identifier: AGPL-3.0-only` (10 of 21 migrations and the three example personas at v3.0.2). They are kept byte-for-byte: a migration's checksum covers the whole file, and changing it would end database interchange. A licence notice at the repository root lists the carried paths and states that the SPDX line inside each describes the upstream copy, and that etherfunlab, the copyright holder, publishes the copies in this repository under MIT.
- **The upstream pin.** A file `UPSTREAM` at the repository root holds one upstream tag. Everything that needs upstream reads that file: the differential tests' reference image, the byte-comparison of carried files, the benchmark's Rust side.
- **Language.** All prose is English with Irish spelling: README, specs, comments, commit messages. Commits follow Conventional Commits.
- **Images are built by GitHub Actions on a tag**, never locally.
- **Public-repository discipline.** Issues, pull requests and documents name no private repository, product or production URL.
- **v3.0.3 must be tagged before porting starts.** Stage 0 below does not read upstream source and may begin earlier.

## Approaches

**Chosen: an idiomatic C++ rewrite on C++20 coroutines.** Modules, types and ownership are designed as C++; I/O runs on an event loop with coroutines, which is the same concurrency model as upstream's tokio runtime, so the benchmark compares languages and implementations.

| Considered | Why not |
|---|---|
| File-for-file mirror of the Rust modules | Makes each upstream diff mechanical to translate, but produces translated Rust and a benchmark that says little about C++ |
| Idiomatic rewrite on blocking I/O and a thread pool | Simplest to write and debug, but a chat turn holds a streaming connection for seconds and fans out into concurrent model calls; thousands of blocked threads would make the benchmark measure threads against an event loop |
| FFI wrapper around the Rust crates | The AGPL obligation stays |
| An all-in-one web framework | Its controller and ORM conventions decide the structure the rewrite is meant to design |

## Architecture

### Components

Four components, with upstream's boundaries and dependency direction:

| Component | Holds | Depends on |
|---|---|---|
| `core` | Domain types and rules: affinity, ghost, PDE, persona, needs. No I/O, no event loop | nothing |
| `llm` | Model providers, embeddings, model configuration, stream cleaning | `core` |
| `store` | Postgres and pgvector repositories, migrations | `core` |
| `server` | HTTP routes, auth, pipelines, background sweepers, the executable | all three |

`core`, `llm` and `store` are libraries; `server` produces the executable `eros-engine-cpp`. Inside a component the layout is free.

### Shared vocabulary

Domain names are upstream's: type names, function names, table and column names, configuration keys. SQL statements and prompt text are carried verbatim. A reader holding an upstream diff finds its counterpart here with a text search. File and module boundaries carry no such promise.

### Stack

| Concern | Choice |
|---|---|
| Language | C++23 (`std::expected` for fallible returns, coroutines for I/O) |
| Build | CMake and Ninja; dependencies through a vcpkg manifest with a pinned baseline |
| Event loop, HTTP server, SSE, outbound HTTPS | Boost.Asio and Boost.Beast |
| Postgres | libpq in non-blocking mode on the event loop |
| TLS, JWT verification (HS256, RS256, ES256, EdDSA), AES-GCM, HMAC, SHA-2 | OpenSSL |
| Tests | One unit-test framework for all components |
| Format and lint | clang-format and clang-tidy, both enforced in CI |

The runtime is one event loop served by a pool of worker threads, sized by hardware concurrency.

### Carried from upstream, not regenerated

- **Migrations** are copied byte-for-byte and embedded in the executable. `migrate` keeps upstream's bookkeeping table and checksums, and upstream's collapse of pre-baseline history, so either server can migrate a database the other has migrated.
- **`openapi.json`** is copied byte-for-byte. C++ generates no API description of its own: the document it serves and the one `print-openapi` prints are the carried file with the `info` block replaced (see "Sanctioned differences").
- **Example configuration and personas** are copied byte-for-byte and shipped in the image at upstream's paths.

CI fails when any carried file differs from the pinned tag.

### Known hazards

- **Coroutine lifetimes.** A reference held across a suspension point can dangle. CI runs the unit and differential suites under AddressSanitizer and UndefinedBehaviorSanitizer.
- **Upstream dependencies without an obvious C++ counterpart**: the IANA time-zone database, the Chinese lunar calendar, public-holiday tables, the emoji table, cron expressions. Each needs a permissive C++ library, or a data table generated from the upstream dependency where its licence allows; either way the differential suite covers it.
- **Regular expressions.** Upstream's dialect has no permissive C++ equivalent; see "Sanctioned differences".
- **JSON text.** The C++ JSON library and serde_json read and write raw text differently:
  - `-0` is accepted for an integer field, and is written as `0.0` rather than `-0.0`.
  - Float exponents are spelt `1e-07`, not `1e-7`.
  - A leading byte-order mark is accepted.
  - A repeated key is accepted.
  - A NUL byte ends the input.
  - `1e400` or a lone surrogate escape inside an ignored value is rejected.

  Each of these is a bug under the equivalence rule. Stage 4, which parses and writes every HTTP body, closes them. Until then they also reach `core`'s one text reader, the judge-verdict parser.
- **Third-party error detail.** Some upstream errors store text written by Rust libraries in `gateway_errors` rows: serde_json's decode messages and eventsource-stream's transport wrapper. The C++ implementation matches the error kind, upstream's own wording, and reqwest's top-level messages. Below those it matches only the first clause of the library detail, so the rest of such a row can differ. This is a bug under the equivalence rule. See the `llm` stage's spec.
- **Randomness.** Upstream draws random numbers without a seed (life events, reaction dice, group casting, retry jitter). Those outcomes cannot be compared exactly; see "Equivalence".

## Sanctioned differences

Two, and no others.

### Identity

The C++ server reports its own name and version wherever a server describes itself:

- `GET /healthz` returns `service: "eros-engine-cpp"` and the C++ version.
- The served and printed OpenAPI document carries its own `info.title`, `info.version` and `info.license` (MIT). Everything under `paths` and `components` is upstream's, byte-for-byte.
- The pinned upstream tag is printed by `--version` and in the start-up log line.

The differential suite excludes exactly these fields.

### Regular expressions: a defined subset

Upstream applies `output_regex` rules from operator configuration and from per-request BYOK payloads. It compiles them with Rust's `regex` crate, and reads each pattern's syntax tree to choose a streaming strategy and to compute its shortest possible match.

The C++ implementation supports a written subset of that dialect:

- **Subset.** Literals, character classes (including negated ones), anchors, repetition, groups, alternation, and the commonly used Unicode classes. The subset must cover every pattern in upstream's documentation and example configuration at the pinned tag. The exact grammar is specified in the `llm` stage's spec.
- **Parsing** is done by a parser written for this repository, which also yields what upstream reads from the syntax tree: the rule's shape (head-anchored, bracket span, or opaque) and its minimum match length.
- **Matching** is delegated to RE2, with the pattern translated so that the result equals upstream's for every pattern in the subset.
- **Outside the subset, a pattern is refused, never run differently.** In operator configuration the server fails at start-up with the offending pattern named; in a BYOK request it answers 400.
- **The compiled-size limit** (1 MiB upstream) is enforced on upstream's own measure, counted by the port; a pattern within a small margin of the limit is refused, so the port never accepts a pattern upstream rejects as too big.

## Equivalence

Two mechanisms, split by component.

### `core`: the upstream tests, ported

Every test in upstream's `core` crate (553 at v3.0.3) is re-expressed against the C++ API with the same case, inputs and expected values. These pin the numeric behaviour — grading, damping, decay, tiers — where an indirect comparison would be too coarse.

### `llm`, `store`, `server`: differential tests against the Rust engine

The Rust engine at the pinned tag is the oracle. Its tests are not ported.

- **Rig.** A fake model provider (chat completions with streaming, and embeddings) that answers deterministically and records every request it receives; two Postgres databases with pgvector, each migrated by its own server; the upstream image from GHCR; the C++ build.
- **Run.** One scenario script drives both servers with identical requests and identical configuration.
- **Compare.** HTTP status and body; SSE frame sequence; **the requests each server sent to the fake provider** (this is where prompt text is checked); the contents of every table once background work has settled. Identifiers and timestamps are normalised before comparison, and the identity fields are excluded.
- **Coverage bar for the first release.** Every operation in `openapi.json` has at least one scenario; every PDE action is reached; every background sweeper runs at least once with its tick shortened through the environment.
- **Random outcomes** are compared by structure and invariants (the drawn value lies in the allowed set, the same rows are written), and the drawing logic itself is covered by C++ unit tests.

The differential suite runs on Linux in CI. Components other than `core` also get C++ unit tests wherever the differential suite cannot reach.

## Benchmark

The benchmark reuses the differential rig: the same database image, the same fake provider, the two executables in turn.

| Metric | How |
|---|---|
| Throughput | Completed chat turns per second at fixed concurrency, fake provider with zero latency |
| Latency, p50 and p99 | Time to first SSE frame and to the final frame, fake provider streaming at a fixed rate |
| Peak memory | Resident set size at a fixed number of concurrent streams |
| Size | Stripped executable and container image |
| Cold start | Process start to the first successful health check |

- Both executables run on the same runner in the same job, with identical configuration and background sweepers disabled.
- One report per platform, for all three platforms.
- Every figure is published with its context: runner type, upstream tag, C++ version, how each executable was built (optimisation level, LTO, stripping), concurrency and duration.
- Results are published as measured, including every metric where the C++ implementation loses.
- The report lives in the repository under `docs/` and is regenerated for each release. The README links to it and states no result itself.

## Release

A `v*` tag on `main` triggers the release workflow. The tag must be reachable from `main`, and must be the tag in `UPSTREAM`, alone or with one suffix: `-N` for a C++-only fix, `-dev.N` for a pre-release. `UPSTREAM` is the one authority for the version: CMake reads the project version from it.

The suffix lives only in the release tag. The release workflow takes it from the tag name and passes it to the build as the CMake variable `EROS_VERSION_SUFFIX`, which is empty by default and accepts only `-N` or `-dev.N`. The version a build reports is the `UPSTREAM` version followed by that suffix: for the tag `v3.0.3-1`, `--version`, `/healthz`, the OpenAPI `info.version`, the start-up log line and the image tag all carry `3.0.3-1`. A build made any other way reports the bare version. Nothing in the repository is edited to cut a fix release or a pre-release, so no file can disagree with the tag.

| Platform | Runner | Artefact |
|---|---|---|
| linux/amd64 | `ubuntu-24.04` | Container image, pushed by digest |
| linux/arm64 | `ubuntu-24.04-arm` | Container image, pushed by digest |
| darwin/arm64 | macOS arm64 | Native executable, pushed to GHCR as an OCI artefact |

- The two Linux digests are merged into one multi-arch manifest: `ghcr.io/etherfunlab/eros-engine-cpp:<version>` plus `latest`, or `latest-dev` for a `-dev` version.
- The darwin executable is published in the same package under `<version>-darwin-arm64`.
- No emulation: each platform builds on its native runner.
- The image keeps upstream's entrypoint contract: default command `serve`, the same default bind address, the same in-image paths for configuration, personas and migrations.
- Before publishing, the workflow makes one HTTPS request from inside the built image. Upstream's binary carries its trust roots; the C++ build reads OpenSSL's default verify paths, so the image's CA bundle has to be there.

## Repository and workflow

- **Repository**: `github.com/etherfunlab/eros-engine-cpp`, public, `LICENSE` holding the MIT text.
- **Workflow**: adopted by following `ADOPT.md` on the new-project path, with rule text in English. `.workflow.lock` is committed.
  - `ADOPT.md` writes nothing until the owner has answered its questions and approved the change list, so stage 0 runs in a session with the owner present. Creating the public repository is confirmed in the same session.
  - Where a module asks for the source of schema or interface definitions, the answer is the pinned upstream tag: the carried migrations and the carried `openapi.json`.
- **Specs and plans**: specs live in `docs/superpowers/specs/` and are committed. `docs/superpowers/plans/` and `.superpowers/` are in `.gitignore`.
- **README**: English only. It says what the project is, names the pinned upstream version, links to eros-engine for all documentation, links to the benchmark report, and names the licence. Nothing else.
- **CI on pull requests**: format; lint; build and unit tests on all three platforms; sanitiser build; differential suite on Linux; carried-file comparison against the pin.

## Stages to the first release

Each stage gets its own plan. A stage that raises design questions this document does not answer gets its own spec first.

| # | Stage | Done when |
|---|---|---|
| 0 | Scaffold, with the owner present: repository, licence and notice, workflow adoption, build, CI skeleton, `UPSTREAM` | An empty executable builds and passes CI on three platforms |
| 1 | `core` | Every ported upstream `core` test passes |
| 2 | `llm` | Model configuration loads; chat streaming and embeddings work against the fake provider |
| 3 | `store` | `migrate` produces a database the Rust server accepts, and the reverse |
| 4 | `server`: one chat turn end to end, and the differential rig | The text-reply scenario matches the oracle, and JSON text is read and written as serde_json does (see "Known hazards") |
| 5 | `server`: remaining routes, pipelines and sweepers | The coverage bar is met |
| 6 | Benchmark and release | The report is published and `v3.0.3` is on GHCR |

Pre-release tags (`v3.0.3-dev.N`) may be cut from stage 4 onwards.

## After the first release

Each release pins exactly one upstream tag, ports the difference between the previous pin and the new one, and takes that tag's version. Intermediate upstream tags may be skipped.

A fix on the C++ side released between two upstream tags keeps the tag's version and appends a counter: `v3.0.3-1`, then `v3.0.3-2`.

## Decided by the owner

- The first release follows eros-engine v3.0.3 and is numbered v3.0.3. Every release takes the version of the upstream tag it follows; a C++-only fix between two upstream tags is `vX.Y.Z-1`, `-2` and so on.
- MIT.
- The workflow is adopted; plans are not committed.
- README in English with Irish spelling, pointing to eros-engine.
- Positioning: C++ port, MIT, workflow example project, benchmark comparison.
- GHCR releases for three platforms on three native runners.
- Equivalence: `core` tests ported; the other components tested differentially against the Rust engine.
- An idiomatic C++ rewrite, not a file-for-file mirror.
- I/O on Asio coroutines.
- Upstream licence headers stay in carried files, covered by a notice at the repository root.
- Regular expressions: a defined subset, everything else refused.

## Left to the builder

- Directory layout inside each component, and the CMake target structure.
- The unit-test framework, the JSON and TOML libraries, and any other dependency, provided its licence is permissive.
- The compiler on each platform, provided all three build in CI.
- The error-handling convention inside a component.
- How libpq is integrated with the event loop, and connection pooling.
- The language and shape of the scenario scripts, the fake provider and the load generator.
- Normalisation rules for the differential comparison.
- How the benchmark's Rust executable is obtained on each platform, stated in the report.
- How the benchmark report reaches the repository for each release.
- The exact macOS runner label.
