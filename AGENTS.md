# AGENTS.md

This file starts with an index. Each rule lives in one place; the index says where, in reading order. Rules for the whole repo follow it as sections.

## Read in this order

| # | Read | For |
|---|---|---|
| 1 | `docs/superpowers/specs/` | Designs this project has agreed on |
| 2 | `.claude/rules/rules-files.md` | Editing rule files: CLAUDE.md, AGENTS.md, `.claude/rules/` |
| 3 | `.claude/skills/codex-review/` | Reviewing a branch, PR or diff with codex |

## How work starts

New features go design → spec → plan → implementation. Specs go in `docs/superpowers/specs/`, plans in `docs/superpowers/plans/`. Use the superpowers skills (https://github.com/obra/superpowers): brainstorming first, then writing-plans.

## Directory map

| Path | What |
|---|---|
| `docs/superpowers/` | Specs and plans |
| `docs/releasing.md` | How to cut a release, a fix release and a pre-release, what is published, how to roll back |
| `docs/benchmark/` | What the benchmark measures, and its report for each platform |
| `core/` | The `eros_core` library: value types every module uses (JSON, timestamps, UUIDs, numeric casts), and the port of `eros-engine-core` built on them |
| `llm/` | The `eros_llm` library: the port of `eros-engine-llm` (model configuration, provider clients, streaming), its golden suite and unit tests |
| `store/` | The `eros_store` library: the port of `eros-engine-store` over libpq (connection, pool, queries, migrations, and one repository per upstream module), and its unit and database tests |
| `server/` | The `eros-engine-cpp` executable: command line, configuration, authentication, HTTP server and routes, the prompt, and the pipelines of a chat turn |
| `carried/` | Files carried byte-for-byte from eros-engine at the tag in `UPSTREAM`, at their upstream paths |
| `docker/` | The release image. It is built only by GitHub Actions |
| `tools/` | Repository scripts and the pinned lint tool versions |
| `tools/llm-golden/` | The Rust generator that runs `eros-engine-llm` at the tag in `UPSTREAM` over the golden cases and writes the goldens. After changing a case, regenerate from the repository root with `cargo +1.98.1 run --release --locked --manifest-path tools/llm-golden/Cargo.toml -- --check-twice` (`--area <a>` for one area) and commit the goldens with the cases |
| `tools/json-golden/` | The Rust generator that runs the serde_json, serde, serde_path_to_error, axum, uuid, chrono, base64 and aes-gcm versions upstream's lock pins over the JSON cases and writes `core/tests/goldens/json/`. After changing a case, regenerate from the repository root with `cargo +1.98.1 run --release --locked --manifest-path tools/json-golden/Cargo.toml -- --check-twice` (`--area <a>` for one area) and commit the goldens with the cases |
| `tools/tz-golden/` | The Rust generator that reads every zone of the chrono-tz version upstream's lock pins and writes `core/src/tz_table.inc` and `core/tests/goldens/tz/`. Regenerate from the repository root with `cargo +1.98.1 run --release --locked --manifest-path tools/tz-golden/Cargo.toml -- --check-twice` and commit the table with the goldens |
| `tools/emoji-golden/` | The Rust generator that reads every string the emojis version upstream's lock pins looks up and writes `server/src/emoji_table.inc`. Regenerate from the repository root with `cargo +1.98.1 run --release --locked --manifest-path tools/emoji-golden/Cargo.toml -- --check-twice` and commit the table |
| `tools/lowercase-golden/` | The Rust generator that reads `char::to_lowercase` of every code point from the pinned toolchain's standard library and writes `server/src/prompt/lowercase_table.inc`. Regenerate from the repository root with `cargo +1.98.1 run --release --locked --manifest-path tools/lowercase-golden/Cargo.toml -- --check-twice` and commit the table |
| `tools/holiday-golden/` | The Rust generator that asks the tyme4rs, py-holidays-rs and iso-rs versions upstream's lock pins for every holiday they know and writes `server/src/prompt/holiday_table.inc` and `server/tests/goldens/holiday/`. Regenerate from the repository root with `cargo +1.98.1 run --release --locked --manifest-path tools/holiday-golden/Cargo.toml -- --check-twice` and commit the table with the goldens |
| `tools/fake-provider/` | The deterministic fake LLM provider the `llm` tests and the differential rig run against |
| `tools/rig/` | The differential rig: runs the same scenarios against this port's server and upstream's image and compares responses, provider requests and tables. `tools/rig/README.md` says how to run it, read it and add a scenario |
| `tools/bench/` | The benchmark: measures this port's executable and upstream's in turn and writes the reports in `docs/benchmark/`. `docs/benchmark/README.md` says what is measured, how to run it and how to renew the reports |
| `UPSTREAM` | The one eros-engine tag this version follows |
| `NOTICE` | Licence notices: the files under `carried/`, and the third-party code ported into `core/`, `llm/`, `store/` and `server/` |
| `LICENSES/` | The licence texts `NOTICE` refers to, other than MIT |

## Engineering

- **KISS.** Three similar blocks of code beat one premature abstraction. No extension points for requirements that do not exist yet, and no defensive checks against trusted internal code.
- **One fact, one authoritative source.** Every fact (a value, a state, a condition) lives in one place; everything else derives from it through a view, a computation or a join. Prefer one more derived query over one more redundant column.
- **Reuse an interface before adding one.** Before adding an endpoint or interface, search for an existing one that does the job. When it is unclear whether logic belongs in frontend middleware or behind a backend endpoint, ask the user before writing it.
- **Read live state from releases, not branches.** Check the deploy or release list to know what is running, and decide the rollback path before deploying.
- **Compare regressions by the set of failing test names, not by the count.** An equal count can hide a new regression offset by a flaky test that happened to pass; run the same command on a baseline checked out in a separate worktree.
- **Contract before handler.** Declare the interface contract (schema, DTO, route) before implementing it. Generated API documentation is an artifact, not the source of truth.
- **Delete cleanly; the history goes in the commit message.** Removed code, config or documentation leaves no tombstone where it used to be: no "X is deprecated, don't use it", no commented-out old code, no "removed in version N". Why it was removed goes in the commit message. Records of change are not tombstones: release notes and changelogs still state removals, migrations and runbooks keep their preconditions, and a published statement that turned out wrong is still corrected explicitly. The one exception: something that was actually added back after removal keeps one line, "Do not re-add X: reason Y".

## Carriers

| Carrier | Answers |
|---|---|
| Document body | What is true now, and why |
| Commit message | What changed this time and on what grounds: evidence, measured numbers, the judgment it overturns |
| PR or issue comment | The conversation with people: replies to review, follow-ups, what was changed |
| Release notes | Impact downstream: breaking changes, upgrade order |

### Fix the body or add to it

- A fact was wrong → fix it; the reason goes in the commit message.
- A decision changed → the body keeps only the new decision; the old one and why it fell go in the commit message.
- A new fact while the old conclusion still holds → add it to the body.
- Someone already commented on it → fix the body and comment on what changed.
- Published and possibly cited → fix the body and mark the correction explicitly.

Files people follow step by step (migrations, deploy order, runbooks) keep their preconditions and traps in the file itself.

### Other rules

- **Deliverables carry results, not process.** Code, comments and document bodies state the result and the current state. No "I verified this", "the first draft said X", "revised in v3". The exception: a wrong statement that already reached readers is corrected explicitly.
- **Close an issue with one summary comment of four lines at most:** the name of the capability, one sentence on it, the version or PR that shipped it, a link to the docs.
- **Read status from living documents.** A frozen baseline is not the current state.
- **Cross-repo problems become issues in the target repo.** Write the reproduction steps and the expected result so the agent working in that repo can pick it up.

### Where documents live in this project

- Project-wide overall spec and material for people: the eros-engine documentation (https://github.com/etherfunlab/eros-engine/tree/main/docs)
- Feature specs and plans: `docs/superpowers/`
- Schema definitions: `carried/crates/eros-engine-store/migrations/*.sql` at the tag in `UPSTREAM`
- Interface definitions: `carried/crates/eros-engine-server/openapi.json` at the tag in `UPSTREAM`
